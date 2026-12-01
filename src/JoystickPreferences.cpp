/**
 * @file JoystickPreferences.cpp
 * @brief Préférences du joystick conservées en NVS
 * @author Philippe Hubert
 * @date 2026
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC-Joystick-v2 project and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#include "JoystickPreferences.h"
#include "JoystickConfiguration.h"
#include "LoRaBandProfiles.h"
#include "Logger.h"
#include <Preferences.h>
#include <stdio.h>

#if JOYSTICK_HW == 2
// Core2 : sauvegarde des préférences sur la carte SD, pour les retrouver après
// un flash M5Burner (qui écrit à 0x0 et efface la NVS). L'AtomS3 n'a pas de SD.
#include <SPI.h>
#include <SD.h>
#include <ArduinoJson.h>
#define JOYSTICK_PREFS_SD_BACKUP 1
#else
#define JOYSTICK_PREFS_SD_BACKUP 0
#endif

namespace {

const char* NVS_NAMESPACE = "joy_cfg";
const char* KEY_VERSION   = "prefsVer";
const int32_t PREFS_VERSION = 1;

/**
 * @brief Descripteur d'une préférence : clé NVS, défaut, accès au champ
 *
 * Les valeurs transitent en int32_t, ce qui couvre tous les champs actuels.
 */
struct PrefDescriptor {
    const char* key;                                   ///< clé NVS (15 caractères maxi)
    int32_t (*get)(const JoystickSettings&);
    void    (*set)(JoystickSettings&, int32_t);
};

const PrefDescriptor PREFS[] = {
    { "commMode", [](const JoystickSettings& s) -> int32_t { return s.link; },
                  [](JoystickSettings& s, int32_t v) { s.link = (uint8_t)v; } },
    { "loraBand", [](const JoystickSettings& s) -> int32_t { return s.loraBand; },
                  [](JoystickSettings& s, int32_t v) { s.loraBand = (uint8_t)v; } },
    { "loraPwr",  [](const JoystickSettings& s) -> int32_t { return s.loraPowerDbm; },
                  [](JoystickSettings& s, int32_t v) { s.loraPowerDbm = (int8_t)v; } },
    { "loraChan", [](const JoystickSettings& s) -> int32_t { return s.loraChannel; },
                  [](JoystickSettings& s, int32_t v) { s.loraChannel = (uint8_t)v; } },
    { "espnPass", [](const JoystickSettings& s) -> int32_t { return s.espnowPassive ? 1 : 0; },
                  [](JoystickSettings& s, int32_t v) { s.espnowPassive = (v != 0); } },
};

#if JOYSTICK_PREFS_SD_BACKUP

const char*    PREFS_BACKUP_FILE = "/joystick_prefs.json";
const int      SD_CS_PIN   = 4;          ///< Core2 : CS de la carte SD (même brochage que la bouée)
const uint32_t SD_SPI_FREQ = 25000000;

/**
 * @brief Monte la carte SD
 *
 * Le Logger du joystick n'utilise pas la SD : la carte est montée le temps de
 * l'accès puis démontée. SPI.begin avec les broches du Core2 d'abord : sans lui,
 * SD.begin démarre le bus sur les broches par défaut de l'ESP32 (MISO=19 au
 * lieu de 38) et la carte reste muette. Écran et SD partagent ce bus : n'appeler
 * que depuis setup(), avant le lancement des tâches.
 */
bool mountSd() {
    SPI.begin(18, 38, 23, -1);   // SCK, MISO, MOSI, SS
    return SD.begin(SD_CS_PIN, SPI, SD_SPI_FREQ);
}

/** @brief Écrit les préférences dans /joystick_prefs.json (mêmes clés que la NVS) */
bool backupToSd(const JoystickSettings& s, bool onlyIfMissing) {
    if (!mountSd()) {
        if (!onlyIfMissing) Logger::log("⚠️  Preferences: carte SD absente, pas de sauvegarde SD");
        return false;
    }
    if (onlyIfMissing && SD.exists(PREFS_BACKUP_FILE)) {
        SD.end();
        return true;
    }
    JsonDocument doc;
    for (const PrefDescriptor& d : PREFS) {
        doc[d.key] = d.get(s);
    }
    doc[KEY_VERSION] = PREFS_VERSION;
    File f = SD.open(PREFS_BACKUP_FILE, FILE_WRITE);
    if (!f) {
        Logger::log("⚠️  Preferences: ecriture SD impossible");
        SD.end();
        return false;
    }
    serializeJson(doc, f);
    f.close();
    SD.end();
    Logger::logf("✓ Preferences sauvegardees sur carte SD (%s)", PREFS_BACKUP_FILE);
    return true;
}

