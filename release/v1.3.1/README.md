# Release 1.3.1 — OpenSailingRC Controller V1 (AtomS3) / V2 (Core2)

🇫🇷 Version française ci-dessous &nbsp;·&nbsp; 🇬🇧 English version at the end of this document

<br>

---

# 🇫🇷 Version française

| Contrôleur | Écran | Binaire |
|---|---|---|
| Contrôleur V1 | AtomS3 | `OpenSailingRC_Joystick_v1.3.1_AtomS3_MERGED.bin` |
| Contrôleur V2 | Core2 | `OpenSailingRC_Joystick_v1.3.1_Core2_MERGED.bin` |

<br>

## ⚠️ À lire avant de flasher

- **Choisir le binaire de votre écran.** Celui de l'AtomS3 ne fonctionne pas sur un Core2, et inversement.

- **Mettre à jour tout l'écosystème** : contrôleur 1.3.1, bouée 1.3.1, Station sol 1.3.1.

- **Flasher efface les réglages enregistrés.** Le contrôleur redémarre en LoRa 433 MHz, canal 24, 22 dBm. Le V2 relit ses réglages sur la carte SD, s'ils y ont déjà été sauvegardés par une version 1.3.

- **En Europe, la bande 433 MHz est limitée à 10 dBm.** La valeur par défaut (22 dBm) dépasse cette limite : la réduire dans le menu.

<br>

## Nouveautés depuis 1.2.2

### Configuration à l'écran, sans recompiler

- **Menu de configuration au démarrage** : liaison (LoRa ou WIFI), bande, puissance et canal LoRa.

- Le contrôleur affiche ses réglages pendant 7 secondes au démarrage, le temps d'ouvrir le menu.

### Nouvelles bandes LoRa

| Bande | Module |
|---|---|
| 433 MHz - EU | Unit LoRa E220-400T22S |
| 920 MHz - JP | Unit LoRa E220-900T22S(JP) |
| 868 MHz - EU | Unit LoRaWAN-EU868 (RAK3172) — **nouveau** |
| 915 MHz - US | Unit LoRaWAN-US915 (RAK3172) — **nouveau** |
| 923 MHz - AS | Unit LoRaWAN-AS923 (RAK3172) — **nouveau** |

Le contrôleur, la bouée et la Station sol doivent utiliser le même type de module, la même bande et le même canal.

### Écran

- **Message d'erreur si la radio ne répond pas** : `LoRa init failed` ou `WIFI init failed`, au lieu d'un écran figé.

- Les contrôleurs s'affichent sous les noms `Controller V1` et `Controller V2`. Tous les textes de l'écran sont en anglais.

- L'état de démarrage de la bouée s'affiche `CONFIGURATION`.

### Corrections

- **Liaison WIFI** : certaines commandes pouvaient être perdues à l'émission.

- **Module E220** : le bruit radio est de nouveau mesuré au démarrage.

<br>

## Installation

1. Flasher le binaire fusionné à l'adresse **0x0** (M5Burner le fait d'office), ou en ligne de commande :

   ```bash
   # Contrôleur V1 (AtomS3)
   esptool.py --chip esp32s3 --baud 921600 write_flash 0x0 OpenSailingRC_Joystick_v1.3.1_AtomS3_MERGED.bin

   # Contrôleur V2 (Core2)
   esptool.py --chip esp32 --baud 921600 write_flash 0x0 OpenSailingRC_Joystick_v1.3.1_Core2_MERGED.bin
   ```

2. Au démarrage, vérifier les réglages affichés. Pour les modifier, maintenir 2 secondes :
   - V1 : le bouton de l'écran AtomS3 ;
   - V2 : le bouton **SETUP**, en bas à gauche de l'écran.
3. Dans le menu, le stick vers le haut ou le bas choisit une ligne, vers la gauche ou la droite change la valeur. Aller sur *Save & start* et valider :
   - V1 : bouton jaune droit ;
   - V2 : bouton bleu.

Sans action pendant une minute, le contrôleur démarre sans enregistrer.

### Module RAK3172 (868 / 915 / 923 MHz)

Rien d'autre à faire : la configuration est envoyée au module à chaque démarrage.

### Module E220 (433 / 920 MHz)

Le E220 conserve sa configuration **dans sa propre mémoire**. Si le contrôleur fonctionnait en 1.2.2 et que la bande, le canal et la puissance ne changent pas, il n'y a rien à faire. Sinon, après avoir enregistré les réglages dans le menu :

1. **Couper l'alimentation.** Un reset ne suffit pas.
2. Switch M0/M1 sur **OFF** (position marquée sur le module), remettre sous tension et attendre la fin du démarrage.
3. **Couper l'alimentation.**
4. Switch M0/M1 sur **ON**, remettre sous tension.

