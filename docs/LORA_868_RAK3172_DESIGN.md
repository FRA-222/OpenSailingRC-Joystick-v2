# Option LoRa 868 MHz (M5 Unit LoRaWAN-EU868, RAK3172) en point à point

## Contexte

Aujourd'hui, le LoRa de l'écosystème repose uniquement sur les modules EBYTE E220 (920 MHz JP et 433 MHz). On ajoute une troisième option : l'Unit M5 LoRaWAN-EU868 (RAK3172, firmware RUI3, piloté en AT sur UART). Elle sera utilisée en **P2P**, pas en LoRaWAN, et transportera **exactement le protocole unifié actuel** (`LoRaProtocol.h` : trames, ACK, polling). Les options E220 433/920 restent fonctionnelles. Le choix se fait dans le menu de configuration.

Ordre : **joystick v2** d'abord (Core2 et AtomS3), puis la bouée, puis la Ground Station.
Câblage : l'Unit 868 se branche **à la place** de l'E220, sur le même port Grove UART (Core2 Port B G36/G26, AtomS3 G1/G2). Un seul module LoRa est branché à la fois.

Ce qui a été constaté :
- `LoRaCommunication` (joystick), `LoRaDataLinkManagement` (bouée) et `LoRaManager` (passerelle) appellent directement la bibliothèque `M5_LoRa_E220_JP` : `RecvFrame_t`, `SendFrame`, le switch M0/M1, la lecture du bruit `C0 C1 C2 C3`, le REG0.
- La logique protocolaire, elle, ne dépend pas du module.
- Un E220 et un RAK3172 **ne s'entendent pas**, même à fréquence égale, car l'E220 ajoute son propre en-tête. Les trois nœuds doivent donc avoir le même type de module.

## Principe : séparer le transport radio du protocole

Nouvelle interface pilote, sans type propre à un dépôt, **copiée à l'identique dans les 3 dépôts** comme `LoRaProtocol.h`. Elle ne dépend que d'Arduino et de `Logger::log(String)`, commun aux trois.

```cpp
// LoRaRadio.h
struct LoRaRxFrame { uint8_t data[LORA_MAX_FRAME]; size_t len; int16_t rssi; float snr; }; // snr = NAN si inconnu
class LoRaRadio {
  virtual bool begin(uint8_t bandCode, uint8_t channel, int8_t powerDbm) = 0;
  virtual bool send(const uint8_t* data, size_t len) = 0;
  virtual bool receive(LoRaRxFrame& f) = 0;          // non bloquant
  virtual bool readAmbientNoise(int16_t& dBm) { return false; }  // E220 seulement
  virtual bool hasSnr() const = 0;
  virtual const char* moduleName() const = 0;
};
```

- **`E220Radio`** (.h/.cpp) : on y **déplace** le code E220 actuel (init, config, M0/M1, RSSI/bruit, scan de canaux, `SendFrame` / `RecieveFrame`), sans changer son comportement.
- **`Rak3172Radio`** (.h/.cpp) : nouveau pilote AT RUI3, sans bibliothèque externe. **Configuration dynamique** : pas de switch M0/M1 ni de démarrage en mode configuration. Seul le passage LoRaWAN → P2P (`AT+NWM=0`) fait redémarrer le module, une seule fois, et le mode est ensuite gardé en mémoire. Fréquence, SF/BW et puissance sont renvoyées à chaque `begin()`, donc le module suit toujours les préférences du menu. Les traces et consignes liées au switch M0/M1 ne s'affichent qu'en E220.
  - `begin` : `AT` → `AT+NWM=0` si le module n'est pas déjà en P2P (le module redémarre, attendre) → `AT+P2P=<Hz>:<SF>:<BW>:<CR>:<préambule>:<dBm>` → `AT+PRECV=<continu>`.
  - `send` : arrêt RX → `AT+PSEND=<hex>` → attente de `+EVT:TXP2P DONE` → réarmement RX.
  - `receive` : analyse de lignes non bloquante de `+EVT:RXP2P:<rssi>:<snr>:<hex>`. Tampon d'au moins 2 × 200 + 32 octets. Le RAK donne les limites de trame et le **vrai SNR**.
  - Compteur de temps d'antenne (calcul ToA LoRa) sur une heure glissante, tracé dans `logLinkSummary`, avec un avertissement au-delà du budget.
  - Points à **vérifier sur la doc RUI3 au moment du codage** : valeur exacte de `PRECV` en continu (65533/65534/65535), format du BW (kHz ou indice), et s'il faut réarmer après `PSEND`.

## Profil radio 868 (`LoRaBandProfiles.h`, copie littérale)

