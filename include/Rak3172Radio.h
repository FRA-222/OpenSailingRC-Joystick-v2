/**
 * @file Rak3172Radio.h
 * @brief Pilote LoRaRadio du RAK3172 (Unit M5 LoRaWAN-EU868) en LoRa point à point
 * @author Philippe Hubert
 * @date 2026
 *
 * Le module est piloté en commandes AT RUI3 sur UART (115200 8N1), en mode
 * P2P et non LoRaWAN. Il transporte les trames de LoRaProtocol.h sans rien y
 * changer. Voir docs/LORA_868_RAK3172_DESIGN.md.
 *
 * Contrairement au E220, la configuration est dynamique : ni switch M0/M1 ni
 * démarrage en mode configuration. Seul le passage LoRaWAN → P2P (AT+NWM=0)
 * redémarre le module, une fois ; le mode est ensuite conservé. Fréquence,
 * modulation et puissance sont renvoyées à chaque begin().
 *
 * Échanges utilisés :
 *   AT+NWM=?  / AT+NWM=0                     mode réseau (0 = LoRa P2P)
 *   AT+P2P=<Hz>:<SF>:<BW>:<CR>:<préambule>:<dBm>
 *   AT+PRECV=65533                           réception continue (0 = arrêt)
 *   AT+PSEND=<hex>  → OK puis +EVT:TXP2P DONE
 *   +EVT:RXP2P:<rssi>:<snr>:<hex>            trame reçue (asynchrone)
 *
 * Un E220 et un RAK3172 ne s'entendent pas, même à fréquence égale : le E220
 * ajoute son propre en-tête. Tous les nœuds d'une liaison 868 ont un RAK3172.
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC ecosystem and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#ifndef RAK3172_RADIO_H
#define RAK3172_RADIO_H

#include <Arduino.h>
#include "LoRaRadio.h"
#include "LoRaBandProfiles.h"

// ── Modulation P2P : IDENTIQUE sur tous les nœuds 868 ────────────────────────
// SF7 / BW250 : le BUOY_STATUS de 58 o prend ~56 ms d'antenne (113 ms en
// BW125). Avec le polling à 1 s, la bouée reste vers 6 % de temps d'émission,
// sous la limite de 10 % de la sous-bande g3 (869,4-869,65 MHz, où tient
// exactement un canal de 250 kHz).
#define RAK_P2P_SF          7
#define RAK_P2P_BW_KHZ      250
#define RAK_P2P_CR          0     ///< 0 = 4/5
#define RAK_P2P_PREAMBLE    8

#define RAK_UART_BAUD       115200

/// Réception continue qui autorise l'émission (RUI3) ; repli sur 65534
#define RAK_PRECV_CONTINUOUS 65533

/// Fenêtre du suivi de temps d'émission
#define RAK_DUTY_WINDOW_MS  3600000UL

/**
 * @class Rak3172Radio
 * @brief RAK3172 en LoRa P2P sur un UART matériel
 */
class Rak3172Radio : public LoRaRadio {
public:
    /**
     * @param serial UART relié au module
     * @param rxPin  broche RX de l'ESP32 (reçoit du TX du module)
     * @param txPin  broche TX de l'ESP32 (envoie vers le RX du module)
     */
    Rak3172Radio(HardwareSerial& serial, int8_t rxPin, int8_t txPin);

    bool begin(const LoRaRadioConfig& config) override;
    bool send(const uint8_t* data, size_t len) override;
    bool available() override;
    bool receive(LoRaRxFrame& frame) override;
    bool hasSnr() const override { return true; }
    float dutyCyclePercent() const override;
    const char* moduleName() const override { return "RAK3172 868 MHz"; }
    const char* airRateName() const override { return "SF7/BW250 (~11 kbps)"; }

    /**
     * @brief Temps d'antenne d'une trame LoRa, en ms (formule Semtech AN1200.13)
     *
     * En-tête explicite, CRC, pas d'optimisation basse vitesse (inutile en SF7).
     */
    static float timeOnAirMs(size_t payloadLen);

private:
    HardwareSerial* serial;
    int8_t rxPin;
    int8_t txPin;
    LoRaRadioConfig cfg;
    bool ready = false;
    uint16_t precvValue = RAK_PRECV_CONTINUOUS;

    // Lecture ligne à ligne de l'UART. Une trame de 255 o fait 510 caractères
    // hexadécimaux, plus l'en-tête +EVT:RXP2P:-120:-20:
    static const size_t RAK_LINE_MAX = 560;
    char line[RAK_LINE_MAX];
    size_t lineLen = 0;
    bool lineOverflow = false;

    // Trames reçues en attente de receive() : l'événement RXP2P peut arriver
    // pendant que le pilote attend la réponse d'une commande.
    static const uint8_t RX_QUEUE = 4;
    LoRaRxFrame rxQueue[RX_QUEUE];
    uint8_t rxHead = 0;
    uint8_t rxCount = 0;

    // Dernière réponse de commande vue par pollSerial()
    enum class Reply : uint8_t { None, Ok, Error };   // OK et ERROR sont des macros ESP-IDF
    Reply lastReply = Reply::None;
    String lastReplyText;        ///< ligne d'erreur, ou valeur d'une requête (AT+X=?)
    String lastValue;            ///< dernière ligne qui n'est ni OK, ni erreur, ni événement
    bool txDone = false;         ///< +EVT:TXP2P DONE reçu

    // Temps d'émission : seaux de 1 minute sur l'heure glissante
    static const uint8_t DUTY_BUCKETS = 60;
    uint32_t dutyMs[DUTY_BUCKETS] = {0};
    uint32_t dutyBucketMinute[DUTY_BUCKETS] = {0};

    /** @brief Lit l'UART sans bloquer et traite chaque ligne complète */
    void pollSerial();
    void handleLine(const char* text);
    bool parseRxEvent(const char* text);

    /** @brief Envoie une commande AT et attend OK ou une erreur */
    bool command(const String& cmd, uint32_t timeoutMs = 500, bool quiet = false);

    /** @brief Envoie une requête (AT+X=?) et rend sa valeur */
    bool query(const String& cmd, String& value, uint32_t timeoutMs = 500);

    /** @brief Attend que le module réponde de nouveau à AT (après un redémarrage) */
    bool waitAlive(uint32_t timeoutMs);

    bool configureP2P();
    void noteAirtime(float ms);
};

#endif // RAK3172_RADIO_H
