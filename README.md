# Gecko Slide: standalone slideshow firmware for the SES-imagotag V300 tag

Firmware and control page for the SES-imagotag V300 5.9" BWRY GU510, a four-colour (black, white, yellow, red) e-paper shelf tag built around an EFR32FG22. The tag keeps up to 10 pictures in its external flash, shows them as a slideshow and is controlled from a phone or PC over Bluetooth LE with a web page (Web Bluetooth). Fail-safe OTA bootloader, no cloud, no gateway.



https://github.com/user-attachments/assets/186bc194-f564-40d1-857a-5786471e9222



Control page ("Gecko Slide"): https://github.com/steanlab/gecko-slide (source: `docs/index.html`).

## What it does

- 10 slots of 720 x 256 pixels in the external flash, slideshow with a set interval, order and slot selection, plus panel cleaning cycles every N changes.
- The page converts any picture to the four panel colours (dithering with correction for the panel's dot gain) and uploads it over Bluetooth.
- Own Bluetooth LE link layer on top of Silicon Labs RAIL. The tag advertises as `Gecko-XXXX` only inside an access window (after power-up, after a phone is tapped on the NFC chip, and briefly after a connection). Dangerous commands need a fresh NFC tap.
- NFC: a tap shows the next slide and opens the window. The page can read, back up, write (text, link, Wi-Fi), unlock and restore the NFC chip's memory.
- Fail-safe A/B swap OTA firmware updates directly from the web page with automatic rollback if a trial boot fails.
- Battery monitor (five CR2450 in parallel), panel temperature from the panel's own sensor (chip sensor as fallback) and optional deep sleep (EM2).

## Repository

| Path | Content |
|---|---|
| `bootloader/sesoid_boot.slcp`, `main.c` | fail-safe A/B swap OTA bootloader (16 KiB at `0x00000`) |
| `firmware/sesoid.slcp`, `main.c`, `app.c` | application project file, start-up, sleep loop, radio set-up (linked at `0x06000`) |
| `ble_ll.c`, `ble_att.c`, `ble_acc.c` | link layer, attribute layer, access window |
| `ble_ctl.c`, `ble_up.c`, `ble_slide.c`, `ble_ota.c` | commands, slot upload and erase, slideshow and settings, OTA staging |
| `ble_panel.c`, `ble_splash.c` | panel driver, boot splash |
| `ble_flash.c`, `ble_nfc.c`, `ble_batt.c`, `ble_sys.c` | external flash, NFC chip, battery, chip helpers |
| `docs/index.html` | the control page (single file, also a PWA) |
| `docs/HARDWARE.md` | everything found out about the tag's hardware: pins, panel protocol, flash map, NFC chip, clocks |
| `docs/FACTORY_TAG.md` | first install on a factory (debug-locked) tag |
| `tools/` | `ble_probe.py` (flash the image and read diagnostics over SWD), `v300_unlock.py` (remove the debug lock), `make_splash.py`, `ll_sim.py` |
| `tests/host/` | host tests of the firmware modules (`acc`, `batt`, `nfc`, `panel`, `slide`, `up`) |
| `.github/workflows/build.yml`, `Dockerfile` | build |

## Build

GitHub Actions (`.github/workflows/build.yml`) builds with Gecko SDK 4.4.1 and publishes versioned artifacts under `gecko-slide-v<major>.<minor>.<run>`: `gecko-slide-boot-v*.bin` (bootloader), `gecko-slide-v*.bin` (OTA application image) and `gecko-slide-full-v*.bin` (combined SWD image starting at address `0x00000`). No local toolchain is needed.

## Flash

With a CMSIS-DAP debug probe on SWD and `pyocd`, flash the combined image to address `0x00000`:

    python tools/ble_probe.py --pack ./SiliconLabs.GeckoPlatform_EFR32FG22_DFP.2025.12.1.pack --flash gecko-slide-full-v2.0.x.bin --watch

For subsequent wireless updates from the control page, use the OTA image `gecko-slide-v2.0.x.bin` instead.

A factory tag is debug-locked: follow `docs/FACTORY_TAG.md` first.

## Tests

Host tests in `tests/host/` (`acc_host_test.c`, `batt_host_test.c`, `nfc_host_test.c`, `panel_host_test.cpp`, `slide_host_test.c`, `up_host_test.c`) build and run the firmware modules on a PC, and `tools/ll_sim.py` simulates the BLE link layer under packet loss.

## Status

Slideshow, upload, NFC window, battery and panel update are used on a real tag. The unlock script, fail-safe OTA bootloader and deep sleep (EM2) are new and should be verified carefully on hardware.

## Licence

Copyright (c) 2026 Siarhei Besarab (steanlab). Source code, page and documents: GNU GPL version 3 or later, see `LICENSE`. A separate commercial licence is available on request (contact steanlab on GitHub). Builds of this code contain parts of the Silicon Labs Gecko SDK, which keep their own licence (Silicon Labs Master Software License Agreement). The SDK itself is not part of this repository.
