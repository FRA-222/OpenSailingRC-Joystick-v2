/**
 * @file RakSniffer.cpp
 * @brief Outil de banc : écoute LoRa 868 P2P (RAK3172) et trace chaque trame reçue
 * @author Philippe Hubert
 * @date 2026
 *
 * Firmware autonome, pour un second Core2 équipé d'une Unit LoRaWAN-EU868 :
 * il valide l'émission du joystick en 868 avant que la bouée sache le faire.
 * Mêmes réglages radio que le joystick (Rak3172Radio.h, LoRaBandProfiles.h).
 *
 *   pio run -e rak-p2p-sniffer -t upload && pio device monitor --baud 115200
 *
 * Voir docs/LORA_868_RAK3172_DESIGN.md (étape A.5).
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC-Joystick-v2 project and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#include <M5Unified.h>
#include "HardwareConfig.h"
#include "Logger.h"
#include "LoRaProtocol.h"
#include "LoRaBandProfiles.h"
#include "Rak3172Radio.h"

/// Canal écouté : doit être celui du joystick (3 = 869,525 MHz par défaut)
// Bande écoutée : LORA_BAND_CODE_868, LORA_BAND_CODE_915 ou LORA_BAND_CODE_923
#ifndef SNIFFER_BAND
#define SNIFFER_BAND LORA_BAND_CODE_868
#endif

#ifndef SNIFFER_CHANNEL
#define SNIFFER_CHANNEL 3
#endif

static Rak3172Radio defaultRadio(Serial2, LORA_RX_PIN, LORA_TX_PIN);
static Rak3172Radio* radio = &defaultRadio;
static uint32_t frameCount = 0;

static const char* typeName(uint8_t type) {
    switch ((LoRaMessageType)type) {
        case LoRaMessageType::COMMAND:                 return "COMMAND";
        case LoRaMessageType::ACK:                     return "ACK";
        case LoRaMessageType::BUOY_STATUS:             return "BUOY_STATUS";
        case LoRaMessageType::OBSERVABLE:              return "OBSERVABLE";
        case LoRaMessageType::COMMAND_POS:             return "COMMAND_POS";
        case LoRaMessageType::COMMAND_BUOY_STATUS:     return "COMMAND_BUOY_STATUS";
        case LoRaMessageType::COMMAND_POS_BUOY_STATUS: return "COMMAND_POS_BUOY_STATUS";
        case LoRaMessageType::OBSERVABLE2:             return "OBSERVABLE2";
        case LoRaMessageType::OBSERVABLE_GPS:          return "OBSERVABLE_GPS";
    }
    return "?";
}

/**
 * @brief Sonde de câblage : envoie AT sur chaque port Grove, dans les deux sens
 *
 * Diagnostic quand le module ne répond pas : affiche les octets reçus pour
 * chaque couple (RX, TX) et chaque débit. Le couple qui répond « OK » est le bon.
 *
 * @return true et le couple trouvé si un port a répondu OK à 115200 bauds
 */
static bool probeWiring(int8_t& okRx, int8_t& okTx) {
    bool found = false;
    struct Pins { const char* name; int8_t rx; int8_t tx; };
    const Pins pins[] = {
        { "Port B droit",   36, 26 },   // GPIO36 entree seule : pas de sens inverse
        { "Port C droit",   13, 14 }, { "Port C inverse", 14, 13 },
        { "Port A droit",   33, 32 }, { "Port A inverse", 32, 33 },
    };
    const uint32_t bauds[] = { 115200, 9600 };
    Logger::log("--- Sonde de cablage (AT) ---");
    for (const Pins& p : pins) {
        for (uint32_t baud : bauds) {
            Serial2.end();
            Serial2.begin(baud, SERIAL_8N1, p.rx, p.tx);
            delay(50);
            while (Serial2.available()) Serial2.read();
            Serial2.print("AT\r\n");
            uint8_t buf[48];
            size_t n = 0;
            uint32_t t0 = millis();
            while (millis() - t0 < 400 && n < sizeof(buf)) {
                if (Serial2.available()) buf[n++] = (uint8_t)Serial2.read();
            }
            String txt;
            for (size_t i = 0; i < n; i++) {
                char c = (char)buf[i];
                txt += (c >= 32 && c < 127) ? String(c) : String(".");
            }
            Logger::logf("%-15s RX=%2d TX=%2d %6lu : %u o %s", p.name, p.rx, p.tx,
                         (unsigned long)baud, (unsigned)n, txt.c_str());
            if (!found && baud == 115200 && txt.indexOf("OK") >= 0) {
                found = true;
                okRx = p.rx;
                okTx = p.tx;
            }
        }
    }
    Serial2.end();
    return found;
}

void setup() {
    auto cfg = M5.config();
    M5.begin(cfg);
    Logger::init(true, true);
    Logger::log("=== RAK3172 P2P sniffer ===");

    LoRaRadioConfig rc;
    rc.bandCode = SNIFFER_BAND;
    rc.channel = loRaSanitizeChannel(SNIFFER_BAND, SNIFFER_CHANNEL);   // hors plage : canal par défaut de la bande
    rc.powerDbm = 5;   // écoute seule : puissance minimale
    rc.airRate = LoRaAirRate::AIR_9600;

    if (!radio->begin(rc)) {
        Logger::log("✗ Module non initialise sur le port par defaut.");
        int8_t rx = -1, tx = -1;
        if (probeWiring(rx, tx)) {
            Logger::logf("➜ Module trouve sur RX=%d TX=%d, nouvel essai.", rx, tx);
            radio = new Rak3172Radio(Serial2, rx, tx);
        }
        if (rx < 0 || !radio->begin(rc)) {
            Logger::log("Arret.");
            while (true) delay(1000);
        }
    }
    Logger::logf("Ecoute %.3f MHz...", loRaChannelFrequencyMHz(rc.bandCode, rc.channel));
}

void loop() {
    LoRaRxFrame f;
    while (radio->receive(f)) {
        frameCount++;
        const uint8_t type = f.len ? f.data[0] : 0;
        const size_t expected = loRaFrameSize(type);
        Logger::logf("#%lu %s (0x%02X) %u o%s | RSSI %d dBm | SNR %.0f dB",
                     (unsigned long)frameCount, typeName(type), type, (unsigned)f.len,
                     (expected && expected != f.len) ? " ⚠️ taille" : "",
                     (int)f.rssi, f.snr);
        String hex;
        for (size_t i = 0; i < f.len; i++) {
            if (f.data[i] < 0x10) hex += "0";
            hex += String(f.data[i], HEX);
        }
        Logger::setLcdOutput(false);
        Logger::log("   " + hex);
        Logger::setLcdOutput(true);
    }
    delay(2);
}
