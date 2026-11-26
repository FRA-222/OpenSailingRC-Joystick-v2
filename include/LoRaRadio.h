/**
 * @file LoRaRadio.h
 * @brief Interface pilote radio LoRa : sépare le module (E220, RAK3172) du protocole
 * @author Philippe Hubert
 * @date 2026
 *
 * Le protocole (LoRaProtocol.h : trames, ACK, polling) ne dépend pas du module
 * branché. Tout ce qui en dépend — configuration, émission, réception, mesures
 * propres au module — passe par cette interface. Voir
 * docs/LORA_868_RAK3172_DESIGN.md.
 *
 * Les pilotes ne sont pas protégés contre les accès concurrents : l'appelant
 * sérialise ses appels (mutex de LoRaCommunication).
 */

/*
 * Open Source License Notice
 * SPDX-License-Identifier: GPL-3.0-only
 * This file is part of the OpenSailingRC ecosystem and is distributed
 * under the GNU General Public License v3.0.
 * See https://www.gnu.org/licenses/gpl-3.0.html for full license text.
 */

#ifndef LORA_RADIO_H
#define LORA_RADIO_H

#include <Arduino.h>

/// Taille du tampon de réception : couvre le tampon E220 (201 o) et la charge
/// maximale d'un RAK3172 en P2P (255 o). Les trames du protocole font 58 o au plus.
#define LORA_RADIO_MAX_FRAME 256

/// Valeur sentinelle : bruit ambiant non mesuré / non mesurable
#define LORA_NOISE_UNKNOWN (-32768)

/**
 * @brief Débit air du lien LoRa, indépendant de la bande
 *
 * Niveaux ordonnés du plus lent (portée maxi) au plus rapide (portée mini).
 * Chaque cran divise environ par deux le temps d'antenne et coûte environ 3 dB
 * de sensibilité.
 *
 * IMPORTANT : doit être IDENTIQUE côté bouée (constante LORA_AIR_RATE de
 * BuoyConfiguration.cpp). Un désaccord ne produit aucune erreur, seulement un
 * silence total.
 *
 * Correspondance approximative (BW125 sauf mention) :
 *   AIR_2400   SF9    ~1.8 kbps   sensibilité ~ -129 dBm
 *   AIR_4800   SF8    ~3.1 kbps               ~ -126 dBm
 *   AIR_9600   SF7    ~5.5 kbps               ~ -124 dBm
 *   AIR_19200  SF6    ~9.4 kbps               ~ -121 dBm
 *   AIR_38400  SF5   ~15.6 kbps               ~ -118 dBm
 *   AIR_62500  SF5/BW500 ~62.5 kbps           ~ -112 dBm
 *
 * SF5 est le plancher de la famille LoRa : il n'existe ni SF4 ni SF3.
 */
enum class LoRaAirRate {
    AIR_2400,   ///< Le plus lent, portée maximale (réglage historique)
    AIR_4800,
    AIR_9600,   ///< Visé par le protocole passerelle (GATEWAY_DESIGN.md)
    AIR_19200,
    AIR_38400,
    AIR_62500   ///< Le plus rapide, portée minimale
};

/// Réglages radio demandés au pilote (déjà validés par le profil de bande)
struct LoRaRadioConfig {
    uint8_t     bandCode;   ///< LORA_BAND_CODE_* (LoRaBandProfiles.h)
    uint8_t     channel;    ///< canal du profil de bande
    int8_t      powerDbm;   ///< puissance d'émission, dBm
    LoRaAirRate airRate;    ///< débit air (ignoré par un pilote à débit fixe)
};

/// Trame reçue
struct LoRaRxFrame {
    uint8_t data[LORA_RADIO_MAX_FRAME];
    size_t  len;            ///< octets utiles (une lecture E220 peut concaténer plusieurs trames)
    int16_t rssi;           ///< dBm
    float   snr;            ///< dB, NAN si le module ne le fournit pas
};

/**
 * @class LoRaRadio
 * @brief Pilote d'un module LoRa : configuration, émission, réception
 */
class LoRaRadio {
public:
    virtual ~LoRaRadio() = default;

    /** @brief Initialise le module avec les réglages donnés @return true si utilisable */
    virtual bool begin(const LoRaRadioConfig& config) = 0;

    /** @brief Émet une trame @return true si le module l'a acceptée */
    virtual bool send(const uint8_t* data, size_t len) = 0;

    /** @brief Des octets attendent-ils d'être lus ? (test rapide, non bloquant) */
    virtual bool available() = 0;

    /** @brief Lit une trame si disponible (non bloquant) @return true si frame est rempli */
    virtual bool receive(LoRaRxFrame& frame) = 0;

    /** @brief Le module fournit-il un SNR par trame ? */
    virtual bool hasSnr() const { return false; }

    /**
     * @brief Bruit ambiant mesuré au démarrage, dBm (LORA_NOISE_UNKNOWN sinon)
     *
     * Sert au rapport signal/bruit approché quand le module n'a pas de SNR.
     */
    virtual int16_t noiseFloorDbm() const { return LORA_NOISE_UNKNOWN; }

    /**
     * @brief Relit le bruit ambiant maintenant (LORA_NOISE_UNKNOWN si impossible)
     *
     * ⚠️ Sur un E220 la lecture partage l'UART des trames : une trame peut être
     * perdue. Voir LINK_POLL_NOISE dans LoRaCommunication.h.
     */
    virtual int16_t readAmbientNoise() { return LORA_NOISE_UNKNOWN; }

    /**
     * @brief Temps d'émission sur la dernière heure glissante, en % (-1 si non suivi)
     *
     * Suivi en 868 MHz, où la réglementation limite le temps d'émission
     * (1 % en g1, 10 % en g3). Instrument seulement : rien n'est bloqué.
     */
    virtual float dutyCyclePercent() const { return -1.0f; }

    /** @brief Nom du module pour les traces ("E220 433 MHz", "RAK3172 868 MHz") */
    virtual const char* moduleName() const = 0;

    /** @brief Libellé de la modulation réellement utilisée ("9.6 kbps (SF7/BW125)") */
    virtual const char* airRateName() const = 0;
};

#endif // LORA_RADIO_H
