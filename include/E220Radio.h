/**
 * @file E220Radio.h
 * @brief Pilote LoRaRadio des modules EBYTE E220 (900T22S(JP) 920 MHz, 400T22S 433 MHz)
 * @author Philippe Hubert
 * @date 2026
 *
 * Code extrait tel quel de LoRaCommunication (étape A.1 de
 * docs/LORA_868_RAK3172_DESIGN.md) : configuration par le switch M0/M1,
 * registres REG0/REG1, lecture du bruit ambiant (C0 C1 C2 C3), diagnostic de
 * bruit. Le comportement est inchangé.
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC ecosystem and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#ifndef E220_RADIO_H
#define E220_RADIO_H

#include <Arduino.h>
#include <M5_LoRa_E220_JP.h>
#include "LoRaRadio.h"
#include "LoRaBandProfiles.h"

// LoRa E220 module uses UART communication (Serial2), brochage dans HardwareConfig.h.
//
// IMPORTANT: M0/M1 pins sur le module M5Stack LoRa E220-JP
// sont contrôlées par un SWITCH sur le module:
// (positions telles que marquées sur le module)
// - Pour CONFIG: Switch sur OFF (M0=HIGH, M1=HIGH)
// - Pour NORMAL: Switch sur ON (M0=LOW, M1=LOW)
//
// CONFIGURATION DU MODE DE DÉMARRAGE
// Décommentez UNE SEULE des deux lignes suivantes:
#define LORA_MODE_NORMAL          // Mode normal (transmission/réception) - À UTILISER EN PRODUCTION
//#define LORA_MODE_CONFIGURATION   // Mode configuration (première fois ou changement de paramètres)
//
// Si votre module n'a pas de switch, décommentez LORA_USE_SOFTWARE_M0M1
// et connectez M0/M1 aux GPIOs LORA_M0_PIN / LORA_M1_PIN (HardwareConfig.h)
//
// #define LORA_USE_SOFTWARE_M0M1  // Décommentez si M0/M1 sont connectés aux GPIOs

// ── Diagnostic de bruit (§ scanChannelNoise / logNoiseProfile) ───────────────
// Passer à 1, flasher, lire la trace au démarrage, repasser à 0.
//
// Le diagnostic tourne AVANT tout trafic et monopolise l'UART du module : il
// n'a pas sa place dans un firmware d'exploitation. Le déclencher au démarrage
// plutôt que par un bouton est délibéré — on veut relever le bruit dans des
// conditions qu'on fait varier (USB branché/débranché, écran allumé/éteint,
// WiFi actif/coupé), et un redémarrage est justement la façon la plus simple
// de repartir d'un état propre entre deux relevés.
#define LORA_NOISE_DIAG 0

// Plage de canaux balayée par le scan. En 433, f = 410,125 + canal (MHz).
//
// ⚠️ ÉCOUTER n'est pas ÉMETTRE. Le balayage large est légitime en réception —
// il sert à voir la FORME du profil de bruit, ce qui distingue une pollution
// propre (profil plat) d'une interférence externe (profil bosselé). Mais la
// bande ISM 433 utilisable en émission ne va que de 433,05 à 434,79 MHz, soit
// les canaux 23 et 24 UNIQUEMENT. Voir logNoiseProfile() et GATEWAY_DESIGN §5.3.
#define LORA_SCAN_CH_MIN 0
#define LORA_SCAN_CH_MAX 83

// Canaux réellement exploitables en émission dans la bande ISM 433 MHz.
#define LORA_ISM433_CH_MIN 23   // 433,125 MHz — canal en service
#define LORA_ISM433_CH_MAX 24   // 434,125 MHz — le seul canal de repli

// UART hôte <-> module en mode normal (GATEWAY_DESIGN.md §5.1 point 2). Le mode
// configuration reste à CONFIG_MODE_BAUD (9600, imposé par le module). Identique
// bouée / joystick / passerelle : un module encore à 9600 dans son registre
// reste muet — refaire un démarrage switch M0/M1 OFF après ce changement.
#define LORA_UART_BAUD 115200

/**
 * @class E220Radio
 * @brief Module E220 sur un UART matériel
 */
