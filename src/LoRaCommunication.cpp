/**
 * @file LoRaCommunication.cpp
 * @brief Implementation of LoRa communication with buoys
 * @author Philippe Hubert
 * @date 2025
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC-Joystick-v2 project and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#include "LoRaCommunication.h"
#include "Logger.h"
#include "DisplayManager.h"

#ifndef LORA_USE_SOFTWARE_M0M1
#include <M5Unified.h>  // Needed for button press detection in jumper mode
#endif

static bool ecrLORACommunication = false;

/**
 * @brief Garde RAII qui restaure l'etat du Logger a la sortie de portee
 *
 * PIEGE CORRIGE : les drapeaux du Logger sont des statiques GLOBALES.
 * listenForResponses() les positionnait a l'entree sans jamais les restaurer ;
 * appelee 1000 fois par seconde par loraRxTask (Core 0), elle reduisait au
 * silence TOUT le firmware — traces ESP-NOW, boucle principale, bilans de
 * liaison compris. Le systeme tournait normalement, mais sans plus rien
 * afficher des que la tache RX demarrait.
 *
 * Toute fonction qui veut moduler la verbosite doit donc passer par cette
 * garde, qui restaure l'etat anterieur sur TOUS les chemins de sortie.
 */
/**
 * @brief Verrou des portees de verbosite — voir le piege ci-dessous
 *
 * Cree a la premiere utilisation (static local : initialisation thread-safe
 * garantie par le compilateur).
 */
static SemaphoreHandle_t loggerScopeMutex() {
    static SemaphoreHandle_t m = xSemaphoreCreateMutex();
    return m;
}

class LoggerScope {
public:
    /**
     * ⚠️ PIEGE CORRIGE LE 06/09/2026 — le firmware devenait definitivement muet.
     *
     * Cette classe sauvegarde puis restaure un etat GLOBAL du Logger, et elle
     * est utilisee depuis DEUX taches : listenForResponses() tourne dans
     * loraRxTask sur le Core 0, sendCommand() dans la boucle principale sur le
     * Core 1. Sans exclusion mutuelle, les paires sauvegarde/restauration
     * s'entrelacent :
     *
     *   1. boucle principale : sauve « serie=ACTIVE », met serie=INACTIVE
     *   2. tache RX          : sauve « serie=INACTIVE » (!), met serie=INACTIVE
     *   3. boucle principale : restaure serie=ACTIVE
     *   4. tache RX          : restaure serie=INACTIVE  ← plus rien ne s'affiche
     *
     * L'etat final depend de l'ordre d'entrelacement, donc le symptome est
     * intermittent : le joystick cesse de logger sans rien d'autre d'anormal,
     * et le systeme continue de fonctionner. Le mutex garantit qu'une seule
     * portee est active a la fois, donc que les paires s'imbriquent.
     *
     * Ordre de verrouillage : LoggerScope AVANT loraMutex, partout, sans quoi
     * les deux taches se bloqueraient mutuellement.
     *
     * En cas de contention (5 ms), on renonce simplement a modifier la
     * verbosite : mieux vaut une trace trop bavarde qu'un etat corrompu.
     */
    LoggerScope(bool serial, bool lcd) : owned(false), prevSerial(false), prevLcd(false) {
        if (xSemaphoreTake(loggerScopeMutex(), pdMS_TO_TICKS(5)) == pdTRUE) {
            owned = true;
            prevSerial = Logger::getSerialOutput();
            prevLcd = Logger::getLcdOutput();
            Logger::setSerialOutput(serial);
            Logger::setLcdOutput(lcd);
        }
    }
    ~LoggerScope() {
        if (owned) {
            Logger::setSerialOutput(prevSerial);
            Logger::setLcdOutput(prevLcd);
            xSemaphoreGive(loggerScopeMutex());
        }
    }
private:
    bool owned;
    bool prevSerial;
    bool prevLcd;
};

// Forward declarations for conversion functions
static BuoyState convertLoraToState(const BuoyInfoLora& loraInfo);
static BuoyInfo convertLoraInfoToInfo(const BuoyInfoLora& loraInfo);

LoRaCommunication::LoRaCommunication(uint8_t radioBand, LoRaAirRate radioAirRate)
    : e220(Serial2, LORA_RX_PIN, LORA_TX_PIN), rak(Serial2, LORA_RX_PIN, LORA_TX_PIN), radio(&e220) {
    band = loRaBandProfile(radioBand) ? radioBand : LORA_BAND_CODE_920;
    airRate = radioAirRate;
    channel = loRaBandProfile(bandCode())->defaultChannel;
    txPowerDbm = loRaBandProfile(bandCode())->defaultPowerDbm;
    buoyCount = 0;
    newDataAvailable = false;
    lastRssi = 0;
    lastSnr = 0.0f;
    linkRxCount = 0;
    linkRssiSum = 0;
    linkRssiMin = 0;
    linkRssiMax = -200;
    lastLinkLogTime = 0;
    linkWindows = 0;
    linkEmptyWindows = 0;
    linkEmptyStreak = 0;
    linkEmptyStreakMax = 0;
    linkNoiseFloor = LINK_NOISE_UNKNOWN;
    linkStatsBuoyId = 0xFF;   // aucun palier ouvert
    
    // Initialize sequential polling state
    currentPollIndex = 0;
    lastPollTime = 0;
    pollInterval = 1000;        // Poll every 1 second
    responseTimeout = 1000;     // Wait 1000ms for response (WOR_500MS + marge)
    selectedBuoyId = 0;         // Bouée sélectionnée par défaut (0)
    pollOnlySelected = true;    // Mode simple: toujours la bouée sélectionnée uniquement
    
    // Initialize buoy array
    for (int i = 0; i < MAX_BUOYS; i++) {
        buoys[i].registered = false;
        buoys[i].buoyId = i;
        buoys[i].lastUpdateTime = UINT32_MAX;  // Force disconnected au démarrage
        buoys[i].lastRssi = 0;
        buoys[i].lastSnr = 0.0f;
    }
    
    // Initialize command retry mechanism
    pendingCommandCount = 0;
    for (int i = 0; i < MAX_PENDING_COMMANDS; i++) {
        pendingCommands[i].ackReceived = true;  // Mark as completed initially
        pendingCommands[i].retryCount = 0;
    }
    
    // Initialize display manager pointer
    displayManager = nullptr;
    
    // Créer le mutex pour protéger l'accès au module LoRa
    loraMutex = xSemaphoreCreateMutex();
    if (loraMutex == nullptr) {
        Logger::log("ERROR: Failed to create LoRa mutex!");
    }
}

