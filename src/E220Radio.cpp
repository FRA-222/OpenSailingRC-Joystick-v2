/**
 * @file E220Radio.cpp
 * @brief Pilote LoRaRadio des modules EBYTE E220 — code extrait de LoRaCommunication
 * @author Philippe Hubert
 * @date 2026
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC ecosystem and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#include "E220Radio.h"
#include "Logger.h"

#ifdef LORA_USE_SOFTWARE_M0M1
#include "HardwareConfig.h"   // LORA_M0_PIN / LORA_M1_PIN
#endif

E220Radio::E220Radio(HardwareSerial& uart, int8_t rx, int8_t tx)
    : serial(&uart), rxPin(rx), txPin(tx) {
    cfg.bandCode = LORA_BAND_CODE_433;
    cfg.channel = loRaBandProfile(LORA_BAND_CODE_433)->defaultChannel;
    cfg.powerDbm = loRaBandProfile(LORA_BAND_CODE_433)->defaultPowerDbm;
    cfg.airRate = LoRaAirRate::AIR_9600;
}

const char* E220Radio::moduleName() const {
    return (cfg.bandCode == LORA_BAND_CODE_433) ? "E220 433 MHz" : "E220 920 MHz (JP)";
}

float E220Radio::frequencyMHz() const {
    // Formules de la datasheet E220 : pas de 1 MHz en 433, 0.2 MHz en 920 (JP)
    return loRaChannelFrequencyMHz(cfg.bandCode, cfg.channel);
}

uint8_t E220Radio::txPowerRegister() const {
    // Voir le commentaire détaillé dans E220Radio.h : la table de puissance du
    // registre dépend de la bande, l'énumération de la bibliothèque n'est
    // valable que pour le variant JP.
    return loRaPowerRegister(cfg.bandCode, cfg.powerDbm);
}

bool E220Radio::available() {
    return serial->available() > 0;
}

bool E220Radio::receive(LoRaRxFrame& frame) {
    RecvFrame_t recvFrame;
    if (lora.RecieveFrame(&recvFrame) != 0 || recvFrame.recv_data_len == 0) {
        return false;
    }
    frame.len = recvFrame.recv_data_len;
    if (frame.len > sizeof(frame.data)) frame.len = sizeof(frame.data);
    memcpy(frame.data, recvFrame.recv_data, frame.len);
    frame.rssi = (int16_t)recvFrame.rssi;
    frame.snr = NAN;   // le E220 n'expose pas le SNR (voir LoRaCommunication.h)
    return true;
}

bool E220Radio::send(const uint8_t* data, size_t len) {
    // Broadcast à toutes les bouées, adresse 0x0000
    loraConfig.target_address = 0x0000;
    loraConfig.target_channel = cfg.channel;
    int result = lora.SendFrame(loraConfig, const_cast<uint8_t*>(data), (int)len);
    if (result != 0) {
        Logger::logf("✗ LoRa E220: SendFrame err=%d", result);
    }
    return result == 0;
}

const char* E220Radio::airRateName() const {
    switch (cfg.airRate) {
        case LoRaAirRate::AIR_2400:  return "2.4 kbps (SF9/BW125)";
        case LoRaAirRate::AIR_4800:  return "4.8 kbps (SF8/BW125)";
        case LoRaAirRate::AIR_9600:  return "9.6 kbps (SF7/BW125)";
        case LoRaAirRate::AIR_19200: return "19.2 kbps (SF6/BW125)";
        case LoRaAirRate::AIR_38400: return "38.4 kbps (SF5/BW125)";
        case LoRaAirRate::AIR_62500: return "62.5 kbps (SF5/BW500)";
    }
    return "?";
}

int16_t E220Radio::readAmbientNoiseRssi() {
    // Lecture des registres RSSI du E220 : C0 C1 C2 C3 <adresse> <longueur>, ici
    // 00 02. Le module repond C1 00 02 <bruit_ambiant> <rssi_derniere_trame>. Les
    // deux octets de RSSI sont en complement : valeur_dBm = octet - 256.
    // Meme commande que la bouee et la station sol. Sans l'adresse et la longueur
    // (code d'origine, 4 octets), le module ne repond jamais.
    //
    // rssi_ambient_noise_flag doit etre a RSSI_AMBIENT_NOISE_ENABLE dans la
    // config (c'est le cas, voir begin()) sans quoi le module ne repond pas.
    noiseReplySeen = false;
    while (serial->available()) serial->read();  // partir d'un tampon propre

    static const uint8_t request[6] = {0xC0, 0xC1, 0xC2, 0xC3, 0x00, 0x02};
    serial->write(request, sizeof(request));
    serial->flush();

    uint8_t resp[5];
    uint8_t len = 0;
    uint32_t deadline = millis() + 150;
    while (millis() < deadline && len < sizeof(resp)) {
        if (serial->available()) resp[len++] = (uint8_t)serial->read();
    }

    if (len == 0) {
        Logger::log("   ⚠️  Bruit ambiant : aucune reponse du module (commande C0C1C2C30002)");
        return LORA_NOISE_UNKNOWN;
    }

    String hex = "";
    for (uint8_t i = 0; i < len; i++) {
        // Présence du module : l'en-tête suffit, même si la valeur est inexploitable
        if (resp[i] == 0xC1) noiseReplySeen = true;
        if (resp[i] < 0x10) hex += "0";
        hex += String(resp[i], HEX);
        hex += " ";
    }
    Logger::logf("   📻 Bruit ambiant, reponse brute (%u o) : %s", len, hex.c_str());

    // On exige l'en-tete complet pour ne pas interpreter une trame de donnees
    // comme une reponse.
    if (len < sizeof(resp) || resp[0] != 0xC1 || resp[1] != 0x00 || resp[2] != 0x02) {
        Logger::log("   ⚠️  Bruit ambiant : format de reponse inattendu, valeur ignoree");
        return LORA_NOISE_UNKNOWN;
    }

    int16_t noise = (int16_t)resp[3] - 256;
    if (noise > -20 || noise < -140) {
        Logger::logf("   ⚠️  Bruit ambiant hors plage (%d dBm), valeur ignoree", (int)noise);
        return LORA_NOISE_UNKNOWN;
    }
    return noise;
}

// ─────────────────────────────────────────────────────────────────────────────
// Diagnostic de bruit — voir LoRaCommunication.h et GATEWAY_DESIGN.md §5.3
// ─────────────────────────────────────────────────────────────────────────────

void E220Radio::logNoiseProfile(uint32_t sampleCount) {
    // Repond a la PREMIERE question du diagnostic : la valeur bouge-t-elle ?
    // Un plancher de bruit reel varie de quelques dB d'un echantillon a l'autre.
    // Un plancher de LECTURE du module reste fige — et il n'y a alors aucun
    // decibel a recuperer, quel que soit le travail fait sur le materiel.
    const uint32_t MAX_SAMPLES = 32;
    if (sampleCount > MAX_SAMPLES) sampleCount = MAX_SAMPLES;
    if (sampleCount == 0) return;

    int16_t v[MAX_SAMPLES];
    uint32_t n = 0;

    Logger::logf("🔬 Profil de bruit — canal %d (%.3f MHz), %lu echantillons",
                 cfg.channel, frequencyMHz(), (unsigned long)sampleCount);

    uint32_t echecs = 0;
    for (uint32_t i = 0; i < sampleCount; i++) {
        int16_t r = readAmbientNoiseRssi();
        if (r != LORA_NOISE_UNKNOWN) {
            v[n++] = r;
            echecs = 0;
        } else if (++echecs >= 3) {
            // Inutile d'insister : si le module n'a pas repondu trois fois de
            // suite, il ne repondra pas davantage a la vingtieme. Repeter
            // l'echec ne fait que noyer le log de l'essai.
            Logger::logf("   ↳ abandon apres %lu echecs consecutifs", (unsigned long)echecs);
            break;
        }
        delay(50);
    }

    if (n == 0) {
        Logger::log("   ⚠️  Aucun echantillon valide — le module ne repond pas a C0C1C2C3.");
        Logger::log("   CAUSE STRUCTURELLE, verifiee le 05/09/2026 : le module est en");
        Logger::log("   UART_P2P_MODE, ou tout octet entrant par l'UART est EMIS PAR RADIO");
        Logger::log("   au lieu d'etre interprete comme une commande. Il n'existe donc aucun");
        Logger::log("   chemin de lecture du bruit ambiant en fonctionnement normal, et le");
        Logger::log("   bit RSSI_AMBIENT_NOISE_ENABLE n'y change rien (il a ete ecrit).");
        Logger::log("   ➜ Ne pas reessayer. Le plancher de bruit s'estime autrement : voir");
        Logger::log("     GATEWAY_DESIGN.md §5.3, par le PLATEAU du RSSI paquet.");
        return;
    }

    // Tri par insertion : n <= 32, inutile de faire mieux.
    for (uint32_t i = 1; i < n; i++) {
        int16_t k = v[i];
        int32_t j = (int32_t)i - 1;
        while (j >= 0 && v[j] > k) { v[j + 1] = v[j]; j--; }
        v[j + 1] = k;
    }

    int16_t vmin = v[0], vmax = v[n - 1], vmed = v[n / 2];
    int16_t spread = vmax - vmin;

    Logger::logf("   min %d | mediane %d | max %d dBm | dispersion %d dB (%lu/%lu valides)",
                 (int)vmin, (int)vmed, (int)vmax, (int)spread,
                 (unsigned long)n, (unsigned long)sampleCount);

    if (spread <= 1) {
        Logger::log("   ➜ Valeur FIGEE : c'est probablement un plancher de LECTURE du E220,");
        Logger::log("     pas un plancher de bruit. Aucun dB a recuperer de ce cote — ne pas");
        Logger::log("     engager de travail materiel sur cette base.");
    } else {
        Logger::logf("   ➜ Valeur VARIABLE (%d dB) : le relevé mesure bien du bruit reel.", (int)spread);
        if (vmed > -100) {
            Logger::logf("     Bruit thermique attendu en 125 kHz : ~-117 dBm. Ici %+d dB au-dessus.",
                         (int)(vmed + 117));
            Logger::log("     Refaire ce releve en changeant UNE condition a la fois, dans cet ordre :");
            Logger::log("       1. USB debranche, sur batterie   (suspect n.1 : bruit de mode commun)");
            Logger::log("       2. ESP-NOW coupe des DEUX cotes  (suspect n.2 : la bouee emet a 1 s,");
            Logger::log("          a quelques cm de son propre recepteur LoRa — GATEWAY_DESIGN §5.3)");
            Logger::log("       3. retroeclairage et ecran eteints");
            Logger::log("       4. antenne deportee de 20-30 cm du boitier");
        }
    }
}

void E220Radio::scanChannelNoise(uint8_t chFrom, uint8_t chTo) {
#ifndef LORA_USE_SOFTWARE_M0M1
    (void)chFrom; (void)chTo;
    Logger::log("🔬 Scan de canaux : INDISPONIBLE sur ce montage.");
    Logger::log("   Changer de canal impose de passer le module en mode configuration");
    Logger::log("   (M0=M1=1) puis de revenir en mode normal (M0=M1=0) pour lire le bruit.");
    Logger::log("   Avec un switch mecanique, la sequence n'est pas automatisable : il faut");
    Logger::log("   cabler M0/M1 sur deux GPIO et definir LORA_USE_SOFTWARE_M0M1.");
    Logger::log("   Repli : profil de bruit sur le canal courant, qui suffit a dire si le");
    Logger::log("   plancher est reel (voir ci-dessous).");
    logNoiseProfile(20);
#else
    if (chFrom > chTo) { uint8_t t = chFrom; chFrom = chTo; chTo = t; }
    if (chTo > 83) chTo = 83;

    Logger::logf("🔬 Scan de bruit, canaux %u a %u — %u relevés", chFrom, chTo,
                 (unsigned)(chTo - chFrom + 1));
    Logger::log("   ⚠️  Ecoute seule. La bande ISM 433 utilisable en EMISSION se limite aux");
    Logger::logf("      canaux %u et %u (433,05-434,79 MHz) : un canal calme hors de cette",
                 LORA_ISM433_CH_MIN, LORA_ISM433_CH_MAX);
    Logger::log("      plage se diagnostique mais ne s'exploite pas.");
    Logger::log("   ⚠️  Chaque changement de canal ecrit les parametres en flash du module.");
    Logger::log("      Reserver ce scan au diagnostic, pas a une boucle permanente.");

    uint8_t saved = cfg.channel;
    int16_t best = 0, worst = -200;
    uint8_t bestCh = saved;
    uint32_t valid = 0;

    for (uint8_t ch = chFrom; ch <= chTo; ch++) {
        if (!applyScanChannel(ch)) {
            Logger::logf("   CH%02u : changement de canal refuse", ch);
            continue;
        }
        int16_t r = readAmbientNoiseRssi();
        float f = 410.125f + (float)ch;
        if (r == LORA_NOISE_UNKNOWN) {
            Logger::logf("   CH%02u %.3f MHz : lecture indisponible", ch, f);
            continue;
        }
        bool ism = (ch >= LORA_ISM433_CH_MIN && ch <= LORA_ISM433_CH_MAX);
        Logger::logf("   CH%02u %.3f MHz : %d dBm%s", ch, f, (int)r, ism ? "   [ISM, exploitable]" : "");
        if (valid == 0 || r < best) { best = r; bestCh = ch; }
        if (r > worst) worst = r;
        valid++;
    }

    applyScanChannel(saved);

    if (valid < 2) {
        Logger::log("   ➜ Trop peu de relevés valides pour conclure.");
        return;
    }

    int16_t shape = worst - best;
    Logger::logf("   ➜ Plus calme : CH%02u a %d dBm | plus bruyant : %d dBm | amplitude %d dB",
                 bestCh, (int)best, (int)worst, (int)shape);

    if (shape <= 6) {
        Logger::log("   ➜ Profil PLAT : bruit large bande, donc AUTO-POLLUTION de la carte.");
        Logger::log("     Changer de canal ne servira a rien. Traiter le materiel :");
        Logger::log("       1. USB debranche, sur batterie   2. ESP-NOW coupe des deux cotes");
        Logger::log("       3. ecran eteint                  4. antenne deportee du boitier");
    } else {
        Logger::log("   ➜ Profil BOSSELE : interference EXTERNE.");
        Logger::logf("     Mais seuls les canaux %u et %u sont exploitables en emission.",
                     LORA_ISM433_CH_MIN, LORA_ISM433_CH_MAX);
        Logger::log("     Si les deux sont bruyants, le changement de canal ne sauve rien et");
        Logger::log("     le vrai repli est la bande 868/920 (voir LORA_DUAL_BAND_PLAN.md).");
    }
#endif
}

#ifdef LORA_USE_SOFTWARE_M0M1
bool E220Radio::applyScanChannel(uint8_t ch) {
    // Mode configuration : seul mode ou les registres sont accessibles.
    digitalWrite(LORA_M0_PIN, HIGH);
    digitalWrite(LORA_M1_PIN, HIGH);
    delay(60);

    loraConfig.own_channel = ch;
    loraConfig.target_channel = ch;
    int r = lora.InitLoRaSetting(loraConfig);

    // Retour en mode normal : la lecture du bruit ambiant (C0C1C2C3) s'y fait.
    digitalWrite(LORA_M0_PIN, LOW);
    digitalWrite(LORA_M1_PIN, LOW);
    delay(60);

    return (r == 0);
}
#endif

uint8_t E220Radio::airDataRateRegister() const {
    // Voir le commentaire détaillé dans LoRaCommunication.h : la structure de
    // REG0 diffère entre le variant JP et le E220-400T22S, et une mauvaise
    // valeur casse la parité UART du module.
    if (cfg.bandCode == LORA_BAND_CODE_433) {
        // E220-400T22S : bits[4:3] = 00 (8N1) pour toutes les valeurs
        // ci-dessous, bits[2:0] = débit air. Valeurs nominales de la datasheet
        // EBYTE ; la correspondance exacte vers SF/BW n'est pas vérifiée.
        switch (cfg.airRate) {
            case LoRaAirRate::AIR_2400:  return 0b010;  // défaut usine
            case LoRaAirRate::AIR_4800:  return 0b011;
            case LoRaAirRate::AIR_9600:  return 0b100;
            case LoRaAirRate::AIR_19200: return 0b101;
            case LoRaAirRate::AIR_38400: return 0b110;
            case LoRaAirRate::AIR_62500: return 0b111;
        }
        return 0b010;
    }
    // E220-900T22S(JP) : bits[4:0] encodent directement le couple SF/BW.
    switch (cfg.airRate) {
        case LoRaAirRate::AIR_2400:  return (uint8_t)BW125K_SF9;   // 1758 bps
        case LoRaAirRate::AIR_4800:  return (uint8_t)BW125K_SF8;   // 3125 bps
        case LoRaAirRate::AIR_9600:  return (uint8_t)BW125K_SF7;   // 5469 bps
        case LoRaAirRate::AIR_19200: return (uint8_t)BW125K_SF6;   // 9375 bps
        case LoRaAirRate::AIR_38400: return (uint8_t)BW125K_SF5;   // 15625 bps
        case LoRaAirRate::AIR_62500: return (uint8_t)BW500K_SF5;   // 62500 bps
    }
    return (uint8_t)BW125K_SF9;
}

bool E220Radio::begin(const LoRaRadioConfig& config) {
    cfg = config;

    Logger::logf("✓ LoRa: Initialisation E220 %s...",
                 (cfg.bandCode == LORA_BAND_CODE_433) ? "433 MHz" : "920 MHz (JP)");
    
    Logger::log("⚙️  LoRa mode will be determined by the M0/M1 switch position.");
    Logger::log("");
    Logger::log("INFO: M0/M1 controlled by HARDWARE SWITCH on module");
    Logger::log("  -> Switch OFF = configuration mode");
    Logger::log("  -> Switch ON = normal mode");
    Logger::log("");

#ifdef LORA_USE_SOFTWARE_M0M1
    // Configure M0 and M1 pins as outputs (si contrôle logiciel activé)
    pinMode(LORA_M0_PIN, OUTPUT);
    pinMode(LORA_M1_PIN, OUTPUT);
    delay(500);  // Wait for mode change
#else
    Logger::log("ℹ️  LoRa: M0/M1 contrôlés par SWITCH sur le module");
#ifdef LORA_MODE_CONFIGURATION
    Logger::log("   → Assurez-vous que le switch est sur OFF (config)");
#else
    Logger::log("   → Assurez-vous que le switch est sur ON (normal)");
#endif
    delay(500);
#endif
    
    // Initialize UART for E220-JP module
    lora.Init(serial, CONFIG_MODE_BAUD, SERIAL_8N1, rxPin, txPin);
    
    Logger::logf("✓ LoRa: UART2 initialisé (RX=GPIO%d, TX=GPIO%d, baud=%d)", 
                 rxPin, txPin, CONFIG_MODE_BAUD);
    
    // Test if Serial2 is available
    if (!*serial) {
        Logger::log("✗ LoRa: Serial2 non disponible!");
        return false;
    }
    
    // Clear any pending data in buffer
    while (serial->available()) {
        serial->read();
    }
    delay(100);
    
    Logger::log("✓ LoRa: Port série vérifié et nettoyé");
    Logger::log("");
    
    // Unified runtime behavior: test UART, prepare config and attempt to apply it.
    // If the module is in CONFIG mode (M0/M1=HIGH) the configuration will be applied.
    // If the module is in NORMAL mode (M0/M1=LOW) the InitLoRaSetting() call will
    // typically fail, and we fall back to using the existing configuration.

    // === UART COMMUNICATION TEST ===
    Logger::log("🔍 Test de communication UART...");
    serial->write(0xC1);
    serial->write(0xC1);
    serial->write(0xC1);
    serial->flush();
    delay(300);

    if (serial->available()) {
        Logger::log("✓ Module LoRa E220-JP répond correctement (UART test).");
        while (serial->available()) serial->read();
        // Le test UART est le SEUL indicateur fiable du mode reel. En mode
        // normal (P2P transparent) tout octet ecrit sur l'UART est EMIS PAR
        // RADIO et rien ne revient ; une reponse ne peut donc venir que du
        // mode configuration. Le dire explicitement : le mode ne se deduisait
        // jusqu'ici que de deux lignes eloignees, ce qui est une source
        // d'erreur garantie sur une flottille a configurer.
        Logger::log("");
        Logger::log("🔎 LoRa: MODULE EN MODE CONFIGURATION — la liaison radio est INACTIVE.");
        Logger::log("   Etat attendu UNIQUEMENT pour ecrire la configuration.");
        Logger::log("   ➜ Pour exploiter : basculer le switch M0/M1, COUPER L'ALIMENTATION,");
        Logger::log("     puis redemarrer. Un simple reset ne suffit pas — le firmware ne");
        Logger::log("     coupe jamais l'alimentation du module.");
    } else {
        Logger::log("ℹ️  Pas de réponse immédiate au test UART (possible si switch ON)");
        // Aucune reponse = mode normal : en P2P transparent, les octets ecrits
        // sur l'UART partent par radio et rien ne revient. C'est l'etat
        // d'exploitation.
        Logger::log("");
        Logger::log("🔎 LoRa: MODULE EN MODE NORMAL — liaison radio active.");
    }

    Logger::log("");

    // Set default configuration values
    lora.SetDefaultConfigValue(loraConfig);

    // Configure LoRa E220-JP parameters
    loraConfig.own_address = 0x0000;  // Adresse joystick / broadcast
    loraConfig.baud_rate = BAUD_115200;   // UART module en mode normal (LORA_UART_BAUD)
    loraConfig.air_data_rate = airDataRateRegister();
    loraConfig.subpacket_size = SUBPACKET_200_BYTE;
    loraConfig.rssi_ambient_noise_flag = RSSI_AMBIENT_NOISE_ENABLE;
    loraConfig.transmitting_power = txPowerRegister();
    loraConfig.own_channel = cfg.channel;
    loraConfig.rssi_byte_flag = RSSI_BYTE_ENABLE;
    loraConfig.transmission_method_type = UART_P2P_MODE;
    loraConfig.lbt_flag = LBT_DISABLE;
    loraConfig.wor_cycle = WOR_500MS;
    loraConfig.encryption_key = 0x1234;
    loraConfig.target_address = 0x0000;
    loraConfig.target_channel = cfg.channel;

    Logger::log("✓ LoRa: Configuration prepared");
    Logger::logf("   - Canal: %d (%.3f MHz)", cfg.channel, frequencyMHz());
    // String(v, BIN) supprime les zeros de tete : 0b010 s'afficherait "10", ce
    // qui se lit comme bits[4:3]=10, c'est-a-dire 8E1 — exactement le piege de
    // parite que cette trace sert a detecter. On pad sur 5 bits, largeur reelle
    // du champ REG0[4:0].
    String rateBits = String(airDataRateRegister(), BIN);
    while (rateBits.length() < 5) rateBits = "0" + rateBits;
    // Debit SOUHAITE : la ligne s'intitule « Configuration prepared », elle
    // decrit ce qu'on s'apprete a ecrire. Le constat de ce qui a reellement
    // ete applique vient juste apres la tentative d'ecriture.
    Logger::logf("   - Air data rate: %s - REG0 0b%s%s",
                 airRateName(),
                 rateBits.c_str(),
                 (cfg.bandCode == LORA_BAND_CODE_433) ? " (8N1)" : "");
    // Ancienne trace : « 0b11 (10 dBm) » en dur, alors que le registre écrit
    // valait 0b00 = 22 dBm. Elle reflète désormais la valeur réellement écrite.
    Logger::logf("   - Puissance: registre 0b%u%u (%d dBm)",
                 (unsigned)((txPowerRegister() >> 1) & 1), (unsigned)(txPowerRegister() & 1),
                 (int)cfg.powerDbm);
    Logger::log("");

    Logger::log("⏳ LoRa: Sending configuration to module (will succeed only if switch OFF)...");
    int result = lora.InitLoRaSetting(loraConfig);

    if (result == 0) {
        Logger::log("# LoRa: Module E220-JP configured successfully!");
        Logger::log("");
        Logger::log("ℹ️  IMPORTANT: Pour les prochains démarrages, mettez le switch M0/M1 sur ON.");
        Logger::log("");

#ifdef LORA_USE_SOFTWARE_M0M1
        // If we control M0/M1 via GPIO, set them LOW for normal mode
        digitalWrite(LORA_M0_PIN, LOW);
        digitalWrite(LORA_M1_PIN, LOW);
        Logger::log("✓ LoRa: Mode normal activé (M0=LOW, M1=LOW via GPIO)");
        delay(200);
#endif

    } else {
        Logger::log("📡 LoRa: Configuration command failed (assume switch ON - normal mode).");
        Logger::log(String("   Result code: ") + String(result));
        Logger::log("");
        Logger::log("   Using existing module configuration for normal operation.");
        Logger::log("");
        // Still call InitLoRaSetting to initialize internal mutex/state of library
        // (some libraries require this even if module rejects config)
        lora.InitLoRaSetting(loraConfig);
    }

    // Bascule de l'UART hote au debit du mode normal. Si la configuration
    // vient d'etre ecrite (switch OFF), le module reste a 9600 jusqu'au
    // redemarrage — rien ne lui est plus envoye d'ici la.
    serial->updateBaudRate(LORA_UART_BAUD);
    Logger::logf("✓ LoRa: UART hote a %d bauds (mode normal)", LORA_UART_BAUD);

    Logger::log("✓ LoRa: Ready to operate");
    Logger::log("");

    // Plancher de bruit du site, lu UNE fois, ici, parce que c'est le seul
    // moment ou l'UART est garanti silencieux : aucune trame n'a encore ete
    // recue. Le lire plus tard couterait des trames (voir LINK_POLL_NOISE).
    //
    // C'est ce qui rend exploitable le bilan de liaison : sans plancher de
    // bruit, un RSSI de -85 dBm ne dit pas si l'on est a 3 dB ou a 30 dB du
    // decrochage. La campagne du 30/08/2026 a bute exactement la-dessus
    // (GATEWAY_DESIGN.md § A.8).
    // Le module n'est en mode NORMAL que si l'ecriture de configuration a
    // ECHOUE : InitLoRaSetting() ne reussit qu'en mode configuration. Un succes
    // signifie donc switch sur OFF, et il ne faut alors surtout pas envoyer la
    // sequence de lecture du bruit — voir readAmbientNoiseRssi().
    const bool moduleEnModeConfig = (result == 0);
    configApplied = moduleEnModeConfig;

    if (!configApplied) {
        // Constat factuel, pas une alerte : avec le switch sur ON l'ecriture
        // echoue TOUJOURS, c'est le cas nominal. Un avertissement qui se
        // declenche a chaque demarrage devient invisible ; on se contente donc
        // de dire ce qui est, et ou regarder si la liaison ne passe pas.
        Logger::log("ℹ️  LoRa: configuration non ecrite a ce demarrage (switch M0/M1 sur ON).");
        Logger::log("   Le module utilise celle memorisee lors du dernier demarrage switch OFF.");
        Logger::log("   Les valeurs ci-dessus sont celles DEMANDEES par le firmware.");
        Logger::log("   Liaison muette ? verifier ce point en premier (GATEWAY_DESIGN §5.1).");
        Logger::log("");
    }

    if (moduleEnModeConfig) {
        Logger::log("ℹ️  LoRa: module en mode CONFIGURATION — mesure de bruit reportee.");
        Logger::log("   La configuration vient d'etre ecrite, dont le bit de bruit ambiant.");
        Logger::log("   ➜ Mettre le switch M0/M1 sur ON et REDEMARRER : c'est au demarrage");
        Logger::log("     suivant que le plancher de bruit sera mesure.");
        noiseFloor = LORA_NOISE_UNKNOWN;
    } else {
        // Cette lecture est aussi le seul moyen de savoir, en mode normal, si le
        // module est là : l'UART est muet sinon. Un module absent ou muet fait
        // échouer begin(), et main.cpp affiche l'erreur.
        bool responding = false;
        for (uint8_t i = 0; i < BOOT_PROBES && noiseFloor == LORA_NOISE_UNKNOWN; i++) {
            if (i > 0) delay(200);
            noiseFloor = readAmbientNoiseRssi();
            responding = responding || noiseReplySeen;
        }
        if (!responding) {
            Logger::logf("✗ LoRa: aucune reponse du E220 (%u lectures).", (unsigned)BOOT_PROBES);
            Logger::log("   Verifier : module branche, cable Grove, et bande du menu (433/920 = E220).");
            Logger::log("   Module neuf ou jamais regle a 115200 bauds : demarrer une fois switch");
            Logger::log("   M0/M1 sur OFF, couper l'alimentation, puis redemarrer switch sur ON.");
            return false;
        }
    }

    if (noiseFloor != LORA_NOISE_UNKNOWN) {
        Logger::logf("✓ LoRa: plancher de bruit mesure : %d dBm", (int)noiseFloor);
        if (noiseFloor > -100) {
            Logger::logf("   ⚠️  Bruit eleve — le bruit thermique attendu en 125 kHz est"
                         " d'environ -117 dBm. %d dB au-dessus : interference locale ou"
                         " rayonnement propre a suspecter, la portee en depend directement.",
                         (int)(noiseFloor + 117));
        }
    } else {
        Logger::log("ℹ️  LoRa: plancher de bruit non disponible — le bilan de liaison"
                    " affichera le RSSI sans rapport signal/bruit.");
    }
    Logger::log("");

#if LORA_NOISE_DIAG
    // Diagnostic de bruit — voir LORA_NOISE_DIAG dans LoRaCommunication.h.
    // Placé ici, avant tout trafic : l'UART du module est encore silencieux.
    // Sauté en mode configuration, pour la meme raison que la mesure de bruit.
    if (!moduleEnModeConfig) {
        Logger::log("");
        scanChannelNoise(LORA_SCAN_CH_MIN, LORA_SCAN_CH_MAX);
        Logger::log("");
    } else {
        Logger::log("ℹ️  LoRa: diagnostic de bruit saute (module en mode configuration).");
    }
#endif

    Logger::log("✓ LoRa: Prêt à recevoir");
    Logger::log("");

    return true;
}