class E220Radio : public LoRaRadio {
public:
    /**
     * @param serial UART relié au module
     * @param rxPin  broche RX de l'ESP32 (reçoit du TX du module)
     * @param txPin  broche TX de l'ESP32 (envoie vers le RX du module)
     */
    E220Radio(HardwareSerial& serial, int8_t rxPin, int8_t txPin);

    bool begin(const LoRaRadioConfig& config) override;
    bool send(const uint8_t* data, size_t len) override;
    bool available() override;
    bool receive(LoRaRxFrame& frame) override;
    int16_t noiseFloorDbm() const override { return noiseFloor; }
    int16_t readAmbientNoise() override { return readAmbientNoiseRssi(); }
    const char* moduleName() const override;
    const char* airRateName() const override;

    /**
     * @brief La configuration a-t-elle été réellement écrite dans le module ?
     *
     * `InitLoRaSetting()` ne réussit qu'en mode configuration (switch M0/M1 sur
     * OFF). Sur un démarrage normal elle échoue, et le module **conserve la
     * configuration qu'il avait en mémoire** — qui peut différer de celle que
     * le firmware vient d'afficher. Un débit air discordant coupe alors la
     * liaison sans le moindre message d'erreur (GATEWAY_DESIGN.md §5.1).
     */
    bool isConfigApplied() const { return configApplied; }

private:
    HardwareSerial* serial;
    int8_t rxPin;
    int8_t txPin;
    LoRaRadioConfig cfg;
    LoRa_E220_JP lora;                ///< LoRa E220 module instance
    LoRaConfigItem_t loraConfig;      ///< LoRa configuration structure
    bool configApplied = false;
    int16_t noiseFloor = LORA_NOISE_UNKNOWN;
    bool noiseReplySeen = false;      ///< La dernière lecture du bruit a reçu une réponse (en-tête C1)

    /// Lectures du bruit tentées au démarrage avant de déclarer le E220 absent : une
    /// seule peut échouer si une trame arrive au même moment
    static const uint8_t BOOT_PROBES = 3;

    float frequencyMHz() const;

    /**
     * @brief Valeur du registre de puissance pour la bande courante
     *
     * ATTENTION : l'énumération TX_POWER_* de la bibliothèque est étiquetée pour
     * le variant JP. Le champ fait 2 bits dans REG1 et sa table de correspondance
     * dépend de la bande :
     *   - E220-900T22S(JP) : 0b00 = 13 dBm (maxi ARIB), 0b01 = 12, 0b10 = 7, 0b11 = 0
     *   - E220-400T22S     : 0b00 = 22 dBm, 0b01 = 17, 0b10 = 13, 0b11 = 10 dBm
     * La valeur est donc déduite de la puissance en dBm par le profil de bande
     * (LoRaBandProfiles.h), jamais écrite en dur. 22 dBm en 433 dépasse la
     * limite européenne de 10 mW : le choix se fait dans le menu de configuration.
     */
    uint8_t txPowerRegister() const;

    /**
     * @brief Champ « air data rate » (REG0) pour la bande courante
     *
     * PIÈGE : le registre REG0 n'a PAS la même structure selon la variante.
     *   - E220-900T22S(JP) : bits[4:0] encodent le couple SF/BW (firmware JP
     *     spécifique). BW125K_SF9 = 0b10000 = 1758 bps.
     *   - E220-400T22S (et toute la famille EBYTE standard) :
     *       bits[4:3] = parité UART (00 = 8N1)
     *       bits[2:0] = débit air (0b010 = 2.4 kbps = SF9/BW125, défaut usine)
     *
     * Écrire BW125K_SF9 (0b10000) sur un module 433 met donc les bits de parité
     * à 0b10, soit 8E1, alors que l'ESP32 continue d'émettre en 8N1 : le module
     * devient sourd dès la fin de la configuration et plus aucune trame ne
     * passe. On écrit 0b010 en 433, qui donne 8N1 + 2.4 kbps, soit la même
     * modulation physique SF9/BW125 que le 920.
     *
     * Note de récupération : en mode configuration (switch M0/M1 sur OFF) le
     * module force son UART à 9600 8N1, un module déjà mal configuré reste donc
     * reprogrammable.
     */
    uint8_t airDataRateRegister() const;