void LoRaCommunication::setBand(uint8_t radioBand) {
    band = loRaBandProfile(radioBand) ? radioBand : LORA_BAND_CODE_920;
    // Les réglages précédents peuvent sortir du profil de la nouvelle bande
    setRadioSettings(channel, txPowerDbm);
}

void LoRaCommunication::setRadioSettings(uint8_t radioChannel, int8_t powerDbm) {
    channel = loRaSanitizeChannel(bandCode(), radioChannel);
    txPowerDbm = loRaSanitizePowerDbm(bandCode(), powerDbm);
}

uint8_t LoRaCommunication::bandCode() const {
    return band;
}

int8_t LoRaCommunication::getTxPowerDbm() const {
    return txPowerDbm;
}

void LoRaCommunication::setAirRate(LoRaAirRate radioAirRate) {
    airRate = radioAirRate;
}

const char* LoRaCommunication::getAirRateName() const {
    return radio->airRateName();
}

uint8_t LoRaCommunication::getChannel() const {
    return channel;
}

float LoRaCommunication::getFrequencyMHz() const {
    return loRaChannelFrequencyMHz(bandCode(), channel);
}


void LoRaCommunication::noteLinkSample(int16_t rssi) {
    linkRxCount++;
    linkRssiSum += rssi;
    if (rssi < linkRssiMin) linkRssiMin = rssi;
    if (rssi > linkRssiMax) linkRssiMax = rssi;
}


void LoRaCommunication::logLinkSummary() {
    if (linkStatsBuoyId == 0xFF || linkWindows == 0) return;

    uint32_t ok = linkWindows - linkEmptyWindows;
    Logger::logf("═══ BILAN Bouee #%u | %s | %lu fen. de 5 s | %lu recues (%lu%%) | "
                 "pire serie %u fen. (%u s)",
                 (unsigned)linkStatsBuoyId,
                 getAirRateName(),
                 (unsigned long)linkWindows,
                 (unsigned long)ok,
                 (unsigned long)(100UL * ok / linkWindows),
                 (unsigned)linkEmptyStreakMax,
                 (unsigned)(linkEmptyStreakMax * 5));
}

void LoRaCommunication::resetLinkStats(uint8_t buoyId) {
    // Cloturer le palier precedent AVANT de remettre a zero : sur une campagne
    // multi-bouees, c'est cette ligne qui porte le resultat du palier. Melanger
    // les statistiques de deux bouees dans un meme taux de reception les rendrait
    // toutes deux ininterpretables.
    logLinkSummary();

    linkRxCount = 0;
    linkRssiSum = 0;
    linkRssiMin = 0;
    linkRssiMax = -200;
    linkWindows = 0;
    linkEmptyWindows = 0;
    linkEmptyStreak = 0;
    linkEmptyStreakMax = 0;
    linkStatsBuoyId = buoyId;

    Logger::logf("📊 Stats de liaison remises a zero — palier Bouee #%u", (unsigned)buoyId);
}

void LoRaCommunication::logLinkQuality(uint8_t activeBuoyId) {
    // Bilan de liaison periodique — instrument d'essai de portee.
    //
    // Ce bilan affichait une colonne « marge ~N dB » calculee comme
    // RSSI - sensibilite_datasheet. Elle a ete RETIREE : elle indiquait encore
    // 35 a 42 dB au moment ou la liaison decrochait pendant la campagne du
    // 30/08/2026 (GATEWAY_DESIGN.md § A.8). La raison est que le RSSI paquet
    // du E220 plafonne au niveau de bruit des que le SNR devient negatif — il
    // est reste plat a ±2 dB de 50 m a 130 m, sur les six debits testes. La
    // marge reelle vit alors dans le SNR, que le module n'expose pas.
    //
    // La grandeur qui a effectivement suivi la distance est le TAUX DE
    // RECEPTION. C'est elle qui est mise en avant ici.
    const uint32_t LINK_LOG_INTERVAL = 5000;

    // Changement de bouee = nouveau palier. On cloture et on repart de zero,
    // avant meme de tester la cadence : les trames deja accumulees appartiennent
    // a la bouee precedente.
    if (activeBuoyId != linkStatsBuoyId) {
        resetLinkStats(activeBuoyId);
        lastLinkLogTime = millis();   // repartir sur une fenetre pleine
        return;
    }

    uint32_t now = millis();
    if (now - lastLinkLogTime < LINK_LOG_INTERVAL) return;
    lastLinkLogTime = now;

#if LINK_POLL_NOISE
    linkNoiseFloor = radio->readAmbientNoise();
#endif

    linkWindows++;

    if (linkRxCount == 0) {
        linkEmptyWindows++;
        linkEmptyStreak++;
        if (linkEmptyStreak > linkEmptyStreakMax) linkEmptyStreakMax = linkEmptyStreak;

        Logger::logf("📶 LIAISON B#%u %s | AUCUNE trame sur %lu s | %u fen. vides d'affilee | recu %lu/%lu fen. (%lu%%)",
                     (unsigned)linkStatsBuoyId,
                     getAirRateName(),
                     (unsigned long)(LINK_LOG_INTERVAL / 1000),
                     (unsigned)linkEmptyStreak,
                     (unsigned long)(linkWindows - linkEmptyWindows),
                     (unsigned long)linkWindows,
                     (unsigned long)(100UL * (linkWindows - linkEmptyWindows) / linkWindows));
    } else {
        linkEmptyStreak = 0;

        // Rapport signal/bruit approche — le plus proche d'un SNR que le E220
        // permette. Non affiche si le bruit n'a pas pu etre lu.
        char sb[24] = "";
        if (linkNoiseFloor != LINK_NOISE_UNKNOWN) {
            snprintf(sb, sizeof(sb), " | S/B ~%+d dB", (int)(linkRssiMin - linkNoiseFloor));
        }

        Logger::logf("📶 LIAISON B#%u %s | %lu trames | RSSI moy %d | min %d | max %d dBm%s | recu %lu/%lu fen. (%lu%%)",
                     (unsigned)linkStatsBuoyId,
                     getAirRateName(),
                     (unsigned long)linkRxCount,
                     (int)(linkRssiSum / (int32_t)linkRxCount),
                     (int)linkRssiMin, (int)linkRssiMax,
                     sb,
                     (unsigned long)(linkWindows - linkEmptyWindows),
                     (unsigned long)linkWindows,
                     (unsigned long)(100UL * (linkWindows - linkEmptyWindows) / linkWindows));
    }

    // Rappel de la pire serie, qui decrit la frange intermittente : c'est elle
    // qui dimensionne DELAY_PARTIAL_REFRESH_DL cote bouee (GATEWAY_DESIGN §4.8).
    if (linkEmptyStreakMax >= 2 && linkEmptyStreak == 0) {
        Logger::logf("   ↳ pire serie depuis le demarrage : %u fen. vides (%u s sans liaison)",
                     (unsigned)linkEmptyStreakMax,
                     (unsigned)(linkEmptyStreakMax * (LINK_LOG_INTERVAL / 1000)));
    }

    // Temps d'émission en RAK3172 (limite réglementaire), une fois par minute
    const float duty = radio->dutyCyclePercent();
    if (duty >= 0.0f && linkWindows % 12 == 0) {
        const float limit = loRaDutyLimitPercent(band, channel);
        if (limit > 0.0f) {
            Logger::logf("   ⏱️  Temps d'emission joystick : %.2f %% sur l'heure glissante (limite %.0f %%)%s",
                         duty, limit, duty > limit ? "  ⚠️ DEPASSEMENT" : "");
        } else {
            Logger::logf("   ⏱️  Temps d'emission joystick : %.2f %% sur l'heure glissante (pas de limite)", duty);
        }
    }

    linkRxCount = 0;
    linkRssiSum = 0;
    linkRssiMin = 0;
    linkRssiMax = -200;
}