- `LORA_BAND_CODE_868 = 2`, `LORA_BAND_COUNT = 3`. La clé NVS `loraBand` est réutilisée : **aucune nouvelle préférence**.
- Ajout au profil d'un champ `module` (`LORA_MODULE_E220` / `LORA_MODULE_RAK3172`) et d'une table de canaux facultative `channelsMHz` (`nullptr` = formule base + pas, comme aujourd'hui). `loRaChannelFrequencyMHz()` utilise la table quand elle existe.
- Canaux 868 proposés : 0 = 868,1 · 1 = 868,3 · 2 = 868,5 (sous-bande g1 : 1 %, 14 dBm) · **3 = 869,525 (g3 : 10 %, 27 dBm), par défaut**.
- Puissances : {22, 14, 10, 5} dBm (registre inutilisé). Défaut : **22 dBm** (maximum du RAK3172, autorisé en g3 jusqu'à 27 dBm). Si l'on choisit un canal g1 en gardant 22 dBm, le menu affiche l'avertissement « Over EU 14 dBm limit ».
- Paramètres P2P fixés à la compilation, identiques partout : **SF7 / BW250 / CR4/5 / préambule 8**.
  - Justification (cycle d'utilisation) : avec un polling à 1 s, un `BUOY_STATUS` de 58 o prend environ 113 ms en BW125 (≈ 12 % côté bouée, au-dessus des 10 % de g3) et environ 56 ms en BW250 (≈ 6 %). La commande de 15 o prend environ 23 ms (≈ 2,3 % côté joystick).
  - BW250 tient exactement dans g3 (869,4–869,65 MHz). En g1 (1 %), le polling à 1 s **dépasse** la limite : le menu l'affiche en avertissement.

## Étape A — Joystick v2 (Core2 + AtomS3)

1. **Refactor sans changement de comportement** : `include/LoRaRadio.h`, `E220Radio`. `LoRaCommunication` détient un `LoRaRadio*` choisi par `profile->module`, et toutes ses utilisations de `lora.` / `Serial2` passent par l'interface. Bruit ambiant, scan de canaux et SNR estimé ne sont actifs que si le pilote les fournit (`lastSnr` = SNR du module si `hasSnr()`). `LoRaBand` est remplacé par le code de bande. → **Commit séparé, à revalider sur matériel en 433 et 920 avec la bouée actuelle.**
2. `Rak3172Radio` + profil 868 dans `LoRaBandProfiles.h`.
3. `CommunicationConfig` : `CommMode::LORA_868`, `isLoRa()`, « LoRa 868 MHz ». `JoystickPreferences::toCommMode()` / `defaults()` / `describe()`, et `main.cpp` (`setBand` à partir du code de bande).
4. `SetupMenu.cpp` :
   - L'entrée *LoRa band* fait le tour des 3 valeurs, avec le détail « E220 module » ou « RAK3172 module ».
   - *LoRa channel* affiche la fréquence et « 10 % duty » ou « 1 % duty » (avertissement).
   - *LoRa power* affiche un avertissement au-delà de 14 dBm sur g1 (même mécanisme que `EU_433_LIMIT_DBM`).
   - Textes à l'écran en anglais.
5. Outil de banc : environnement `rak-p2p-sniffer` (dans `src/tools/`, comme `LanProbe` de la passerelle). Un second Core2/AtomS3 avec une Unit 868 affiche les trames reçues (hex, RSSI, SNR, type `LoRaMessageType`). Il permet de valider l'émission du joystick avant que la bouée soit prête.
6. Docs `CONFIGURATION_MENU_DESIGN.md` §8.2 et `NOTICE_UTILISATEUR.md`, puis version 1.4.0.

## Étape B — Bouée, puis Étape C — Ground Station

Même schéma, en recopiant tels quels `LoRaRadio.h`, `Rak3172Radio.*` et `LoRaBandProfiles.h`. `E220Radio.*` n'est finalement **pas** une copie : la bouée et la passerelle ont chacune le leur, qui reprend leur ancien code E220 tel quel (lecture du bruit sur 6 octets, traces, test de présence propres à chacun). La bouée a reçu `Logger::logf`, utilisé par le pilote RAK3172.
- **Bouée** : `tLoRaBand` reçoit `LORA_BAND_868`. `LoRaDataLinkManagement` passe par `LoRaRadio` sur Serial1 (Port E 19/27, toujours exclusif avec le LTE). Le menu MAINTENANCE *Communication* propose 868.
- **Passerelle** : `LoRaManager` passe par `LoRaRadio`. `readAmbientNoise` / topic `noise` seulement en E220. Le menu de démarrage propose 868.

Tant qu'une étape n'est pas faite, la copie de `LoRaBandProfiles.h` de ce dépôt reste l'ancienne : on ne propose pas le 868 dans un firmware qui ne sait pas le piloter.

## État — option terminée le 26/11/2026

| Étape | Dépôt | État |
|---|---|---|
| A.1 refactor E220 / `LoRaRadio` | Joystick-v2 | validé 433 / 920 sur matériel, commité |
| A.2–A.6 RAK3172, menu, sniffer, docs | Joystick-v2 | émission validée au sniffer (22/11), réception validée avec la bouée (26/11) |
| B bouée | Autonomous-GPS-Buoy | joystick ↔ bouée en 868 validé sur matériel (26/11) |
| C passerelle | OpenSailingRC-GroundStation 1.3.0 | passerelle ↔ bouées en 868 validé sur matériel (26/11) ; voir `GATEWAY_DESIGN.md` §12 |

## Vérification

- `pio run -e joystick-v2-core2` et `pio run -e joystick-v1-atoms3` compilent sans erreur.
- Après l'étape A.1 : joystick ↔ bouée actuelle en 433 et en 920, même comportement qu'avant (commandes, ACK, RSSI, bruit, menu).
- Après l'étape A.2–4 : avec l'Unit 868, la trace de démarrage montre les échanges AT, le passage en P2P et la configuration. Le sniffer reçoit les COMMAND du joystick (bon type, bonne taille, RSSI/SNR). Le menu propose et enregistre 868 / canal / puissance, et les avertissements de cycle d'utilisation s'affichent.
- Le compteur de temps d'antenne est cohérent avec le calcul ToA.
- Bout en bout (joystick ↔ bouée ↔ passerelle en 868) seulement après les étapes B et C.
