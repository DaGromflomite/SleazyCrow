# Spam Suite — Build Status & Handoff (Message Broadcast / Karma / Popup Packs)

**Durable record — last updated 2026-11-26.** Branch: `feature/spam-suite` (off `dev` @ c6da10e).
`dev`/`main` are FROZEN at the shipped firmware (v2.3.5-beta). Commit locally only; do NOT publish
without the user's explicit word. Test Crow = **COM22** (ESP32-PICO-D4 v1.1), dedicated/sacrificial.
User's other Crow stays on the last release as reference. No ship rush; full OTA + regression of
EVERYTHING before shipping.

## The feature (user-approved next update) — three functions, build IN ORDER
1. **Message Broadcast** (headline, Type A): user types a line-by-line list; it broadcasts as **BLE
   device names** AND/OR **WiFi SSIDs** so people see the messages when they open their BT/WiFi list.
   PASSIVE (not popups). Must: on-device list editor + transmit now; SAVE/LOAD reusable lists
   (file system; decided app-side/phone storage first, SD later); radio selector WiFi/BLE/BOTH.
2. **Karma** (WiFi): sniff probe requests + impersonate OPEN saved networks (xfinitywifi/attwifi/…)
   so phones auto-join → "sign-in"/captive popups. ESP32-capable (beacon ✓ + promiscuous RX),
   NOT yet PoC'd — needs its own PoC before promises.
3. **Popup Packs** (Type B, separate ops): Sour Apple, Kitchen Sink, Android(FastPair), Windows
   SwiftPair, macOS Continuity. Need VERIFIED payloads (never hardcode from memory). Prove on the
   user's jailbroken iPhone X (vulnerable oracle); modern phones mostly patched = bonus, not gate.
   "Improve on patched": win = breadth/freshness/OS-targeting/UX, NOT un-patching a phone.

## FEASIBILITY — ALL PROVEN ON HARDWARE (bench, 2026-11-26)
Three throwaway PoCs on disk: `C:\Users\Timot\blespam-poc`, `wifispam-poc`, `combospam-poc`
(PlatformIO, NimBLE 1.4.3, same toolchain as firmware).
- **BLE name broadcast**: custom names visible on real scan, per-ad MAC rotation CONFIRMED (same
  name under multiple NRPA addrs). Coexists with held app BLE link (15 s, connected=1, no drop).
- **WiFi SSID broadcast**: beacon injection via `esp_wifi_80211_tx(WIFI_IF_AP,...)`; Pixel 8 Pro saw
  all SSIDs, rotating BSSIDs. Coexists with app BLE link. GOTCHA: Android WiFi scan throttling hides
  fresh results — `adb shell cmd wifi set-scan-throttle-enabled false` fixes it.
- **BOTH AT ONCE (novel)**: one ESP32 ran BLE name spam + WiFi beacon spam SIMULTANEOUSLY while
  holding the app BLE link — 15 s, connected=1, ble_cycles 0→135 + wifi_beacons 0→1479 concurrently.
- App-controlled start/stop everywhere; no physical button needed. BLE name cap ~29 chars, WiFi 32.
- WiFi beacon frame built from 802.11 spec (deterministic, not a secret test vector) — OK to construct.

## FIRMWARE BUILT (on branch)
Commits: 9188bfd (Message Broadcast firmware), affd06e (gate WiFi behind SPAM_ENABLE_WIFI).
- `src/modules/spam/SpamModule.{h,cpp}` — broadcast engine (BLE + WiFi, mode mask BLE|WiFi|both),
  WiFi gated behind `SPAM_ENABLE_WIFI` (default 0). Ported from combospam PoC.
- `include/SpamCommands.h` — handlers 0x74 START / 0x75 STOP / 0x76 STATUS. Registered in main.cpp.
- Notification plumbing: `NotificationType::SpamEvent` (ClientsManager.h) + `MSG_SPAM_STATUS=0xD8`
  (BinaryMessages.h).
- **BLE broadcast VERIFIED end-to-end on COM22**: boots clean (v2.3.5-beta), SPAM_START over serial
  broadcasts custom BLE names live with rotating MACs.