/**
 * @brief Relit /joystick_prefs.json et le recopie en NVS
 * @return true si une sauvegarde a été trouvée et recopiée
 */
bool restoreFromSd() {
    if (!mountSd()) {
        Logger::log("   Restauration des preferences : carte SD absente");
        return false;
    }
    // SD.exists() d'abord : SD.open() en lecture d'un fichier absent trace une
    // erreur, alors que c'est le cas normal d'une carte jamais utilisée.
    File f;
    if (SD.exists(PREFS_BACKUP_FILE)) f = SD.open(PREFS_BACKUP_FILE, FILE_READ);
    if (!f) {
        Logger::log("   Restauration des preferences : pas de sauvegarde sur la carte SD");
        SD.end();
        return false;
    }
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, f);
    f.close();
    SD.end();
    if (error) {
        Logger::logf("⚠️  Restauration des preferences : sauvegarde SD illisible (%s)", error.c_str());
        return false;
    }

    // Recopie en NVS des clés présentes ; une clé absente du fichier garde sa
    // valeur par défaut. La validation se fait à la relecture (sanitize()).
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) {
        Logger::log("⚠️  Restauration des preferences : ecriture NVS impossible");
        return false;
    }
    for (const PrefDescriptor& d : PREFS) {
        JsonVariantConst v = doc[d.key];
        if (!v.isNull()) prefs.putInt(d.key, v.as<int32_t>());
    }
    prefs.putInt(KEY_VERSION, PREFS_VERSION);
    prefs.end();
    Logger::logf("✓ Preferences restaurees depuis la carte SD (%s)", PREFS_BACKUP_FILE);
    return true;
}

#endif // JOYSTICK_PREFS_SD_BACKUP

/** @brief Lit l'espace NVS ; rend false s'il ne contient aucune préférence */
bool readNvs(JoystickSettings& s) {
    Preferences prefs;
    // Lecture seule : begin() échoue si l'espace n'a jamais été créé, ce qui est
    // le cas normal d'un joystick neuf ou fraîchement flashé par M5Burner.
    bool opened = prefs.begin(NVS_NAMESPACE, true);
    bool stored = opened && prefs.isKey(KEY_VERSION);
    if (stored) {
        for (const PrefDescriptor& d : PREFS) {
            if (prefs.isKey(d.key)) {
                d.set(s, prefs.getInt(d.key, d.get(s)));
            }
        }
    }
    if (opened) prefs.end();
    return stored;
}

} // namespace

JoystickSettings JoystickPreferences::defaults() {
    JoystickSettings s;
    s.link = CommunicationConfig::isLoRa(DEFAULT_COMM_MODE) ? JOYSTICK_LINK_LORA : JOYSTICK_LINK_ESPNOW;
    switch (DEFAULT_COMM_MODE) {
        case CommMode::LORA_920: s.loraBand = LORA_BAND_CODE_920; break;
        case CommMode::LORA_868: s.loraBand = LORA_BAND_CODE_868; break;
        case CommMode::LORA_915: s.loraBand = LORA_BAND_CODE_915; break;
        case CommMode::LORA_923: s.loraBand = LORA_BAND_CODE_923; break;
        default:                 s.loraBand = LORA_BAND_CODE_433; break;
    }
    const LoRaBandProfile* p = loRaBandProfile(s.loraBand);
    s.loraChannel = p->defaultChannel;
    s.loraPowerDbm = p->defaultPowerDbm;
    s.espnowPassive = DEFAULT_ESPNOW_PASSIVE;
    return s;
}

