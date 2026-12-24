# PassGenWave

[English](README.md) | **Deutsch**

Passwortgenerator für den Flipper Zero (Momentum-Firmware mntm-012).

> Diese App wurde mit Unterstützung der KI Claude (Anthropic) entworfen.

## Funktionen

- Länge 8 bis 32 Zeichen
- Buchstaben, Zahlen, Buchstaben + Zahlen, Sonderzeichen, Umlaute
- Zufall aus dem Hardware-Zufallsgenerator des Flippers
- Übertragung per QR-Code, NFC-Simulation oder NTAG213/215/216
- **V2:** zusätzlich als Bluetooth-Tastatur (Layouts: DE Android/Windows, DE iPhone, US)

## Sprachen

V2 gibt es auf Deutsch (`passgenwave2.fap`) und Englisch (`passgenwave2_en.fap`).
Installiere nur eine davon, da jede ihre Bluetooth-Kopplung getrennt speichert.
V1 gibt es nur auf Deutsch.

## Bedienung (V2)

| Bildschirm | Taste | Aktion |
|---|---|---|
| Menü | ↑ ↓ / ← → / OK | Zeile wählen / Wert ändern / generieren |
| Passwort | ↑ | neues Passwort |
| Passwort | ← | QR-Code |
| Passwort | → | NFC-Menü |
| Passwort | OK | Bluetooth |
| Bluetooth | ← → | Tastaturlayout |
| Bluetooth | OK | Passwort tippen |
| Bluetooth | ↑ | Kopplung löschen |

In V1 erzeugt OK ein neues Passwort, Bluetooth gibt es dort nicht.

## Bauen und installieren

Benötigt [uFBT](https://github.com/flipperdevices/flipperzero-ufbt) mit dem SDK von
[Momentum mntm-012](https://github.com/Next-Flip/Momentum-Firmware/releases/tag/mntm-012)
(Datei `flipper-z-f7-sdk-mntm-012.zip`):

```sh
pip install ufbt
ufbt update --local=flipper-z-f7-sdk-mntm-012.zip --hw-target=f7
cd v2
ufbt faps     # baut dist/passgenwave2.fap (Deutsch) und dist/passgenwave2_en.fap (Englisch)
```

## Sicherheitshinweise

- QR-Code und NFC sind unverschlüsselt. Ein beschriebener Tag ist für jeden lesbar.
- Beim Tippen per Bluetooth muss das Layout zum Zielgerät passen und die Feststelltaste aus sein.
- Die App wurde nicht unabhängig geprüft. Nutzung auf eigene Gefahr.

## Lizenz

MIT, siehe `LICENSE`. QR-Code-Bibliothek: [qrcodegen](https://github.com/nayuki/QR-Code-generator)
von Project Nayuki (MIT, Hinweis im Quelltext).