- App (Flutter) UI NOT built yet. Next phase after firmware foundation is solid.

### Serial command frame (to drive 0x74/0x75/0x76 without the app, for testing)
`[0xAA][0x01 packetType][0x00 chunkId][0x00 chunkNum][0x01 totalChunks][dataLen LE 2B][payload][XOR checksum]`
payload[0] = command id. SPAM_START payload = `[0x74][mode][channel][count]` then count×`[len][utf8]`.
mode bit0=BLE, bit1=WiFi. Test scripts in session scratchpad (sc_cmd_test.py etc.).

## THE BLOCKER: WiFi boot-OOM (under active investigation)
Enabling WiFi (`-DSPAM_ENABLE_WIFI=1`) makes the FULL firmware **boot-loop**: `esp_timer_init_os`
can't create its task (NO_MEM) during `do_secondary_init`, BEFORE setup(). Isolated & verified:
clean dev boots on COM22; BLE-only spam build boots; WiFi-linked build crashes. So WiFi linking is
the trigger. addr2line confirmed `__esp_system_init_fn_esp_timer_init_os` at esp_timer.c:566.

### OPTIONS being evaluated (data-driven, no guessing)
- **Option 1**: move big static task stacks to dynamic (`xTaskCreate`) to free boot-time static DRAM.
  Band-aid; keeps toolchain standard; risk = heap fragmentation + razor-thin margin + runtime peak OOM.
- **Option 2**: custom sdkconfig (BLE-only BT mode / trim WiFi buffers) via esp32-arduino-lib-builder
  or hybrid IDF build. Raises real ceiling; risk = toolchain/reproducibility burden + re-validate all.
  NOTE: platform has NO `custom_sdkconfig` toggle for Arduino framework (verified). Nothing in firmware
  uses Classic BT/Bluedroid (verified) — safe to drop.

### MEASURED DATA SO FAR (real numbers, not estimates)
- Static DRAM: BLE-only = 102,876 B; WiFi build = 121,860 B → **WiFi+coex adds ~18.5 KB static**.
- Free internal DRAM at setup() start (BLE-only, booting) = ~125 KB, largest block ~108 KB. So total
  DRAM is NOT the limit — the constraint is the SMALLER early-boot heap pool when esp_timer runs.
- **Ballast test**: adding 20 KB static BSS to the BLE-only build REPRODUCES the exact esp_timer crash.
  => the crash IS generic-static-footprint-sensitive (not WiFi-specific) => **Option 1 WILL help**.
- IN PROGRESS: bracketing the exact early-boot margin (0 KB boots, 20 KB crashes; testing 10 KB…).
  This gives the shortfall = 18.5 KB − margin, i.e. how much Option 1/Option 2 must free.

### TEMP measurement code on branch (NOT for commit — revert before merge)
- `src/main.cpp`: a `SPAMMEAS` heap-probe printf after "Serial started", and a `#ifdef BALLAST_BYTES`
  static ballast buffer + touch in setup(). Built with `-DBALLAST_BYTES=N`. Remove both before merge.

## NEXT STEPS
1. Finish margin bracketing → exact shortfall KB.
2. Test 3: implement Option 1 for real (convert ProtoPirate loadStack_ 12KB + CC1101 workerStack 6KB,
   etc. to dynamic), rebuild WiFi-enabled, confirm BOOT + all radios still work (regression).
3. Size Option 2: can WiFi-buffer config (STATIC_RX_BUFFER_NUM=8 → lower) + BT reconfig reclaim the
   shortfall. Spike the lib build only if numbers justify.
4. Give user a data-backed Option 1 vs 2 recommendation.
5. Then: Flutter app UI (list editor + save/load + mode selector), once firmware foundation is done.
6. Then Karma PoC → Karma; Popup Packs (verified payloads + iPhone X); full OTA + regression pass.

## KEY RULES (standing)
- No guessing/assumptions; verify on real hardware; real data only. (User reinforced repeatedly.)
- Feasibility gate before building; test every function physically; fix firmware not signals.
- Commit locally, never publish without explicit word. Branch protects shipped code.
