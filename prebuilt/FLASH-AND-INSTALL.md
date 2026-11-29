# Sleazy Crow — Full Reinstall (Firmware + APK)

Recovery bundle for the **long-run BLE spam** build (Fast Pair rolling-identity `0x09` +
duty-cycle pacing). Everything needed to rebuild a machine from zero is here or in the repo:
source (all branches), prebuilt firmware binaries (`prebuilt/firmware/`), and the Android APK
(attached as a **Release asset** on this repo — too big for git).

- **Firmware source:** branch `feature/spam-suite` (this is the working line; `main`/`v2-unstable` are the published/unstable lines).
- **App source:** `mobile_app/` (Flutter).
- **Binary integrity:** `prebuilt/firmware/SHA256SUMS.txt`.

---

## 1. Flash the firmware (ESP32 — "Sleazy Crow" board, `esp32dev` / ESP32-WROOM / PICO-D4)

### Option A — flash the prebuilt binaries (fastest, no build)

Needs Python + `esptool` (`pip install esptool`). Connect the Crow by USB and find its COM port
(Device Manager → "USB-SERIAL CH340 (COMxx)", or `python -m serial.tools.list_ports`).

From `prebuilt/firmware/`, replace `COM22` with your port:

```bash
python -m esptool --chip esp32 -p COM22 -b 460800 \
  --before default-reset --after hard-reset \
  write-flash -z --flash-mode dio --flash-freq 40m --flash-size detect \
  0x1000  bootloader.bin \
  0x8000  partitions.bin \
  0xe000  boot_app0.bin \
  0x10000 firmware.bin
```

Partition layout (from `partitions.csv`): bootloader `0x1000`, partition table `0x8000`,
OTA-data `0xe000` (the `boot_app0.bin` points the bootloader at app slot 0), app `0x10000`.

If the flash is flaky (this board's chip has been intermittent), just re-run the command — it
verifies with `Hash of data verified.` on success. Use a shorter data cable / different USB port
if it won't connect. If `esptool` can't sync, hold the board's BOOT button while it starts.

### Option B — rebuild from source

Needs [PlatformIO](https://platformio.org/) (`pip install platformio`). From the repo root:

```bash
# build out-of-tree so the Nextcloud-synced working copy isn't disturbed mid-build
PLATFORMIO_BUILD_DIR=/tmp/sc_build pio run -e esp32dev
# binaries land in /tmp/sc_build/esp32dev/{bootloader,partitions,firmware}.bin
```
Then flash them with the Option A command. Do **not** use `pio run -t upload` on this setup
(it can orphan and hold the COM port); always flash with direct `esptool`.

---

## 2. Install the Android app (APK)

The APK is attached as a **Release asset** on this repo (Releases → latest). `SleazyCrow.apk`
(release build) is the normal install; a debug APK is also attached.

```bash
# with the phone connected and USB debugging on:
adb install -r SleazyCrow.apk
# or copy the APK to the phone and tap it (enable "install unknown apps" for your file manager)
```

If a previous build is installed with a different signature, uninstall it first
(`adb uninstall com.sleazycrow.app` — check the real package id in `mobile_app/android/app/build.gradle`),
then install.

### Rebuild the APK from source
```bash
cd mobile_app
flutter pub get
flutter build apk --release     # output: build/app/outputs/flutter-apk/app-release.apk
```

---

## 3. Long-run BLE spam — how to drive it

The firmware control protocol (serial `0xAA` frames or BLE) is documented in
`docs/BLE-SPAM-SUITE.md`. Quick reference:

- **Start:** cmd `0x77` `[attack]` — `0x07` = Fast Pair stable cast, `0x09` = rolling identity,
  `0x05` = Samsung watch/buds. **Stop:** `0x78`. **Status:** `0x79`.
- **Tune (`0x7A`):** `[intervalMs][macHold/cast][appleVariant][dwellSec][cooldownSec][burstSec][quietSec]`.
  Duty-cycle pacing = `burstSec`/`quietSec` (advertise `burst`, go silent `quiet`, repeat); this is
  what sustains popups in waves instead of being locked out after ~1 min.
- **Measured sustain (warm cache, Pixel):** 50 s burst / 30 s quiet, cast 3 → ~4.6 popups/min, zero
  spoofing blocks for ~6 min/phone. The equilibrium sweep (`tools/blespam-sustain/`) searches for a
  break time that loops indefinitely.

**Authorized security testing / your own devices only.**
