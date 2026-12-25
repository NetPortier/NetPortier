# NetPortier

[English](README.md)

**Choisir quels appareils de la maison ont internet, et pour combien de
temps.** NetPortier est un petit boîtier ESP32 qui pilote une FRITZ!Box : chaque
appareil est toujours ouvert, ou coupé et ouvert à la demande. Un parent ouvre
depuis son téléphone ou donne un ticket (un code et un QR code) ; le temps
écoulé, internet se recoupe tout seul. Un appareil inconnu est coupé d'office.
Le réseau local, lui, reste accessible.

**Pour l'installer, pas besoin de lire la suite** : le
[site du projet](https://netportier.github.io/NetPortier/) guide pas à pas,
depuis le navigateur, en français, anglais, néerlandais et allemand. La suite s'adresse aux personnes qui veulent
modifier NetPortier.

> **État : version d'essai.** Les règles, le client de la box et les pages sont
> essayés contre une FRITZ!Box simulée. Le Wi-Fi, HTTPS, la reconnaissance des
> appareils et la mémoire disponible n'ont pas encore été mesurés sur une vraie
> carte. Le droit minimal du compte FRITZ!Box reste à confirmer.

## Le modèle

| Groupe | Internet |
|---|---|
| Enfant | coupé, sauf ticket ou ouverture par un parent |
| Confiance | jamais touché |
| Inconnu (tout le reste) | coupé, sauf ticket ou ouverture par un parent |
| Infrastructure (box, carte, IP protégées) | jamais coupé |

- Un appareil est reconnu par son adresse MAC, traduite en IP au moment d'agir.
- Couper, c'est `DisallowWANAccessByIP` (TR-064). La carte relit la box chaque
  minute, et à l'échéance de chaque accès, et ne corrige que les écarts.
- Une carte neuve est en **mode observation** : elle n'écrit rien sur la box
  avant « Activer le filtrage ».
- Un ticket sert une fois ; son temps part de l'utilisation. Cinq codes faux
  par appareil et par quart d'heure, trente au total.

## Compiler et essayer

Cartes : `esp32dev` et `esp32s3` (4 Mo de flash), avec
[PlatformIO](https://platformio.org). `esp32c3` est décrit mais n'a jamais été
compilé.

```bash
pio run -e esp32dev -t upload -t monitor   # compiler, installer, lire la console
./test/run.sh                              # essais sur Mac ou Linux, sans carte ni box
SAN=thread ./test/run.sh                   # accès concurrents
python3 scripts/build_site.py              # site complet dans _site/
```

| Dossier | Rôle |
|---|---|
| `src/core/` | tout NetPortier, en C++ portable |
| `src/esp/` | Wi-Fi, HTTP et HTTPS, certificat, table ARP, premier réglage |
| `assets/` | style, script et images des pages de la carte |
| `site/` | site public, un dossier par langue ; `scripts/build_site.py` l'assemble et vérifie que les traductions ont la même structure |
| `animation/` | scène Blender de la vidéo d'accueil, et le script qui la calcule |
| `test/` | fausse FRITZ!Box et essais |

## Limites connues

- Les pages de la carte sont en français seulement ; le site en cite les boutons
  et les traduit.
- La carte s'appelle `netportier` sur le réseau : en changer le nom dans les réglages
  si une autre machine le porte déjà.
- Pas de notification au parent. Certificat auto-signé, donc une alerte du
  navigateur ; un certificat reconnu se colle dans les réglages.
- Mots de passe du Wi-Fi et de la box en clair dans la flash ; celui du parent
  est haché.
- Un seul NetPortier par box : deux se déferaient mutuellement. De même avec
  Vesper, la version Python dont ce projet est issu.
- Débrancher la carte fige l'état de la box, y compris un accès ouvert.
- Une adresse MAC se copie ; la 4G et la 5G échappent à la box.

## Composants tiers

[Arduino-ESP32](https://github.com/espressif/arduino-esp32),
[ArduinoJson](https://arduinojson.org),
[ESP Web Tools](https://github.com/esphome/esp-web-tools) (Apache-2.0, copié
dans `site/vendor/`), polices Bricolage Grotesque et Atkinson Hyperlegible
(licences dans `site/fonts/`).

## Licence

NetPortier est distribué sous [licence GPL-3.0](LICENSE). Les composants tiers
gardent la leur.