bool LoRaCommunication::begin() {
    // Le pilote porte tout ce qui dépend du module (configuration, switch M0/M1,
    // bruit ambiant) : voir E220Radio et docs/LORA_868_RAK3172_DESIGN.md.
    LoRaRadioConfig config;
    config.bandCode = band;
    config.channel = channel;
    config.powerDbm = txPowerDbm;
    config.airRate = airRate;

    // Le module ne se détecte pas : c'est la bande choisie dans le menu qui le désigne
    radio = (loRaBandModule(band) == LORA_MODULE_RAK3172) ? (LoRaRadio*)&rak : (LoRaRadio*)&e220;
    if (!radio->begin(config)) {
        return false;
    }

    // Plancher de bruit du site, lu une fois par le pilote en fin de begin(),
    // avant tout trafic (voir LINK_POLL_NOISE).
    linkNoiseFloor = radio->noiseFloorDbm();
    return true;
}

void LoRaCommunication::update() {
    // Méthode obsolète - le polling REQUEST/RESPONSE n'est plus utilisé
    // On garde la méthode pour compatibilité interface mais elle ne fait rien
    // Utilisez listenForResponses() à la place
}

void LoRaCommunication::listenForResponses()
{
    // Verbosite locale, restauree a la sortie de portee (voir LoggerScope).
    // Sans cette garde, la fonction rendait tout le firmware muet.
    LoggerScope logScope(ecrLORACommunication, false);

    // ⚠️ Le mutex ne protege QUE l'acces au module (radio->receive()).
    // Le decodage et le traitement des ACK se font APRES l'avoir rendu.
    //
    // Auparavant il etait tenu pendant tout le traitement, processAck()
    // compris. Depuis que les buffers concatenes sont decoupes correctement,
    // processAck() peut etre appele DEUX fois par lecture (la bouee emet
    // chaque ACK deux fois), ce qui allongeait d'autant la section critique.
    // sendCommandPacket() n'attend le mutex que 50 ms : au-dela il abandonne
    // et l'operateur voit « Echec envoi commande ». Une commande de securite
    // comme NAV_STOP ne doit pas echouer parce qu'un ACK etait en cours de
    // decodage.
    LoRaRxFrame recvFrame;
    bool frameRecue = false;

    if (xSemaphoreTake(loraMutex, pdMS_TO_TICKS(10)) != pdTRUE) {
        // Mutex non disponible, quelqu'un d'autre utilise le LoRa
        return;
    }
    if (radio->available()) {
        frameRecue = radio->receive(recvFrame);
    }
    xSemaphoreGive(loraMutex);

    if (frameRecue)
    {
        if (recvFrame.len > 0)
        {
            // Frame reçue
            lastRssi = recvFrame.rssi;
            // Le E220 n'expose pas le SNR (voir LoRaCommunication.h). On publie
            // alors le rapport signal/bruit approche a partir du plancher de
            // bruit, qui est la meilleure approximation disponible — et NAN
            // quand ce plancher n'a pas pu etre lu, pour ne pas faire passer
            // une absence de mesure pour un SNR de 0 dB.
            if (radio->hasSnr()) {
                lastSnr = recvFrame.snr;
            } else {
                lastSnr = (linkNoiseFloor != LINK_NOISE_UNKNOWN)
                              ? (float)(lastRssi - linkNoiseFloor)
                              : NAN;
            }
            noteLinkSample(lastRssi);

            // Vérifier le type de message
            if (recvFrame.len >= sizeof(LoRaMessageType))
            {
                LoRaMessageType *msgType = (LoRaMessageType *)recvFrame.data;
                
                Logger::logf("📥 LoRa: Paquet reçu - type=%d, taille=%u bytes", (int)*msgType, (unsigned)recvFrame.len);

                // ⚠️ NE PAS exiger une longueur EXACTE sur tout le buffer.
                //
                // Une lecture UART peut contenir PLUSIEURS trames. La bouee
                // emet chaque ACK DEUX fois (ACK_REPEAT_COUNT), et le E220 les
                // livre regulierement concatenes : on observe couramment des
                // buffers de 37 octets = 18 + 18 + 1. L'ancien test
                // « recv_data_len == sizeof(AckWithStatusPacketLora) » echouait
                // alors, et les DEUX copies etaient perdues — donc une
                // reemission de commande, et un acquittement jamais vu par
                // l'operateur.
                //
                // NOTE : cela n'a PAS fausse le taux de reception des campagnes
                // A.8 / A.9. noteLinkSample() est appele AVANT ce parsing, donc
                // un buffer concatene comptait deja comme une trame recue. Le
                // defaut coutait des acquittements, pas des fenetres vides.
                //
                // On parcourt donc le buffer trame par trame, en relisant le
                // messageType a chaque position. Cf. LORA_PROTOCOL.md §8.3 et
                // le meme correctif cote bouee (maintainConnection).
                size_t offset = 0;
                size_t ackCount = 0;

                while (offset < recvFrame.len)
                {
                    uint8_t frameType = recvFrame.data[offset];
                    size_t remaining = recvFrame.len - offset;
                    size_t frameSize = loRaFrameSize(frameType);   // LoRaProtocol.h

                    if (frameType == (uint8_t)LoRaMessageType::ACK)
                    {
                        // Ambiguite assumee : le type ACK couvre deux tailles,
                        // AckWithStatusPacketLora (18 o) et le legacy
                        // AckPacketLora (7 o), sans rien pour les distinguer.
                        // On privilegie 18 des qu'il y a la place : c'est ce que
                        // toutes les bouees v1 emettent. Le legacy n'est
                        // reconnu que s'il ne reste que 7 octets.
                        frameSize = (remaining >= sizeof(AckWithStatusPacketLora))
                                        ? sizeof(AckWithStatusPacketLora)
                                        : sizeof(AckPacketLora);
                    }

                    if (frameSize == 0)
                    {
                        Logger::logf("⚠️  LoRa: type inconnu 0x%02X a l'offset %u — reste du buffer ignore (%u octets)",
                                     (int)frameType, (unsigned)offset, (unsigned)remaining);
                        break;
                    }

                    if (frameSize > remaining)
                    {
                        Logger::logf("⚠️  LoRa: trame tronquee a l'offset %u (%u octets restants, %u attendus)",
                                     (unsigned)offset, (unsigned)remaining, (unsigned)frameSize);
                        break;
                    }

                    switch ((LoRaMessageType)frameType)
                    {
                        case LoRaMessageType::BUOY_STATUS:
                        {
                            // Protocole v2 : reponse a nos COMMAND_BUOY_STATUS (0x08)
                            BuoyStatusPacketLora *status =
                                (BuoyStatusPacketLora *)(recvFrame.data + offset);
                            Logger::logf("📥 BUOY_STATUS reçu de Bouée #%d (RSSI=%d dBm)",
                                         LoRaCodec::nibbleLo(status->buoyIds), lastRssi);
                            processBuoyStatus(*status);
                            break;
                        }

                        case LoRaMessageType::OBSERVABLE:
                        {
                            // Protocole v2 : reponse a notre CMD_OBSERVABLE periodique
                            ObservablePacketLora *obs =
                                (ObservablePacketLora *)(recvFrame.data + offset);
                            Logger::logf("📥 OBSERVABLE reçu de Bouée #%d (RSSI=%d dBm)", obs->buoyId, lastRssi);
                            processObservable(*obs);
                            break;
                        }

                        case LoRaMessageType::ACK:
                        {
                            // Protocole v1 : conserve pour une bouee qui repondrait encore en 0x04
                            if (frameSize == sizeof(AckWithStatusPacketLora))
                            {
                                AckWithStatusPacketLora *ack =
                                    (AckWithStatusPacketLora *)(recvFrame.data + offset);

                                if (ackCount == 0)
                                {
                                    Logger::logf("📥 ACK+State reçu de Bouée #%d (RSSI=%d dBm)",
                                                 ack->buoyId, lastRssi);
                                }
                                processAck(*ack);
                            }
                            else
                            {
                                AckPacketLora *legacyAck =
                                    (AckPacketLora *)(recvFrame.data + offset);

                                Logger::logf("📥 ACK simple (legacy) reçu de Bouée #%d (RSSI=%d dBm)",
                                             legacyAck->buoyId, lastRssi);

                                AckWithStatusPacketLora enrichedAck;
                                memset(&enrichedAck, 0, sizeof(enrichedAck));
                                enrichedAck.messageType = legacyAck->messageType;
                                enrichedAck.buoyId = legacyAck->buoyId;
                                enrichedAck.commandTimestamp = legacyAck->commandTimestamp;
                                enrichedAck.commandType = legacyAck->commandType;
                                processAck(enrichedAck);
                            }
                            ackCount++;
                            break;
                        }

                        default:
                            // COMMAND* d'un autre maitre, OBSERVABLE* destinees a la
                            // passerelle : enjambees sans traitement.
                            break;
                    }

                    offset += frameSize;
                }
            }
        }
    }
}

