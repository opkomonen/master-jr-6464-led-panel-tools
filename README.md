# Master JR 6464 LED Panel Tools

Python and ESP32 tools for controlling a Master JR 6464 / YSTP01-style 64x64
BLE LED panel.

The BLE protocol was reverse engineered from packet captures, controlled test
images, and hardware validation. The image encoder in this repository is an
independent Python/C++ implementation of the observed `YSTP01` upload format.

## Features

- Build BLE command frames with the `AA55FFFF` envelope.
- Turn the display on/off.
- Select stored program banks.
- Upload 64x64 images using the `YSTP01` image resource format.
- Render large text/name screens.
- Run an ESP32-S3 as a standalone BLE controller and text display driver.

## Hardware Tested

- Master JR 6464 64x64 LED backpack panel
- BLE device name: `YS62XXXXXXXXL` pattern, with per-unit digits
- ESP32-S3 board with Arduino/NimBLE through PlatformIO
- LilyGO T-QT Pro-style 128x128 TFT board configuration

Other rebrands or firmware versions may need small adjustments.

## Protocol

See [PROTOCOL.md](PROTOCOL.md) for the observed BLE frame format, command
payloads, bank behavior, and `YSTP01` image upload structure.

## Python

Install Python dependencies:

```bash
python -m pip install -r requirements.txt
```

Run tests:

```bash
python -m unittest discover -s tests
```

Generate/upload frames with the clean encoder:

```python
from pathlib import Path
from ystp01_encoder import build_upload_frames

frames = build_upload_frames(Path("image.png"), bank=2)
```

## ESP32 Firmware

Build:

```bash
python -m platformio run
```

Upload:

```bash
python -m platformio run -t upload
```

On boot, the firmware connects to the panel, uploads two text images to banks
`2` and `3`, and alternates between them. The physical buttons move through the
compiled-in demo name list.

## Notes

- Banks `2..60` are treated as the reliable custom-program range.
- Bank `1` appears to behave as a factory/default fallback.
- Only hardware owned by the operator should be controlled.
- This project is experimental and not affiliated with the original device
  manufacturer.
