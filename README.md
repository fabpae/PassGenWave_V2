# PassGenWave

**English** | [Deutsch](README.de.md)

Password generator for the Flipper Zero (Momentum firmware mntm-012).

> This app was designed with the help of the AI Claude (Anthropic).

## Features

- Length 8 to 32 characters
- Letters, numbers, letters + numbers, symbols, German umlauts
- Randomness from the Flipper's hardware random number generator
- Transfer via QR code, NFC emulation or NTAG213/215/216
- **V2:** also acts as a Bluetooth keyboard (layouts: DE Android/Windows, DE iPhone, US)

## Languages

V2 is available in English (`passgenwave2_en.fap`) and German (`passgenwave2.fap`).
Install only one of them, as each stores its Bluetooth pairing separately.
V1 is German only.

## Controls (V2)

| Screen | Button | Action |
|---|---|---|
| Menu | Up/Down, Left/Right, OK | select row, change value, generate |
| Password | Up | new password |
| Password | Left | QR code |
| Password | Right | NFC menu |
| Password | OK | Bluetooth |
| Bluetooth | Left/Right | keyboard layout |
| Bluetooth | OK | type password |
| Bluetooth | Up | remove pairing |

In V1, OK creates a new password and there is no Bluetooth.

## Build and install

Requires [uFBT](https://github.com/flipperdevices/flipperzero-ufbt) with the SDK from
[Momentum mntm-012](https://github.com/Next-Flip/Momentum-Firmware/releases/tag/mntm-012)
(file `flipper-z-f7-sdk-mntm-012.zip`):

```sh
pip install ufbt
ufbt update --local=flipper-z-f7-sdk-mntm-012.zip --hw-target=f7
cd v2
ufbt faps     # builds dist/passgenwave2.fap (German) and dist/passgenwave2_en.fap (English)
```

Copy the `.fap` file to `apps/Tools/` on the SD card.

## Security notes

- QR codes and NFC are not encrypted. Anyone can read a written tag.
- When typing via Bluetooth, the layout must match the target device and Caps Lock must be off.
- The app has not been independently audited. Use at your own risk.

## License

MIT, see `LICENSE`. QR code library: [qrcodegen](https://github.com/nayuki/QR-Code-generator)
by Project Nayuki (MIT, notice in the source files).