// pollBuoy() (REQUEST/RESPONSE) retiré : le protocole est COMMAND → réponse depuis 2025.

bool LoRaCommunication::sendCommand(uint8_t buoyId, const Command& cmd) {

    // Verbosite locale, restauree a la sortie de portee (voir LoggerScope).
    LoggerScope logScope(ecrLORACommunication, false);

    if (buoyId >= MAX_BUOYS) {
        Logger::logf("✗ LoRa: ID bouée invalide %d", buoyId);
        return false;
    }
    
    // Create LoRa COMMAND packet
    // 0x08 COMMAND_BUOY_STATUS : meme charge utile que 0x03, mais la bouee
    // repond par un BuoyStatusPacketLora (58 o, x1) au lieu de l'ACK v1
    // (18 o, x2). Le type de la requete fixe le format de la reponse
    // (LORA_PROTOCOL.md §3.1) ; la bouee n'a aucun mode a configurer.
    // Exige un firmware bouee >= 1.2.0 : une bouee plus ancienne ignore 0x08.
    CommandPacketLora packet;
    packet.messageType = LoRaMessageType::COMMAND_BUOY_STATUS;
    packet.targetBuoyId = buoyId;
    packet.command = cmd.type;
    packet.timestamp = millis();
    
    // LOG DÉTAILLÉ DU PAQUET ENVOYÉ
    Logger::log("📤 ========== ENVOI COMMANDE LoRa ==========");
    Logger::logf("   Taille paquet : %d bytes", sizeof(packet));
    Logger::logf("   messageType   : %d (0x%02X)", packet.messageType, packet.messageType);
    Logger::logf("   targetBuoyId  : %d", packet.targetBuoyId);
    Logger::logf("   command       : %d (0x%02X)", packet.command, packet.command);
    Logger::logf("   timestamp     : %lu", packet.timestamp);
    
    // Affichage hexadécimal du paquet complet
    Logger::log("   Données brutes (hex):");
    uint8_t* data = (uint8_t*)&packet;
    char hexStr[100];
    for (size_t i = 0; i < sizeof(packet); i++) {
        sprintf(hexStr + (i*3), "%02X ", data[i]);
    }
    Logger::logf("   %s", hexStr);
    Logger::log("==========================================");
    
    // Send command via LoRa
    bool sent = sendCommandPacket(packet);
    
    if (sent) {
        // Add to pending commands queue — sauf heartbeat et demandes de trame
        // OBSERVABLE*, dont la réponse ne porte pas d'acquittement (pas de
        // lastCmdTimestamp) : les mettre en file produirait 3 réémissions et un
        // « timeout » rouge sur une demande pourtant servie.
        if (cmd.type != CMD_HEARTBEAT && cmd.type != CMD_POLL &&
            cmd.type != CMD_OBSERVABLE && cmd.type != CMD_OBSERVABLE2 && cmd.type != CMD_OBSERVABLE_GPS) {
            if (addPendingCommand(packet)) {
                Logger::logf("✓ LoRa: Commande ajoutée à la queue (en attente d'ACK)");
                // Notifier le display : commande envoyée (Bleu)
                if (displayManager != nullptr) {
                    displayManager->setCommandStatus(CommandStatus::SENDING);
                }
            } else {
                Logger::log("⚠️  LoRa: Queue pleine, commande envoyée sans attente d'ACK");
            }
        }
        return true;
    }
    
    return false;
}

