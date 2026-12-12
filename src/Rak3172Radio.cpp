/**
 * @file Rak3172Radio.cpp
 * @brief Pilote LoRaRadio du RAK3172 en LoRa P2P (commandes AT RUI3)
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

#include "Rak3172Radio.h"
#include "Logger.h"
#include <math.h>
#include <stdlib.h>

// Trace de chaque ligne reçue du module hors trames (bannière, valeurs,
// erreurs) pendant begin() ; mettre à 1 pour la garder en exploitation.
#define RAK_TRACE_ALL_LINES 0

namespace {

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/// Décode une chaîne hexadécimale ; false si invalide ou trop longue
bool decodeHex(const char* hex, uint8_t* out, size_t outMax, size_t& outLen) {
    size_t n = strlen(hex);
    if (n == 0 || (n & 1) || n / 2 > outMax) return false;
    for (size_t i = 0; i < n; i += 2) {
        int hi = hexNibble(hex[i]);
        int lo = hexNibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i / 2] = (uint8_t)((hi << 4) | lo);
    }
    outLen = n / 2;
    return true;
}

/// Bande passante en code RUI3 (0 = 125, 1 = 250, 2 = 500 kHz)
int bandwidthCode(int kHz) {
    switch (kHz) {
        case 125: return 0;
        case 250: return 1;
        case 500: return 2;
        default:  return 0;
    }
}

bool isLoggerVerbose = (RAK_TRACE_ALL_LINES != 0);

} // namespace

Rak3172Radio::Rak3172Radio(HardwareSerial& uart, int8_t rx, int8_t tx)
    : serial(&uart), rxPin(rx), txPin(tx) {
    cfg.bandCode = LORA_BAND_CODE_868;
    cfg.channel = loRaBandProfile(LORA_BAND_CODE_868)->defaultChannel;
    cfg.powerDbm = loRaBandProfile(LORA_BAND_CODE_868)->defaultPowerDbm;
    cfg.airRate = LoRaAirRate::AIR_9600;
}

const char* Rak3172Radio::moduleName() const {
    switch (cfg.bandCode) {
        case LORA_BAND_CODE_915: return "RAK3172 915 MHz";
        case LORA_BAND_CODE_923: return "RAK3172 923 MHz";
        default:                 return "RAK3172 868 MHz";
    }
}

const char* Rak3172Radio::airRateName() const {
    switch (loRaBandwidthKHz(cfg.bandCode)) {
        case 125: return "SF7/BW125 (~5.5 kbps)";
        case 500: return "SF7/BW500 (~22 kbps)";
        default:  return "SF7/BW250 (~11 kbps)";
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Lecture de l'UART
// ─────────────────────────────────────────────────────────────────────────────

void Rak3172Radio::pollSerial() {
    while (serial->available() > 0) {
        char c = (char)serial->read();
        if (c == '\n') {
            if (!lineOverflow && lineLen > 0) {
                line[lineLen] = '\0';
                handleLine(line);
            } else if (lineOverflow) {
                Logger::log("⚠️  RAK3172: ligne trop longue ignoree");
            }
            lineLen = 0;
            lineOverflow = false;
        } else if (c == '\r') {
            // fin de ligne <CR><LF> : le \n suffit
        } else if (lineLen < RAK_LINE_MAX - 1) {
            line[lineLen++] = c;
        } else {
            lineOverflow = true;
        }
    }
}

void Rak3172Radio::handleLine(const char* text) {
    if (strcmp(text, "OK") == 0) {
        lastReply = Reply::Ok;
        return;
    }
    // Codes d'erreur RUI3 : AT_ERROR, AT_PARAM_ERROR, AT_BUSY_ERROR, ...
    if (strncmp(text, "AT_", 3) == 0 || strncmp(text, "ERROR", 5) == 0) {
        lastReply = Reply::Error;
        lastReplyText = text;
        return;
    }
    if (strncmp(text, "+EVT:TXP2P", 10) == 0) {
        txDone = true;
        return;
    }
    if (strncmp(text, "+EVT:", 5) == 0) {
        if (!parseRxEvent(text) && isLoggerVerbose) {
            Logger::logf("   RAK3172 < %s", text);
        }
        return;
    }
    if (strncmp(text, "AT", 2) == 0) {
        // Écho d'une commande (AT+X=?, AT+X=v) : ignoré. Une réponse de requête
        // RUI3 reprend le nom de la commande : « AT+NWM=0 ».
        size_t n = strlen(text);
        const char* eq = strchr(text, '=');
        if (eq && !(n >= 2 && text[n - 2] == '=' && text[n - 1] == '?')) {
            lastValue = String(eq + 1);
        }
        return;
    }
    // Bannière de démarrage, valeur nue d'une requête, etc.
    lastValue = text;
    if (isLoggerVerbose) {
        Logger::logf("   RAK3172 < %s", text);
    }
}

bool Rak3172Radio::parseRxEvent(const char* text) {
    // Format RUI3 : +EVT:RXP2P:<rssi>:<snr>:<hex>
    static const char PREFIX[] = "+EVT:RXP2P:";
    if (strncmp(text, PREFIX, sizeof(PREFIX) - 1) != 0) {
        return false;   // +EVT:RXP2P RECEIVE TIMEOUT, autres événements
    }
    const char* p = text + sizeof(PREFIX) - 1;
    char* end = nullptr;
    long rssi = strtol(p, &end, 10);
    if (end == p || *end != ':') return false;
    p = end + 1;
    long snr = strtol(p, &end, 10);
    if (end == p || *end != ':') return false;
    p = end + 1;

    if (rxCount == RX_QUEUE) {
        // File pleine : on perd la plus ancienne plutôt que la plus récente
        rxHead = (rxHead + 1) % RX_QUEUE;
        rxCount--;
        Logger::log("⚠️  RAK3172: file de reception pleine, trame la plus ancienne perdue");
    }
    LoRaRxFrame& f = rxQueue[(rxHead + rxCount) % RX_QUEUE];
    if (!decodeHex(p, f.data, sizeof(f.data), f.len)) {
        Logger::logf("⚠️  RAK3172: charge utile invalide (%u caracteres)", (unsigned)strlen(p));
        return true;
    }
    f.rssi = (int16_t)rssi;
    f.snr = (float)snr;
    rxCount++;
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Commandes AT
// ─────────────────────────────────────────────────────────────────────────────

bool Rak3172Radio::command(const String& cmd, uint32_t timeoutMs, bool quiet) {
    pollSerial();   // vider ce qui précède
    lastReply = Reply::None;
    lastReplyText = "";
    serial->print(cmd);
    serial->print("\r\n");

    uint32_t start = millis();
    while (millis() - start < timeoutMs) {
        pollSerial();
        if (lastReply != Reply::None) break;
        delay(1);
    }
    if (lastReply == Reply::Ok) return true;
    if (!quiet) {
        Logger::logf("✗ RAK3172: %s -> %s", cmd.c_str(),
                     lastReply == Reply::Error ? lastReplyText.c_str() : "pas de reponse");
    }
    return false;
}

bool Rak3172Radio::query(const String& cmd, String& value, uint32_t timeoutMs) {
    lastValue = "";
    if (!command(cmd, timeoutMs, true)) return false;
    value = lastValue;
    value.trim();
    return true;
}

bool Rak3172Radio::waitAlive(uint32_t timeoutMs) {
    uint32_t start = millis();
    while (millis() - start < timeoutMs) {
        if (command("AT", 300, true)) return true;
    }
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
// Initialisation
// ─────────────────────────────────────────────────────────────────────────────

bool Rak3172Radio::configureP2P() {
    // Fréquence arrondie au kHz : 869.525f * 1e6 n'est pas exact en float
    const float mhz = loRaChannelFrequencyMHz(cfg.bandCode, cfg.channel);
    const unsigned long hz = (unsigned long)lroundf(mhz * 1000.0f) * 1000UL;
    const int bw = loRaBandwidthKHz(cfg.bandCode);

    // La documentation RUI3 donne la bande passante tantôt en kHz (125/250/500),
    // tantôt en code (0/1/2) selon les versions : on essaie les deux.
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "AT+P2P=%lu:%d:%d:%d:%d:%d", hz, RAK_P2P_SF, bw,
             RAK_P2P_CR, RAK_P2P_PREAMBLE, (int)cfg.powerDbm);
    bool ok = command(cmd, 1000, true);
    if (!ok) {
        snprintf(cmd, sizeof(cmd), "AT+P2P=%lu:%d:%d:%d:%d:%d", hz, RAK_P2P_SF,
                 bandwidthCode(bw), RAK_P2P_CR, RAK_P2P_PREAMBLE, (int)cfg.powerDbm);
        ok = command(cmd, 1000);
    }
    if (!ok) {
        Logger::log("✗ RAK3172: configuration P2P refusee");
        return false;
    }
    Logger::logf("✓ RAK3172: %s", cmd);

    String readback;
    if (query("AT+P2P=?", readback)) {
        Logger::logf("   - Relu : %s", readback.c_str());
    }
    Logger::logf("   - Canal %u : %.3f MHz, SF%d/BW%d, %d dBm", (unsigned)cfg.channel, mhz,
                 RAK_P2P_SF, bw, (int)cfg.powerDbm);
    return true;
}

bool Rak3172Radio::begin(const LoRaRadioConfig& config) {
    cfg = config;
    ready = false;
    isLoggerVerbose = true;   // bannière et valeurs tracées pendant l'initialisation

    Logger::logf("✓ LoRa: Initialisation %s (P2P)...", moduleName());
    Logger::log("ℹ️  Configuration dynamique par commandes AT : pas de switch M0/M1.");

    serial->begin(RAK_UART_BAUD, SERIAL_8N1, rxPin, txPin);
    delay(100);
    while (serial->available()) serial->read();
    Logger::logf("✓ LoRa: UART initialise (RX=GPIO%d, TX=GPIO%d, %d bauds)", rxPin, txPin, RAK_UART_BAUD);

    if (!waitAlive(2000)) {
        Logger::log("✗ RAK3172: aucune reponse a AT.");
        Logger::log("   Verifier : module branche a la place du E220, cable Grove, 115200 bauds,");
        Logger::log("   et que la bande choisie dans le menu correspond au module (868/915/923 = RAK3172).");
        isLoggerVerbose = (RAK_TRACE_ALL_LINES != 0);
        return false;
    }

    String value;
    if (query("AT+VER=?", value)) {
        Logger::logf("✓ RAK3172: firmware %s", value.c_str());
    }

    // Mode réseau : 0 = LoRa P2P. Le changement redémarre le module, une seule
    // fois : le mode est ensuite conservé à travers les coupures.
    if (!query("AT+NWM=?", value)) value = "?";
    if (value != "0") {
        Logger::logf("ℹ️  RAK3172: mode reseau %s -> passage en LoRa P2P (AT+NWM=0), redemarrage du module...",
                     value.c_str());
        serial->print("AT+NWM=0\r\n");
        delay(1500);
        if (!waitAlive(8000)) {
            Logger::log("✗ RAK3172: le module ne repond plus apres AT+NWM=0");
            isLoggerVerbose = (RAK_TRACE_ALL_LINES != 0);
            return false;
        }
        if (!query("AT+NWM=?", value) || value != "0") {
            Logger::logf("✗ RAK3172: mode P2P non obtenu (NWM=%s)", value.c_str());
            isLoggerVerbose = (RAK_TRACE_ALL_LINES != 0);
            return false;
        }
    }
    Logger::log("✓ RAK3172: mode LoRa P2P");

    // Le module reste alimente quand seul l'ESP32 redemarre (5 V externe, televersement) :
    // il peut etre encore en reception continue (AT+PRECV) de la session precedente, et
    // RUI3 refuse alors AT+P2P= (« P2P_RX_ON already », AT_BUSY_ERROR). On coupe la
    // reception avant de configurer ; sans effet si elle n'etait pas active.
    command("AT+PRECV=0", 500, true);

    if (!configureP2P()) {
        isLoggerVerbose = (RAK_TRACE_ALL_LINES != 0);
        return false;
    }

    precvValue = RAK_PRECV_CONTINUOUS;
    if (!command(String("AT+PRECV=") + precvValue, 500, true)) {
        precvValue = 65534;
        if (!command(String("AT+PRECV=") + precvValue, 500)) {
            Logger::log("✗ RAK3172: reception continue impossible");
            isLoggerVerbose = (RAK_TRACE_ALL_LINES != 0);
            return false;
        }
    }
    Logger::logf("✓ RAK3172: reception continue (AT+PRECV=%u)", (unsigned)precvValue);
    Logger::logf("   Temps d'antenne : %.1f ms (commande 15 o), %.1f ms (BUOY_STATUS 58 o)",
                 timeOnAirMs(15, loRaBandwidthKHz(cfg.bandCode)),
                 timeOnAirMs(58, loRaBandwidthKHz(cfg.bandCode)));
    Logger::log("✓ LoRa: Prêt à recevoir");
    Logger::log("");

    isLoggerVerbose = (RAK_TRACE_ALL_LINES != 0);
    ready = true;
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Émission / réception
// ─────────────────────────────────────────────────────────────────────────────

bool Rak3172Radio::send(const uint8_t* data, size_t len) {
    if (!ready || len == 0 || len > 255) return false;

    static const char HEX_DIGITS[] = "0123456789ABCDEF";
    String cmd;
    cmd.reserve(10 + 2 * len);
    cmd = "AT+PSEND=";
    for (size_t i = 0; i < len; i++) {
        cmd += HEX_DIGITS[data[i] >> 4];
        cmd += HEX_DIGITS[data[i] & 0x0F];
    }

    // La réception continue peut refuser l'émission : on l'arrête, on émet,
    // puis on la réarme. Les trames arrivées entre-temps restent en file.
    command("AT+PRECV=0", 300, true);

    txDone = false;
    bool ok = command(cmd, 500);
    if (ok) {
        const float toa = timeOnAirMs(len, loRaBandwidthKHz(cfg.bandCode));
        uint32_t start = millis();
        while (!txDone && millis() - start < (uint32_t)toa + 500) {
            pollSerial();
            delay(1);
        }
        if (txDone) {
            noteAirtime(toa);
        } else {
            Logger::log("✗ RAK3172: +EVT:TXP2P DONE non recu");
            ok = false;
        }
    }

    command(String("AT+PRECV=") + precvValue, 300);
    return ok;
}

bool Rak3172Radio::available() {
    pollSerial();
    return rxCount > 0;
}

bool Rak3172Radio::receive(LoRaRxFrame& frame) {
    pollSerial();
    if (rxCount == 0) return false;
    frame = rxQueue[rxHead];
    rxHead = (rxHead + 1) % RX_QUEUE;
    rxCount--;
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Temps d'émission
// ─────────────────────────────────────────────────────────────────────────────

float Rak3172Radio::timeOnAirMs(size_t payloadLen, int bwKHz) {
    const int sf = RAK_P2P_SF;
    const int cr = RAK_P2P_CR + 1;          // 4/5 -> 1
    const float tSym = (float)(1 << sf) / (float)bwKHz;            // ms
    const int num = 8 * (int)payloadLen - 4 * sf + 28 + 16;        // CRC, en-tête explicite
    const int den = 4 * sf;                                          // pas de DE en SF7
    int nPayload = (int)ceilf((float)num / (float)den) * (cr + 4);
    if (nPayload < 0) nPayload = 0;
    const float symbols = (RAK_P2P_PREAMBLE + 4.25f) + 8 + nPayload;
    return symbols * tSym;
}

void Rak3172Radio::noteAirtime(float ms) {
    const uint32_t minute = millis() / 60000UL;
    const uint8_t i = minute % DUTY_BUCKETS;
    if (dutyBucketMinute[i] != minute) {
        dutyBucketMinute[i] = minute;
        dutyMs[i] = 0;
    }
    dutyMs[i] += (uint32_t)lroundf(ms);
}

float Rak3172Radio::dutyCyclePercent() const {
    const uint32_t minute = millis() / 60000UL;
    uint32_t total = 0;
    for (uint8_t i = 0; i < DUTY_BUCKETS; i++) {
        if (minute - dutyBucketMinute[i] < DUTY_BUCKETS) total += dutyMs[i];
    }
    return 100.0f * (float)total / (float)RAK_DUTY_WINDOW_MS;
}