    /**
     * @brief Lit le RSSI de bruit ambiant du module (commande C0 C1 C2 C3 00 02)
     *
     * Seule grandeur du E220 qui approche le SNR : le bruit ambiant permet de
     * calculer un rapport signal/bruit ≈ RSSI_paquet − RSSI_bruit, là où la
     * « marge » d'une version précédente comparait le RSSI à la sensibilité de
     * datasheet — comparaison sans objet, puisque le RSSI plafonne au bruit.
     *
     * ⚠️ Consomme la réponse sur le MÊME UART que les trames de données. À
     * n'appeler que lorsque le lien est silencieux : cette fonction est appelée
     * une fois en fin de begin(), avant tout trafic. Voir LINK_POLL_NOISE.
     *
     * ⚠️⚠️ **NE JAMAIS APPELER EN MODE CONFIGURATION** (M0=M1=1). En mode
     * normal, `C0 C1 C2 C3` est la commande documentée de lecture du RSSI. En
     * mode configuration, `C0` est au contraire le code d'**écriture de
     * registres**, et les trois octets suivants sont lus comme adresse,
     * longueur et donnée : on enverrait une écriture malformée au module.
     * L'appelant doit garantir le mode normal — voir la garde dans begin().
     *
     * @return RSSI de bruit en dBm, ou LORA_NOISE_UNKNOWN si la lecture échoue
     */
    int16_t readAmbientNoiseRssi();

    /**
     * @brief Profil de bruit sur le canal courant — toujours disponible
     *
     * Lit le bruit ambiant N fois et affiche min / médiane / max / dispersion.
     * C'est le relevé qui répond à la première question du diagnostic : **la
     * valeur bouge-t-elle ?** Un vrai plancher de bruit varie de quelques dB
     * d'un échantillon à l'autre ; un plancher de *lecture* du module reste
     * figé, et il n'y a alors aucun décibel à récupérer.
     *
     * Ne nécessite aucun changement de canal, donc fonctionne switch M0/M1 en
     * position normale — contrairement à scanChannelNoise().
     */
    void logNoiseProfile(uint32_t sampleCount);

    /**
     * @brief Balayage du bruit ambiant canal par canal
     *
     * Le diagnostic qui commande tout le reste : la **forme** du profil dit
     * d'où vient le bruit.
     *   - profil plat sur toute la plage → bruit large bande, donc pollution
     *     propre à la carte (découpage, horloges, écran, câble USB) ; changer
     *     de canal ne servirait à rien ;
     *   - profil bosselé, avec des canaux nettement plus calmes → interférence
     *     externe.
     *
     * ⚠️ Exige LORA_USE_SOFTWARE_M0M1 : changer de canal impose de passer le
     * module en mode configuration (M0=M1=1) puis de revenir en mode normal
     * (M0=M1=0) pour lire le bruit. Avec un switch mécanique, la séquence n'est
     * pas automatisable ; la fonction le signale et se replie sur
     * logNoiseProfile().
     */
    void scanChannelNoise(uint8_t chFrom, uint8_t chTo);

#ifdef LORA_USE_SOFTWARE_M0M1
    /** @brief Bascule le module sur un canal, le temps d'un relevé de bruit */
    bool applyScanChannel(uint8_t ch);
#endif
};

#endif // E220_RADIO_H