void JoystickPreferences::sanitize(JoystickSettings& s) {
    const JoystickSettings d = defaults();
    if (s.link >= JOYSTICK_LINK_COUNT) s.link = d.link;
    if (loRaBandProfile(s.loraBand) == nullptr) s.loraBand = d.loraBand;
    s.loraChannel = loRaSanitizeChannel(s.loraBand, s.loraChannel);
    s.loraPowerDbm = loRaSanitizePowerDbm(s.loraBand, s.loraPowerDbm);
}

JoystickSettings JoystickPreferences::load(bool* fromNvs) {
    JoystickSettings s = defaults();
    bool stored = readNvs(s);
#if JOYSTICK_PREFS_SD_BACKUP
    if (!stored) {
        // NVS vierge (joystick neuf ou flashé par M5Burner) : sauvegarde SD
        if (restoreFromSd()) {
            s = defaults();
            stored = readNvs(s);
        }
    } else {
        // Préférences enregistrées avant l'arrivée de la sauvegarde SD : on crée
        // le fichier s'il manque, sans attendre le prochain passage par le menu.
        backupToSd(s, true);
    }
#endif

    JoystickSettings raw = s;
    sanitize(s);
    if (stored && s != raw) {
        Logger::log("⚠️  Preferences: valeur(s) hors domaine corrigee(s)");
    }
    if (fromNvs) *fromNvs = stored;
    return s;
}

bool JoystickPreferences::save(const JoystickSettings& settings) {
    JoystickSettings s = settings;
    sanitize(s);
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) {
        Logger::log("❌ Preferences: ouverture NVS impossible, rien n'est enregistre");
        return false;
    }
    bool ok = true;
    for (const PrefDescriptor& d : PREFS) {
        ok &= (prefs.putInt(d.key, d.get(s)) > 0);
    }
    ok &= (prefs.putInt(KEY_VERSION, PREFS_VERSION) > 0);
    prefs.end();
    Logger::log(ok ? "✓ Preferences enregistrees en NVS" : "❌ Preferences: ecriture NVS incomplete");
#if JOYSTICK_PREFS_SD_BACKUP
    // Copie de secours, pour retrouver la configuration après un flash M5Burner
    if (ok) backupToSd(s, false);
#endif
    return ok;
}

CommMode JoystickPreferences::toCommMode(const JoystickSettings& s) {
    if (!s.isLoRa()) return CommMode::ESP_NOW;
    switch (s.loraBand) {
        case LORA_BAND_CODE_920: return CommMode::LORA_920;
        case LORA_BAND_CODE_868: return CommMode::LORA_868;
        case LORA_BAND_CODE_915: return CommMode::LORA_915;
        case LORA_BAND_CODE_923: return CommMode::LORA_923;
        default:                 return CommMode::LORA_433;
    }
}

void JoystickPreferences::describe(const JoystickSettings& s, char* buf, size_t size) {
    if (!s.isLoRa()) {
        snprintf(buf, size, "ESP-NOW");
        return;
    }
    snprintf(buf, size, "LoRa %s ch%u %ddBm", loRaBandLabel(s.loraBand),
             (unsigned)s.loraChannel, (int)s.loraPowerDbm);
}

void JoystickPreferences::log(const JoystickSettings& s, const char* title) {
    Logger::logf("--- %s ---", title);
    Logger::logf("  Liaison       : %s", s.isLoRa() ? "LoRa" : "ESP-NOW");
    if (s.isLoRa()) {
        const LoRaBandProfile* p = loRaBandProfile(s.loraBand);
        Logger::logf("  Bande         : %s", p ? p->name : "?");
        Logger::logf("  Canal         : %u (%.3f MHz)", (unsigned)s.loraChannel,
                     loRaChannelFrequencyMHz(s.loraBand, s.loraChannel));
        if (loRaBandModule(s.loraBand) == LORA_MODULE_E220) {
            Logger::logf("  Puissance     : %d dBm (registre 0b%u%u)", (int)s.loraPowerDbm,
                         (unsigned)((loRaPowerRegister(s.loraBand, s.loraPowerDbm) >> 1) & 1),
                         (unsigned)(loRaPowerRegister(s.loraBand, s.loraPowerDbm) & 1));
        } else {
            Logger::logf("  Puissance     : %d dBm (module RAK3172)", (int)s.loraPowerDbm);
        }
        Logger::logf("  ESP-NOW passif: %s", s.espnowPassive ? "actif" : "coupe");
    }
}
