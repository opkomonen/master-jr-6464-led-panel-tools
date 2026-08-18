# Master JR 6464 / YSTP01 BLE Protocol Notes

The BLE protocol was reverse engineered from packet captures, controlled test
images, and hardware validation on a Master JR 6464 / LOY SPACE-style 64x64
LED panel.

This document describes observed wire behavior and the independently implemented
Python/C++ encoder in this repository. No proprietary application code is needed
to use the protocol.

## Hardware

- Product tested: Master JR 6464 64x64 LED backpack panel
- Display resource format: `YSTP01`
- BLE device name pattern: `YS62XXXXXXXXL` (per-unit digits vary)
- BLE service UUID: `0000fff0-0000-1000-8000-00805f9b34fb`
- Write characteristic UUID: `0000fff2-0000-1000-8000-00805f9b34fb`
- Indicate characteristic UUID: `0000fff1-0000-1000-8000-00805f9b34fb`

Other rebrands or firmware versions may differ.

## Frame Envelope

All observed command frames use the same envelope:

```text
AA 55 FF FF | len(2) | seq(2) | C1 | major | minor | payload... | checksum(2)
```

Multi-byte integer fields are little-endian.

- `len` counts from `seq` through `checksum`, including the checksum bytes.
- `seq` is echoed in acknowledgements. Incrementing per command is useful for
  diagnostics.
- `0xC1` is the command constant byte.
- `checksum` is the 16-bit additive sum of every previous byte in the frame,
  including `AA55FFFF` and `len`, stored little-endian.

Acknowledgements have this general shape:

```text
AA 55 FF FF 07 00 <seq-le> 81 82 00 <checksum-le>
```

Indications can arrive split across callback boundaries, so receivers should
parse acknowledgements as a byte stream.

## Display Power

```text
major=0x02 minor=0x04 payload=02 00 <state>
```

- `state=0x00`: display off
- `state=0x01`: display on

Example off command with `seq=1`:

```text
aa55ffff0a000100c10204020000d103
```

## Select Stored Program

```text
major=0x02 minor=0x36
payload=3e 01 <index0> 00 <59-byte ramp: 01..3b>
```

- Program IDs in the mobile UI are 1-based.
- The wire index is 0-based.
- The 59-byte ramp has been preserved because it was present in every observed
  select command.

Example program 1 select command with `seq=11`:

```text
aa55ffff46000b00c102363e0100000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f303132333435363738393a3b700b
```

## Delete Program

```text
major=0x02 minor=0x08 payload=02 00 <index0>
```

Deleting behaves like removing an entry from an array: later banks shift down.
Repeatedly deleting index `0` clears user-created entries from the front. Bank 1
appears to remain as a factory/default program.

## YSTP01 Image Upload

The image upload path writes a complete 64x64 RGB image into a stored program
bank. The public implementation lives in:

- `ystp01_encoder.py`
- `src/ystp01_encoder.h`
- `src/ystp01_encoder.cpp`

The resource body starts with:

```text
59 53 54 50 30 31 | width(2) | height(2) | pages(2) | len_valid(2) | bit_depth(1)
```

That is ASCII `YSTP01`, followed by little-endian metadata.

For indexed images:

- A palette follows the 15-byte header.
- Palette entries are stored as 3-byte little-endian colors.
- Pixel indices are packed into rows using the selected bit depth.
- The encoder chooses the smallest bit depth that can represent the image
  palette: 1, 2, 4, or 8 bpp. It falls back to 24 bpp for high-color images.

For the common one-resource-chunk case, the upload is a single combined
`major=0x02 minor=0x08` command containing:

1. Program header payload
2. Graphic item payload
3. One resource chunk payload containing the `YSTP01` resource

For larger resources, the upload uses a small header and continuation frames in
the `minor=0x09` family.

The tested 64x64 name/text images fit in the single-frame upload path.

## Bank Range

Banks 2 through 60 should be treated as the reliable working range for custom
uploads. Bank 1 behaves like a fallback/default slot. Higher banks accepted some
writes during testing but did not reliably select the newly written image.

## ESP32 Standalone Mode

The ESP32 firmware renders names locally, encodes them as `YSTP01`, uploads them
over BLE, and selects the corresponding panel bank.

Default behavior:

- Bank 2: large split last-name view
- Bank 3: full-name view
- IO0: previous entry
- IO47: next entry
- The panel alternates between banks 2 and 3 after upload
- The ESP32 TFT shows connection state and the selected entry

Useful serial commands:

```text
status
next
prev
reload
uploadred
selectpair
alt on
alt off
ack on
ack off
ble on
ble off
buttons on
buttons off
dumpframes
dumpnative <last|full> <bank>
on
off
1..60
```

## Build And Test

Python tests:

```bash
python -m unittest discover -s tests
```

ESP32 build:

```bash
python -m platformio run
```

ESP32 upload:

```bash
python -m platformio run -t upload
```

The tested board target is configured in `platformio.ini`.