En 920 MHz, utiliser un canal de **0 à 30** : le menu en propose jusqu'à 37, mais le module refuse les suivants.

### Si `LoRa init failed` s'affiche

- Vérifier que le module est bien branché.
- Vérifier que la bande du menu correspond au module.
- E220 neuf, ou jamais utilisé avec une version 1.2.2 ou plus récente : le configurer comme ci-dessus.

Le contrôleur reste arrêté sur ce message : le redémarrer après correction.

### Vérification

- **Vérifier qu'une commande passe réellement**, avant toute mise à l'eau.

<br>
<br>

---

# 🇬🇧 English version

| Controller | Screen | Binary |
|---|---|---|
| Controller V1 | AtomS3 | `OpenSailingRC_Joystick_v1.3.1_AtomS3_MERGED.bin` |
| Controller V2 | Core2 | `OpenSailingRC_Joystick_v1.3.1_Core2_MERGED.bin` |

<br>

## ⚠️ Read before flashing

- **Pick the binary for your screen.** The AtomS3 one does not work on a Core2, and vice versa.

- **Update the whole ecosystem**: controller 1.3.1, buoy 1.3.1, Ground Station 1.3.1.

- **Flashing erases the stored settings.** The controller restarts on LoRa 433 MHz, channel 24, 22 dBm. The V2 reads its settings back from the SD card, if a 1.3 version has already saved them there.

- **In Europe, the 433 MHz band is limited to 10 dBm.** The default value (22 dBm) exceeds this limit: lower it in the menu.

<br>

## What's new since 1.2.2

### On-screen configuration, no rebuild needed

- **Configuration menu at boot**: link (LoRa or WIFI), LoRa band, power and channel.

- The controller shows its settings for 7 seconds at boot, leaving time to open the menu.

### New LoRa bands

| Band | Module |
|---|---|
| 433 MHz - EU | Unit LoRa E220-400T22S |
| 920 MHz - JP | Unit LoRa E220-900T22S(JP) |
| 868 MHz - EU | Unit LoRaWAN-EU868 (RAK3172) — **new** |
| 915 MHz - US | Unit LoRaWAN-US915 (RAK3172) — **new** |
| 923 MHz - AS | Unit LoRaWAN-AS923 (RAK3172) — **new** |

The controller, the buoy and the Ground Station must use the same type of module, the same band and the same channel.

### Screen

- **Error message if the radio does not respond**: `LoRa init failed` or `WIFI init failed`, instead of a frozen screen.

- The controllers are now shown as `Controller V1` and `Controller V2`. All screen texts are in English.

- The buoy's startup state is shown as `CONFIGURATION`.

### Fixes

- **WIFI link**: some commands could be lost when sent.

- **E220 module**: the radio noise is measured again at boot.

<br>

## Installation

1. Flash the merged binary at address **0x0** (M5Burner always does), or from the command line:

   ```bash
   # Controller V1 (AtomS3)
   esptool.py --chip esp32s3 --baud 921600 write_flash 0x0 OpenSailingRC_Joystick_v1.3.1_AtomS3_MERGED.bin

   # Controller V2 (Core2)
   esptool.py --chip esp32 --baud 921600 write_flash 0x0 OpenSailingRC_Joystick_v1.3.1_Core2_MERGED.bin
   ```

2. At boot, check the settings shown. To change them, hold for 2 seconds:
   - V1: the AtomS3 screen button;
   - V2: the **SETUP** button, at the bottom left of the screen.
3. In the menu, move the stick up or down to choose a line, left or right to change the value. Go to *Save & start* and confirm:
   - V1: right yellow button;
   - V2: blue button.

After one minute without any action, the controller starts without saving.

### RAK3172 module (868 / 915 / 923 MHz)

Nothing else to do: the configuration is sent to the module at every boot.

### E220 module (433 / 920 MHz)

The E220 keeps its configuration **in its own memory**. If the controller was running 1.2.2 and the band, channel and power do not change, there is nothing to do. Otherwise, after saving the settings in the menu:

1. **Cut the power.** A reset is not enough.
2. Set the M0/M1 switch to **OFF** (as marked on the module), power up and wait for the boot to complete.
3. **Cut the power.**
4. Set the M0/M1 switch to **ON**, power up again.

On 920 MHz, use a channel from **0 to 30**: the menu offers up to 37, but the module rejects the higher ones.

### If `LoRa init failed` is shown

- Check that the module is properly connected.
- Check that the band in the menu matches the module.
- New E220, or one never used with version 1.2.2 or later: configure it as described above.

The controller stays stopped on this message: restart it once the problem is fixed.

### Check

- **Check that a command actually gets through** before putting the buoy in the water.
