/**
 * @file LoRaBandProfiles.h
 * @brief Profils des bandes LoRa : module, fréquence, canaux proposés, puissances
 * @author Philippe Hubert
 * @date 2026
 *
 * Tout ce qui dépend du module branché (E220 ou RAK3172), rassemblé en une table. En-tête
 * pur, sans type du dépôt : il se recopie tel quel dans la bouée et la
 * passerelle (même principe que LoRaProtocol.h). Voir
 * docs/CONFIGURATION_MENU_DESIGN.md §8.2.
 *
 * Codes de bande : même ordre que LoRaBand (joystick) et tLoRaBand (bouée).
 *
 * Puissance : le registre REG1 n'a que 2 bits et sa table dépend du module
 * (l'énumération TX_POWER_* de la bibliothèque M5 n'est juste que pour le JP).
 * La puissance est donc manipulée et stockée en dBm, et le registre n'est
 * déduit qu'au moment d'écrire la configuration.
 *
 * Réglementation : la liste des canaux et des puissances proposées ne garantit
 * pas la conformité. En Europe, la bande 433 est limitée à 10 mW (10 dBm), et
 * seuls les canaux 23 et 24 tombent dans 433,05-434,79 MHz.
 *
 * 868 MHz (Unit M5 LoRaWAN-EU868, RAK3172 en P2P) : voir
 * docs/LORA_868_RAK3172_DESIGN.md. Sous-bandes ETSI EN 300 220 :
 *   g1 868,0-868,6 MHz : 1 % de temps d'émission, 14 dBm (25 mW) ERP
 *   g3 869,4-869,65 MHz : 10 % de temps d'émission, 27 dBm (500 mW) ERP
 * Le polling à 1 s tient dans les 10 % de g3, pas dans le 1 % de g1.
 *
 * 915 et 923 MHz (Units M5 LoRaWAN US915 / AS923, même RAK3172 = STM32WLE5,
 * même pilote en P2P ; seule l'antenne est accordée sur la bande) :
 *   915 (FCC 15.247) : un canal fixe, sans saut de fréquence, n'est admis à
 *       forte puissance qu'en modulation large (>= 500 kHz) : d'où BW500.
 *       Canaux 903,0 + 1,6 x n (canaux 500 kHz montants LoRaWAN 64-71).
 *       Pas de limite de temps d'émission.
 *   923 (AS923-1, Asie du Sud-Est, Australie...) : règles propres à chaque
 *       pays, souvent 16 dBm PIRE ; BW125 pour tenir dans les canaux de
 *       200 kHz. Au Japon (ARIB STD-T108 : écoute avant émission, trames de
 *       400 ms au plus), préférer la bande 920 des E220.
 *   Toutes les bouées, le joystick et la passerelle d'une liaison doivent être
 *   sur la même bande, avec le même canal : la largeur de bande suit la bande.
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC project and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#ifndef LORA_BAND_PROFILES_H
#define LORA_BAND_PROFILES_H

#include <stdint.h>
#include <stdlib.h>

/// Codes de bande (ordre de LoRaBand / tLoRaBand : ne pas réordonner)
static const uint8_t LORA_BAND_CODE_920 = 0;   ///< E220-900T22S(JP)
static const uint8_t LORA_BAND_CODE_433 = 1;   ///< E220-400T22S
static const uint8_t LORA_BAND_CODE_868 = 2;   ///< RAK3172 (Unit M5 LoRaWAN-EU868), en P2P
static const uint8_t LORA_BAND_CODE_915 = 3;   ///< RAK3172 (Unit M5 LoRaWAN-US915), en P2P
static const uint8_t LORA_BAND_CODE_923 = 4;   ///< RAK3172 (Unit M5 LoRaWAN-AS923), en P2P
static const uint8_t LORA_BAND_COUNT    = 5;

/// Type de module : détermine le pilote (E220Radio / Rak3172Radio)
static const uint8_t LORA_MODULE_E220    = 0;
static const uint8_t LORA_MODULE_RAK3172 = 1;

/// 868 : canaux 0-2 en sous-bande g1 (1 %, 14 dBm), canal 3 en g3 (10 %, 27 dBm)
static const uint8_t LORA_868_CHANNEL_G3  = 3;
static const int8_t  LORA_868_G1_MAX_DBM  = 14;

/// Un cran de puissance : valeur en dBm et bits du registre REG1 correspondants
struct LoRaPowerStep {
    int8_t  dBm;
    uint8_t reg;
};

/// Profil d'une bande
struct LoRaBandProfile {
    const char* name;            ///< libellé court ("433 MHz")
    float       baseMHz;         ///< F = baseMHz + canal * stepMHz
    float       stepMHz;
    uint8_t     channelMin;      ///< canaux proposés : channelMin..channelMax
    uint8_t     channelMax;
    uint8_t     defaultChannel;
    const LoRaPowerStep* powers; ///< du plus fort au plus faible
    uint8_t     powerCount;
    int8_t      defaultPowerDbm;
    uint8_t     module;          ///< LORA_MODULE_*
    const float* channelsMHz;    ///< fréquence de chaque canal channelMin..channelMax, ou nullptr = baseMHz + canal * stepMHz
    uint16_t    bwKHz;           ///< largeur de bande LoRa du RAK3172 (125/250/500) ; 0 pour un E220 (débit LORA_AIR_RATE)
    const char* label;           ///< libellé très court ("868") pour les résumés et les petits écrans
    const char* region;          ///< zone d'usage ("EU") affichée dans les menus : « 868 MHz - EU »
};

static const LoRaPowerStep LORA_POWERS_920[] = { {13, 0b00}, {12, 0b01}, {7, 0b10}, {0, 0b11} };
static const LoRaPowerStep LORA_POWERS_433[] = { {22, 0b00}, {17, 0b01}, {13, 0b10}, {10, 0b11} };
/// RAK3172 : puissance réglée en dBm (AT+P2P, 5 à 22), pas de registre
static const LoRaPowerStep LORA_POWERS_868[] = { {22, 0}, {14, 0}, {10, 0}, {5, 0} };
static const LoRaPowerStep LORA_POWERS_915[] = { {22, 0}, {20, 0}, {14, 0}, {10, 0} };
/// AS923 : 16 dBm PIRE dans la plupart des pays
static const LoRaPowerStep LORA_POWERS_923[] = { {16, 0}, {14, 0}, {10, 0}, {5, 0} };

/// 868 : g1 868,1 / 868,3 / 868,5 MHz, g3 869,525 MHz (canal par défaut)
static const float LORA_CHANNELS_868[] = { 868.1f, 868.3f, 868.5f, 869.525f };

/// Table indexée par code de bande
static const LoRaBandProfile LORA_BAND_PROFILES[LORA_BAND_COUNT] = {
    // 920 MHz JP : 920,6 + 0,2 x canal ; canal 0 en service
    { "920 MHz", 920.6f,   0.2f, 0, 37,  0, LORA_POWERS_920, 4, 13, LORA_MODULE_E220, nullptr, 0, "920", "JP" },
    // 433 MHz : 410,125 + 1 x canal ; ISM europeenne = canaux 23 et 24
    { "433 MHz", 410.125f, 1.0f, 23, 24, 24, LORA_POWERS_433, 4, 22, LORA_MODULE_E220, nullptr, 0, "433", "EU" },
    // 868 MHz EU : table de canaux, canal 3 = 869,525 MHz (g3, 10 %), 22 dBm, BW250
    { "868 MHz", 0.0f,     0.0f, 0, 3,   3, LORA_POWERS_868, 4, 22, LORA_MODULE_RAK3172, LORA_CHANNELS_868, 250, "868", "EU" },
    // 915 MHz US : 903,0 + 1,6 x canal (903,0 a 914,2 MHz), 22 dBm, BW500
    { "915 MHz", 903.0f,   1.6f, 0, 7,   0, LORA_POWERS_915, 4, 22, LORA_MODULE_RAK3172, nullptr, 500, "915", "US" },
    // 923 MHz AS923-1 : 923,2 + 0,2 x canal (923,2 a 924,6 MHz), 14 dBm, BW125
    { "923 MHz", 923.2f,   0.2f, 0, 7,   0, LORA_POWERS_923, 4, 14, LORA_MODULE_RAK3172, nullptr, 125, "923", "AS" },
};

/// Profil d'une bande, ou nullptr si le code est inconnu
inline const LoRaBandProfile* loRaBandProfile(uint8_t bandCode) {
    return (bandCode < LORA_BAND_COUNT) ? &LORA_BAND_PROFILES[bandCode] : nullptr;
}

/// Fréquence centrale d'un canal, en MHz
inline float loRaChannelFrequencyMHz(uint8_t bandCode, uint8_t channel) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    if (!p) return 0.0f;
    if (p->channelsMHz) {
        return (channel >= p->channelMin && channel <= p->channelMax)
                   ? p->channelsMHz[channel - p->channelMin] : 0.0f;
    }
    return p->baseMHz + channel * p->stepMHz;
}

/// Type de module d'une bande (LORA_MODULE_*), E220 si le code est inconnu
inline uint8_t loRaBandModule(uint8_t bandCode) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    return p ? p->module : LORA_MODULE_E220;
}

/// Libellé très court d'une bande ("868"), "?" si le code est inconnu
inline const char* loRaBandLabel(uint8_t bandCode) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    return p ? p->label : "?";
}

/// Libellé de menu d'une bande avec sa zone d'usage ("868 MHz - EU") ; "?" si le code est inconnu
/// Zones : JP Japon (E220 JP), EU Europe, US Amériques (FCC), AS Asie / Océanie (AS923)
inline void loRaBandMenuName(uint8_t bandCode, char* buf, size_t size) {
    if (!buf || size == 0) return;
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    const char* parts[3] = { p ? p->name : "?", p ? " - " : "", p ? p->region : "" };
    // Concaténation sans snprintf : en-tête pur, sans <stdio.h>
    size_t n = 0;
    for (const char* part : parts)
        for (const char* c = part; *c && n + 1 < size; c++) buf[n++] = *c;
    buf[n] = '\0';
}

/// Largeur de bande LoRa (kHz) d'une bande RAK3172 ; 250 par défaut
inline uint16_t loRaBandwidthKHz(uint8_t bandCode) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    return (p && p->bwKHz) ? p->bwKHz : 250;
}

/// Limite indicative de temps d'émission (%), 0 = pas de limite
/// (868 g1 : 1 %, 915 : aucune, autres : 10 %)
inline float loRaDutyLimitPercent(uint8_t bandCode, uint8_t channel) {
    if (bandCode == LORA_BAND_CODE_868) return (channel < LORA_868_CHANNEL_G3) ? 1.0f : 10.0f;
    if (bandCode == LORA_BAND_CODE_915) return 0.0f;
    return 10.0f;
}

/// Canal ramené dans la plage proposée par la bande (défaut de la bande si hors plage)
inline uint8_t loRaSanitizeChannel(uint8_t bandCode, int channel) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    if (!p) return 0;
    if (channel < p->channelMin || channel > p->channelMax) return p->defaultChannel;
    return (uint8_t)channel;
}

/// Indice du cran de puissance le plus proche d'une valeur en dBm
inline uint8_t loRaNearestPowerIndex(uint8_t bandCode, int dBm) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    if (!p) return 0;
    uint8_t best = 0;
    int bestGap = 1000;
    for (uint8_t i = 0; i < p->powerCount; i++) {
        int gap = abs(p->powers[i].dBm - dBm);
        // A ecart egal, on garde le cran le plus FAIBLE (prudence reglementaire)
        if (gap < bestGap || (gap == bestGap && p->powers[i].dBm < p->powers[best].dBm)) {
            best = i;
            bestGap = gap;
        }
    }
    return best;
}

/// Puissance ramenée au cran autorisé le plus proche, en dBm
inline int8_t loRaSanitizePowerDbm(uint8_t bandCode, int dBm) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    return p ? p->powers[loRaNearestPowerIndex(bandCode, dBm)].dBm : 0;
}

/// Bits du registre REG1 pour une puissance en dBm (cran le plus proche)
inline uint8_t loRaPowerRegister(uint8_t bandCode, int dBm) {
    const LoRaBandProfile* p = loRaBandProfile(bandCode);
    return p ? p->powers[loRaNearestPowerIndex(bandCode, dBm)].reg : 0b11;
}

#endif // LORA_BAND_PROFILES_H