BuoyState LoRaCommunication::getLastBuoyState() {
    // Return the most recently updated buoy state
    uint32_t mostRecent = 0;
    int8_t mostRecentIndex = -1;
    
    for (int i = 0; i < MAX_BUOYS; i++) {
        if (buoys[i].registered && buoys[i].lastUpdateTime > mostRecent) {
            mostRecent = buoys[i].lastUpdateTime;
            mostRecentIndex = i;
        }
    }
    
    if (mostRecentIndex >= 0) {
        return convertLoraToState(buoys[mostRecentIndex]);
    }
    
    // Return empty state if no buoy found
    BuoyState emptyState = {};
    return emptyState;
}

BuoyState LoRaCommunication::getBuoyState(uint8_t buoyId) {
    int8_t index = findBuoyById(buoyId);
    
    if (index >= 0) {
        return convertLoraToState(buoys[index]);
    }
    
    // Return empty state if buoy not found
    BuoyState emptyState = {};
    return emptyState;
}

bool LoRaCommunication::hasNewData() {
    return newDataAvailable;
}

void LoRaCommunication::clearNewData() {
    newDataAvailable = false;
}

uint8_t LoRaCommunication::getBuoyCount() const {
    return buoyCount;
}

bool LoRaCommunication::isBuoyConnected(uint8_t buoyId, uint32_t timeoutMs) {
    int8_t index = findBuoyById(buoyId);
    if (index < 0) {
        return false;
    }
    
    uint32_t currentTime = millis();
    uint32_t elapsed = currentTime - buoys[index].lastUpdateTime;
    return elapsed < timeoutMs;
}

BuoyInfo* LoRaCommunication::getBuoyInfo(uint8_t buoyId) {
    static BuoyInfo convertedInfo[MAX_BUOYS];
    int8_t index = findBuoyById(buoyId);
    
    if (index >= 0) {
        convertedInfo[index] = convertLoraInfoToInfo(buoys[index]);
        return &convertedInfo[index];
    }
    
    return nullptr;
}

BuoyInfo* LoRaCommunication::getAllBuoys() {
    static BuoyInfo convertedBuoys[MAX_BUOYS];
    for (int i = 0; i < MAX_BUOYS; i++) {
        convertedBuoys[i] = convertLoraInfoToInfo(buoys[i]);
    }
    return convertedBuoys;
}

int8_t LoRaCommunication::getDownlinkRssi(uint8_t buoyId) {
    int8_t index = findBuoyById(buoyId);
    return (index >= 0) ? buoys[index].rssiDownlink : 0;
}

int16_t LoRaCommunication::getLastRssi() const {
    return lastRssi;
}

float LoRaCommunication::getLastSnr() const {
    return lastSnr;
}

int8_t LoRaCommunication::findBuoyById(uint8_t buoyId) {
    for (int i = 0; i < MAX_BUOYS; i++) {
        if (buoys[i].registered && buoys[i].buoyId == buoyId) {
            return i;
        }
    }
    return -1;
}

