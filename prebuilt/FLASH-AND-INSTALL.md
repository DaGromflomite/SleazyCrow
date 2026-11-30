# Sleazy Crow — Full Reinstall (Firmware + APK)

Recovery bundle for the **full BLE spam suite** build. The firmware here includes **everything**:
the Android long-run sustain work (Fast Pair rolling `0x09` / fixed-cast `0x0B` + duty-cycle pacing,
plus the app-side *protect-this-phone* self-exclusion + per-phone cooldown reset) **and** the ported
**Sour Apple** research tools (fixed action-code selector + stable-MAC fixed cast `0x0C`). Everything
needed to rebuild a machine from zero is here or in the repo: source (all branches), prebuilt firmware
binaries (`prebuilt/firmware/`, firmware `b72517b…` with both features), and the Android APK
(`app-release.apk`, attached as a **Release asset** on the repo — too big for git).

**Either location is self-sufficient:** this Desktop folder has the flashable firmware + APK + these
steps; the GitHub repo has source + `prebuilt/firmware/` + this doc, with the APK on the
`crowlongv1-recovery` Release. Flash the firmware (§1) and install the APK (§2) to recover fully.

**What the app + firmware do (full suite):**
- **Spoof List** — broadcast custom **BLE device-name** lists and **WiFi SSID** lists (32 entries per
  list, saved to SD). The `SpamModule` firmware + the app's Spoof List tab.
- **BLE Spam** — pairing-popup floods: Sour Apple (iOS Continuity), Fast Pair (Android), Swift Pair
  (Windows), Samsung EasySetup, Bad Apple, Kitchen Sink, and **Long-run Android (sustained)** — watch
  cards / earbuds with duty-cycle pacing, protect-this-phone self-exclusion, and cooldown reset. The
  `BleSpamModule` firmware + the app's BLE Spam tab.
- **Research knobs (serial only, not app buttons):** Apple fixed-cast `0x0C`, action-code selector,
  Samsung/Fast-Pair tuning — all in this firmware, driven over the `0xAA`/`0x7A` serial protocol.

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

In this Desktop folder it's `SleazyCrow-longrun.apk`. On GitHub it's attached as a **Release asset**
(`crowlongv1-recovery` → `app-release.apk`); a larger debug APK is also attached.

```bash
# with the phone connected and USB debugging on (use whichever filename you have):
adb install -r SleazyCrow-longrun.apk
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

- **Start:** cmd `0x77` `[attack]` — `0x01` = Sour Apple (Continuity), `0x05` = Samsung watch/buds,
  `0x07` = Fast Pair stable cast, `0x09` = rolling identity, `0x0B` = **fixed watch cast (Android
  long-run winner)**, `0x0C` = **Apple stable-MAC fixed cast (research)**. **Stop:** `0x78`. **Status:** `0x79`.
- **Tune (`0x7A`):** `[intervalMs][macHold/cast][appleVariant][dwellSec][cooldownSec][burstSec][quietSec]([actionCode])`.
  Duty-cycle pacing = `burstSec`/`quietSec` (advertise `burst`, go silent `quiet`, repeat); this is
  what sustains Android popups in waves instead of being locked out after ~1 min. Optional 8th byte
  `actionCode` pins one Continuity action (0 = round-robin; Sour Apple research).
- **Note on Sour Apple:** `0x01` is the shipping attack; fully-patched iOS (27) hard-caps the pairing
  UI at ~3 pops/reboot regardless of technique (`0x0C`/action-code are research tools that confirmed
  this). Older iOS and the Android attacks are not capped.
- **Measured sustain (warm cache, Pixel):** 50 s burst / 30 s quiet, cast 3 → ~4.6 popups/min, zero
  spoofing blocks for ~6 min/phone. The equilibrium sweep (`tools/blespam-sustain/`) searches for a
  break time that loops indefinitely.

**Authorized security testing / your own devices only.**