int8_t LoRaCommunication::addOrUpdateBuoy(uint8_t buoyId) {
    // Check if buoy already exists
    int8_t index = findBuoyById(buoyId);
    
    if (index >= 0) {
        return index; // Buoy already registered
    }
    
    // Find free slot
    for (int i = 0; i < MAX_BUOYS; i++) {
        if (!buoys[i].registered) {
            buoys[i].registered = true;
            buoys[i].buoyId = buoyId;
            buoys[i].rssiDownlink = 0;
            buoys[i].distanceToHome = 0.0f;
            buoyCount++;
            
            Logger::logf("✓ LoRa: Nouvelle bouée découverte - ID #%d (total: %d)", 
                         buoyId, buoyCount);
            
            return i;
        }
    }
    
    Logger::logf("✗ LoRa: Impossible d'ajouter Bouée #%d - Slots pleins", buoyId);
    return -1;
}

void LoRaCommunication::processReceivedMessage(const uint8_t* data, size_t len) {

    // Verbosite locale, restauree a la sortie de portee (voir LoggerScope).
    LoggerScope logScope(ecrLORACommunication, false);
    
    // Check if this is a buoy state message
    if (len == sizeof(BuoyStateLora)) {
        BuoyStateLora* state = (BuoyStateLora*)data;
        
        // Validate buoy ID
        if (state->buoyId >= MAX_BUOYS) {
            Logger::logf("✗ LoRa: ID bouée invalide %d", state->buoyId);
            return;
        }
        
        // Add or update buoy
        int8_t index = addOrUpdateBuoy(state->buoyId);
        
        if (index >= 0) {
            // Update buoy state
            buoys[index].lastState = *state;
            buoys[index].lastUpdateTime = millis();
            buoys[index].lastRssi = lastRssi;
            buoys[index].lastSnr = lastSnr;
            
            // Set new data flag
            newDataAvailable = true;
            
            Logger::logf("📊 Bouée #%d: Mode=%d, Nav=%d, GPS=%s, Batt=%.0f mAh", 
                         state->buoyId,
                         state->generalMode,
                         state->navigationMode,
                         state->gpsOk ? "OK" : "NOK",
                         state->remainingCapacity);
        }
    } else {
        Logger::logf("⚠️  LoRa: Taille message invalide (%d bytes, attendu %d)", 
                     len, sizeof(BuoyStateLora));
    }
}

// Helper function to convert BuoyInfoLora (BuoyStateLora + champs v2) to BuoyState
static BuoyState convertLoraToState(const BuoyInfoLora& loraInfo) {
    const BuoyStateLora& loraState = loraInfo.lastState;
    BuoyState state;
    state.buoyId = loraState.buoyId;
    state.timestamp = loraState.timestamp;
    state.generalMode = loraState.generalMode;
    state.navigationMode = loraState.navigationMode;
    state.gpsOk = loraState.gpsOk;
    state.headingOk = loraState.headingOk;
    state.yawRateOk = loraState.yawRateOk;
    state.temperature = loraState.temperature;
    state.remainingCapacity = loraState.remainingCapacity;
    state.distanceToCons = loraState.distanceToCons;
    state.distanceToHome = loraInfo.distanceToHome;
    state.autoPilotThrottleCmde = loraState.autoPilotThrottleCmde;
    state.autoPilotTrueHeadingCmde = loraState.autoPilotTrueHeadingCmde;
    state.latitude = loraState.latitude;
    state.longitude = loraState.longitude;
    state.sequenceNumber = 0;
    state.ttl = 0;
    return state;
}

// Helper function to convert BuoyInfoLora to BuoyInfo
static BuoyInfo convertLoraInfoToInfo(const BuoyInfoLora& loraInfo) {
    BuoyInfo info;
    info.registered = loraInfo.registered;
    info.buoyId = loraInfo.buoyId;
    info.lastState = convertLoraToState(loraInfo);
    info.lastUpdateTime = loraInfo.lastUpdateTime;
    info.lastRssi = loraInfo.lastRssi;
    info.lastSnr = loraInfo.lastSnr;
    return info;
}

const char* LoRaCommunication::getModeName() const {
    switch (band) {
        case LORA_BAND_CODE_433: return "LoRa 433";
        case LORA_BAND_CODE_868: return "LoRa 868";
        case LORA_BAND_CODE_915: return "LoRa 915";
        case LORA_BAND_CODE_923: return "LoRa 923";
        default:                 return "LoRa 920";
    }
}

void LoRaCommunication::setSelectedBuoy(uint8_t buoyId) {
    if (buoyId < MAX_BUOYS) {
        selectedBuoyId = buoyId;
        Logger::logf("📡 LoRa: Bouée sélectionnée #%d", buoyId);
    }
}

void LoRaCommunication::setPollMode(bool onlySelected) {
    pollOnlySelected = onlySelected;
    if (onlySelected) {
        Logger::logf("📡 LoRa: Mode sélectif activé (bouée #%d)", selectedBuoyId);
    } else {
        Logger::log("📡 LoRa: Mode découverte activé (toutes les bouées)");
    }
}

void LoRaCommunication::removeInactiveBuoys(uint32_t timeoutMs) {
    uint32_t currentTime = millis();
    uint8_t removedCount = 0;
    
    for (int i = 0; i < MAX_BUOYS; i++) {
        if (buoys[i].registered) {
            // Check if buoy has timed out
            if (currentTime - buoys[i].lastUpdateTime > timeoutMs) {
                Logger::logf("🗑️  LoRa: Suppression Bouée #%d (inactive depuis %d ms)", 
                             buoys[i].buoyId, currentTime - buoys[i].lastUpdateTime);
                
                buoys[i].registered = false;
                buoyCount--;
                removedCount++;
            }
        }
    }
    
    if (removedCount > 0) {
        Logger::logf("✓ LoRa: %d bouée(s) inactive(s) supprimée(s)", removedCount);
    }
}

/**
 * @brief Send command packet via LoRa
 */
bool LoRaCommunication::sendCommandPacket(const CommandPacketLora& packet) {
    // Prendre le mutex (attente max 50ms)
    if (xSemaphoreTake(loraMutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        Logger::log("✗ LoRa: Timeout acquisition mutex pour envoi");
        return false;
    }
    
    // Broadcast COMMAND to all buoys (le pilote gère l'adressage du module)
    bool sent = radio->send((const uint8_t*)&packet, sizeof(packet));
    
    // Libérer le mutex
    xSemaphoreGive(loraMutex);
    
    if (sent) {
        Logger::logf("✓ LoRa: Commande envoyée à Bouée #%d", packet.targetBuoyId);
        return true;
    } else {
        Logger::log("✗ LoRa: Échec envoi commande");
        return false;
    }
}

/**
 * @brief Add command to pending queue
 */
bool LoRaCommunication::addPendingCommand(const CommandPacketLora& command) {
    // Find a free slot or replace oldest completed command
    int8_t freeSlot = -1;
    
    for (int i = 0; i < MAX_PENDING_COMMANDS; i++) {
        if (pendingCommands[i].ackReceived) {
            freeSlot = i;
            break;
        }
    }
    
    if (freeSlot < 0) {
        Logger::log("⚠️  LoRa: Queue de commandes pleine");
        return false;
    }
    
    // Add command to queue
    pendingCommands[freeSlot].command = command;
    pendingCommands[freeSlot].sentTime = millis();
    pendingCommands[freeSlot].retryCount = 0;
    pendingCommands[freeSlot].ackReceived = false;
    
    pendingCommandCount++;
    
    return true;
}

/**
 * @brief Acquitte la commande en attente correspondant a (bouee, timestamp, code)
 *
 * Commun aux deux protocoles : l'ACK v1 porte (commandTimestamp, commandType),
 * le BUOY_STATUS v2 porte (lastCmdTimestamp, lastCmdCode).
 */
bool LoRaCommunication::acknowledgePending(uint8_t buoyId, uint32_t commandTimestamp, uint8_t commandCode) {
    for (int i = 0; i < MAX_PENDING_COMMANDS; i++) {
        if (!pendingCommands[i].ackReceived &&
            pendingCommands[i].command.targetBuoyId == buoyId &&
            pendingCommands[i].command.timestamp == commandTimestamp &&
            (uint8_t)pendingCommands[i].command.command == commandCode) {

            // Mark as acknowledged
            pendingCommands[i].ackReceived = true;
            pendingCommandCount--;

            Logger::logf("   ✓ Commande confirmée (retry=%d)", pendingCommands[i].retryCount);

            // Notifier le display : ACK reçu (Vert)
            if (displayManager != nullptr) {
                displayManager->setCommandStatus(CommandStatus::ACK_RECEIVED);
            }
            return true;
        }
    }
    return false;
}

/**
 * @brief Process BUOY_STATUS (protocole v2) — GATEWAY_DESIGN.md §3.3
 */
void LoRaCommunication::processBuoyStatus(const BuoyStatusPacketLora& status) {
    using namespace LoRaCodec;

    uint8_t buoyId = nibbleLo(status.buoyIds);   // filtrer sur le quartet BAS, jamais l'octet entier

    Logger::logf("✅ BUOY_STATUS reçu de Bouée #%d, acquitte commande type=%d (ts=%lu)",
                 buoyId, status.lastCmdCode, status.lastCmdTimestamp);

    // Acquittement implicite : la trame porte la derniere commande acceptee.
    // Un poll / heartbeat ne correspond a aucune commande en attente — normal.
    acknowledgePending(buoyId, status.lastCmdTimestamp, status.lastCmdCode);

    if (buoyId >= MAX_BUOYS) {
        Logger::logf("   ⚠️  BUOY_STATUS de Bouée #%d hors limites", buoyId);
        return;
    }

    int8_t index = addOrUpdateBuoy(buoyId);
    if (index < 0) {
        Logger::logf("   ⚠️  Impossible d'enregistrer Bouée #%d", buoyId);
        return;
    }

    BuoyStateLora& state = buoys[index].lastState;
    state.buoyId = buoyId;
    state.preparedBuoyId = nibbleHi(status.buoyIds);
    state.timestamp = millis();
    state.generalMode = (tEtatsGeneral)nibbleLo(status.modes);
    state.navigationMode = (tEtatsNav)nibbleHi(status.modes);
    state.monitoringStatus = status.monitoringStatus;
    state.sensorsValidities = status.sensorsValidities;
    state.gpsOk = hasBit(status.sensorsValidities, SensorsValidityBit::GPS_OK);
    state.headingOk = hasBit(status.sensorsValidities, SensorsValidityBit::HEADING_OK);
    state.yawRateOk = hasBit(status.sensorsValidities, SensorsValidityBit::YAWRATE_OK);
    state.latitude = state.gpsOk ? decodeDeg1e7(status.latGps) : 0.0;
    state.longitude = state.gpsOk ? decodeDeg1e7(status.lonGps) : 0.0;
    state.trueHeading = fromBam(status.trueHeading);
    state.distanceToCons = (uint8_t)((status.distanceToCons / 10 > 255) ? 255 : status.distanceToCons / 10);  // m, sature (champ v1)
    state.autoPilotThrottleCmde = status.autoPilotThrottleCmde;
    state.autoPilotRudderCmde = status.autoPilotRudderCmde;
    state.autoPilotTrueHeadingCmde = (int16_t)lroundf(fromBam(status.autoPilotTrueHeadingCmde));
    // Temperature et batterie ne sont pas dans la trame rapide : elles viennent
    // de la trame OBSERVABLE, demandee toutes les 30 s (main.cpp), et gardent
    // ici leur derniere valeur connue.

    buoys[index].lastUpdateTime = millis();
    buoys[index].lastRssi = lastRssi;
    newDataAvailable = true;

    Logger::logf("   ✓ État Bouée #%d mis à jour depuis BUOY_STATUS (genMode=%d, navMode=%d, hdg=%.0f, throttle=%d, dist=%u dm)",
                 buoyId, state.generalMode, state.navigationMode, state.trueHeading,
                 state.autoPilotThrottleCmde, status.distanceToCons);
}

/**
 * @brief Process OBSERVABLE (protocole v2) — GATEWAY_DESIGN.md §3.4
 */
void LoRaCommunication::processObservable(const ObservablePacketLora& obs) {
    using namespace LoRaCodec;

    if (obs.buoyId >= MAX_BUOYS) {
        Logger::logf("   ⚠️  OBSERVABLE de Bouée #%d hors limites", obs.buoyId);
        return;
    }
    int8_t index = addOrUpdateBuoy(obs.buoyId);
    if (index < 0) {
        return;
    }

    BuoyStateLora& state = buoys[index].lastState;
    state.buoyId = obs.buoyId;
    state.temperature = (uint8_t)((obs.temperature < 0) ? 0 : obs.temperature);  // champ v1 non signé
    state.remainingCapacity = obs.remainingCapacity;
    state.courseGps = fromBam(obs.courseGps);
    state.speedGps = obs.speedGps / 100.0f;
    state.nbSat = obs.nbSat;
    state.lastObservableTime = millis();
    buoys[index].rssiDownlink = obs.rssiDownlink;
    buoys[index].distanceToHome = obs.distanceToHome / 10.0f;   // décimètres → m

    buoys[index].lastUpdateTime = millis();
    buoys[index].lastRssi = lastRssi;
    newDataAvailable = true;

    Logger::logf("   ✓ Bouée #%d : temp=%d °C, batterie=%u %%, sat=%u, SOG=%.2f m/s, COG=%.0f°, pertes DL %u/%u, rssiDown=%d dBm, distHome=%.1f m",
                 obs.buoyId, obs.temperature, obs.remainingCapacity, obs.nbSat,
                 state.speedGps, state.courseGps,
                 obs.partialDlToBuoyLossNumber, obs.totalDlToBuoyLossNumber,
                 obs.rssiDownlink, buoys[index].distanceToHome);
}

/**
 * @brief Process ACK packet enriched with buoy state (protocole v1)
 */
void LoRaCommunication::processAck(const AckWithStatusPacketLora& ack) {
    Logger::logf("✅ ACK+State reçu de Bouée #%d pour commande type=%d (ts=%lu)", 
                 ack.buoyId, ack.commandType, ack.commandTimestamp);
    
    acknowledgePending(ack.buoyId, ack.commandTimestamp, (uint8_t)ack.commandType);
    
    // Update BuoyStateLora from ACK data - immediate display refresh
    if (ack.buoyId >= MAX_BUOYS) {
        Logger::logf("   ⚠️  ACK de Bouée #%d hors limites", ack.buoyId);
        return;
    }
    
    int8_t index = addOrUpdateBuoy(ack.buoyId);
    if (index < 0) {
        Logger::logf("   ⚠️  Impossible d'enregistrer Bouée #%d", ack.buoyId);
        return;
    }
    
    // Copy state data from ACK into stored BuoyStateLora
    BuoyStateLora& state = buoys[index].lastState;
    state.buoyId = ack.buoyId;
    state.timestamp = millis();  // Use current time as update time
    state.generalMode = (tEtatsGeneral)ack.generalMode;
    state.navigationMode = (tEtatsNav)ack.navigationMode;
    state.gpsOk = ack.gpsOk;
    state.headingOk = ack.headingOk;
    state.yawRateOk = ack.yawRateOk;
    state.temperature = ack.temperature;
    state.remainingCapacity = ack.remainingCapacity;
    state.distanceToCons = ack.distanceToCons;
    state.autoPilotThrottleCmde = ack.autoPilotThrottleCmde;
    state.autoPilotTrueHeadingCmde = ack.autoPilotTrueHeadingCmde;
    
    buoys[index].lastUpdateTime = millis();
    buoys[index].lastRssi = lastRssi;
    
    // Signal new data available: DisplayManager::update() picks this flag up and
    // redraws immediately. Do NOT call forceRefresh() here — it clears the whole
    // screen and would repaint everything on every incoming frame (flickering).
    newDataAvailable = true;

    Logger::logf("   ✓ État Bouée #%d mis à jour depuis ACK (genMode=%d, navMode=%d, throttle=%d)",
                 ack.buoyId, ack.generalMode, ack.navigationMode, ack.autoPilotThrottleCmde);
}

/**
 * @brief Process command retries
 */
void LoRaCommunication::processCommandRetries() {
    uint32_t currentTime = millis();
    
    for (int i = 0; i < MAX_PENDING_COMMANDS; i++) {
        if (pendingCommands[i].ackReceived) {
            continue;  // Already acknowledged
        }
        
        uint32_t elapsedTime = currentTime - pendingCommands[i].sentTime;
        
        // Check if ACK timeout
        if (elapsedTime >= ACK_TIMEOUT_MS) {
            if (pendingCommands[i].retryCount >= MAX_RETRY_COUNT) {
                // Max retries reached, give up
                Logger::logf("❌ LoRa: Commande timeout après %d tentatives (Bouée #%d, type=%d)", 
                             MAX_RETRY_COUNT + 1,
                             pendingCommands[i].command.targetBuoyId,
                             pendingCommands[i].command.command);
                
                // Notifier le display : timeout (Rouge)
                if (displayManager != nullptr) {
                    displayManager->setCommandStatus(CommandStatus::TIMEOUT);
                }
                
                // Mark as completed (failed)
                pendingCommands[i].ackReceived = true;
                pendingCommandCount--;
            } else {
                // Retry command
                pendingCommands[i].retryCount++;
                pendingCommands[i].sentTime = currentTime;
                
                Logger::logf("🔄 LoRa: Renvoi commande (tentative %d/%d) à Bouée #%d", 
                             pendingCommands[i].retryCount + 1,
                             MAX_RETRY_COUNT + 1,
                             pendingCommands[i].command.targetBuoyId);
                
                sendCommandPacket(pendingCommands[i].command);
            }
        }
    }
}


void LoRaCommunication::setDisplayManager(DisplayManager* display) {
    displayManager = display;
    Logger::log("✓ LoRa: DisplayManager attaché pour feedback visuel");
}