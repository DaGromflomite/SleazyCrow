# Spam Suite — Build Status & Handoff (Message Broadcast / Karma / Popup Packs)

**Durable record — last updated 2026-11-27.** Branch: `feature/spam-suite` (off `dev` @ c6da10e).
`dev`/`main` are FROZEN at the shipped firmware (v2.3.5-beta). Commit locally only; do NOT publish
without the user's explicit word. Test Crow = **COM22** (ESP32-PICO-D4 v1.1), dedicated/sacrificial.
User's other Crow stays on the last release as reference. No ship rush; full OTA + regression of
EVERYTHING before shipping.

## CURRENT STATE (2026-11-27) — Message Broadcast B+A IMPLEMENTED; WiFi ends with a CLEAN REBOOT
WiFi SSID broadcast is implemented as a **timed standalone session** (user's spec: timed-only, max
1 hour, BUTTON1 early-stop). Design settled + proven on COM22:
- **WiFi mode drops BLE by necessity** (frees ~38 KB internal for the WiFi driver — they can't coexist
  in this firmware). Raw netif-free `esp_wifi_init` (no Arduino WiFi class — avoids an ~18 KB netif
  leak). Beacons via `esp_wifi_80211_tx`, rotating BSSID, from a dedicated `spam_wifi` task.
- **SESSION END = CLEAN CONTROLLED REBOOT (`esp_restart`), not an in-place restore.** WHY: re-initing
  NimBLE in place after `esp_wifi_deinit` reliably trips the ESP32 **interrupt watchdog** (TG1 → reset
  `rst:0x8 TG1WDT_SYS_RESET`) from the task context — interrupts stay masked too long inside the IDF/
  NimBLE teardown, and that watchdog CANNOT be fed or disabled at runtime on the precompiled Arduino
  libs (`disableCore1WDT` is the *task* WDT, doesn't help). The 0x09 probe surviving an in-place restore
  was marginal/luck, NOT reliable; every integrated session (even 3 s) rebooted via watchdog. So on
  timer / BUTTON1 (GPIO34) / serial STOP the session does `esp_restart()` → fresh boot (`rst:0xc
  SW_CPU_RESET`), NimBLE advertises, app reconnects (~2-3 s). To the app it's the same disconnect→
  reconnect; the broadcast has already finished so nothing in-flight is lost. **This is a UX change from
  "seamless": WiFi broadcast ends with a clean ~2-3 s reboot. Flagged for the user.**
- **Simultaneous BLE+WiFi dropped — infeasible (measured).** **BLE-only broadcast unchanged** (keeps
  app link, app-controlled stop).
- **RECONNECT CAMPAIGN — 30/30 PERFECT (2026-11-28, unattended, elevated self-healing harness).** 6 sweeps
  × 1/5/10/30/60 min = 30 stages via real 0x74 WiFi path + real BLE reconnect each stage. **30/30 ok, 30/30
  reconnect — ALL single-attempt, 0 wedges, all clean reboots, no panics.** Reconnect avg 5.9 s (min 2.0,
  max 10.4); 60-min stages 2.1–7.3 s even after a full hour. Proof phase with an INJECTED USB drop
  auto-recovered. Drop→clean-reboot→reconnect is proven rock-solid. Harness: `scratchpad/reliability_supervisor.py`
  (+`stage_worker.py`, `START_CROW_TEST_ADMIN.cmd`): subprocess-per-stage, wall-clock watchdog, heartbeat,
  auto CH340 re-enumeration on USB wedge. Root cause of the earlier ~7 h silent hang: USB selective-suspend
  dropped the CH340 mid-broadcast and wedged pyserial — now disabled (admin, persistent).
- **SSID/name cap STAYS at 32.** Raising `MAX_ENTRIES` to 255 → CONFIRMED boot-OOM on hardware
  (`assert failed: vApplicationGetTimerTaskMemory port_common.c:97`, timer-task stack malloc NULL): +7.3 KB
  static BSS exhausts internal DRAM at boot. Reverted to 32 (known-good, matches the 30/30 firmware). Bigger
  cap requires **lazy heap allocation** (alloc list on spam start, not static) — deferred as the clean next step.
- **RELIABILITY — FULL SOAK SWEEP PASSED (2026-11-27, unattended, real 0x74 path + real BLE reconnect):**
  BLE drop→reconnect 25/25 (heap flat, zero leak). Timed WiFi-broadcast soak at every planned interval,
  abort-on-first-failure, ntfy per stage — **1/5/10/30/60 min ALL PASS, 5/5**:
  | stage | peak beacons | clean_reset | bad_reset | reconnect | heap0→heap1 | in-session heap floor |
  |-------|-------------|-------------|-----------|-----------|-------------|-----------------------|
  | 1 min | 2,975       | True        | None      | OK        | 19052→19052 | 7500 |
  | 5 min | 28,044      | True        | None      | OK        | 19052→19052 | 7500 |
  | 10 min| 59,369      | True        | None      | OK        | 19052→19200 | 7492 |
  | 30 min| 178,434     | True        | None      | OK        | 19056→19052 | 7148 |
  | 60 min| 357,036     | True        | None      | OK        | 19052→19200 | 7492 |
  In-session heap floor is **steady across the full hour (~7.5KB, no downward trend) = no slow leak during
  broadcast**; post-session heap returns to baseline. Every session ended with a CLEAN `rst:0xc
  SW_CPU_RESET` (no TG1WDT/panic) and a real BLE central reconnected.
  NOTE: the 25/25 "seamless" claim was wrong — those were clean-enough reconnects that MASKED a reboot
  (a reboot also re-advertises). The soak (checking beacons-after + reset reason) is what caught it.
  Lesson: a reconnect test alone can't tell restore from reboot.
- Code (uncommitted on branch): `SpamModule.{h,cpp}` (WiFi session + esp_restart end), `SpamCommands.h`
  (0x74 `[mode][channel][durationSec:2LE][count]...`), `BleAdapter.cpp` (begin() frees old callbacks —
  now only used at boot, harmless), `ProtoPirateModule.{h,cpp}` (Option-1 dynamic load stack).
  **Temp `0x08` heap probe REVERTED from `main.cpp` (2026-11-27); COM22 reflashed with the clean build
  (WiFi-enabled, matches source) and smoke-tested: ping OK, 0x08 gone, WiFi session → clean rst:0xc,
  responsive after.** Source and the flashed binary now match.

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
- **Ballast test (COMPLETE)**: static-BSS ballast in the BLE-only build — 0 KB boots, 5 KB boots,
  8 KB boots, 10 KB CRASHES (FreeRTOS timer task OOM), 20 KB CRASHES (esp_timer OOM). So the crash IS
  generic-static-footprint-sensitive (not WiFi-specific), and the **early-boot margin = 8–10 KB**.
- **SHORTFALL = WiFi's 18.5 KB − ~9 KB margin ≈ 9–10 KB.** That is how much static must be freed (Opt 1)
  or reclaimed (Opt 2) to make the WiFi build boot.
- Largest contiguous internal block at setup = ~108 KB (plenty) — confirms it's an early-boot pool
  timing issue, not total exhaustion.

### DATA-BACKED RECOMMENDATION (updated by the measurements — note this SHIFTED)
The user leaned Option 2, but the numbers changed the picture, so flagging honestly:
- **Shortfall is small (~9–10 KB).** Option 1 covers it trivially: converting just ProtoPirate
  `loadStack_` (12 KB) from static to dynamic frees more than the whole shortfall; the big static
  stacks total ~26 KB, far more than needed.
- **Option 2's premise is weaker than I'd implied.** The statically-reserved BT memory is only ~7.4 KB
  (measured: `_bt_data` 4.4 KB + `_bt_controller_bss` 2.9 KB) and sits in SRAM2 — it may not even be
  the region that helps, and ~7 KB alone is LESS than the ~9–10 KB shortfall. Option 2's real lever is
  shrinking WiFi's own static buffers (STATIC_RX_BUFFER_NUM=8), which needs a full lib rebuild (no
  `custom_sdkconfig` for Arduino here) — large effort for what Option 1 does cheaply.
- **So the data now favors Option 1.** Caveat (not yet proven): must confirm with **Test 3** — actually
  convert the stack(s) to dynamic, rebuild WiFi-enabled, verify it BOOTS and all radios still work
  (regression), and check the runtime-peak case (ProtoPirate decode WHILE WiFi spam) doesn't OOM.
- NOT a final verdict until Test 3 passes. If Test 3 shows runtime-peak OOM, revisit Option 2.

### TEMP measurement code — REVERTED 2026-11-26
The `SPAMMEAS` heap probe and `BALLAST_BYTES` ballast were reverted (`git checkout -- src/main.cpp`).
Working tree is clean; `src/main.cpp` is back to the committed state (spam integration only). Findings
above are preserved. The Crow (COM22) was reflashed with the clean BLE-only firmware (known-good).

## TEST 3 RESULTS (2026-11-26) — Option 1 fixes BOOT but WiFi can't start at RUNTIME
Implemented Option 1: ProtoPirate `loadStack_` (12 KB) + `loadTcb_` converted from static
`xTaskCreateStaticPinnedToCore` to dynamic `xTaskCreatePinnedToCore` (same 12 KB stack, now heap,
reserved only while a load runs; task self-deletes, `loadBusy_` guards re-entry). Files:
`ProtoPirateModule.{h,cpp}` (uncommitted on branch). Built `-DSPAM_ENABLE_WIFI=1`, flashed COM22.

**What PASSED:**
- **Boot OOM FIXED.** Static RAM 121,860 → **109,220 B** (the ~12 KB came back). WiFi-enabled full
  firmware **BOOTS clean**, no `esp_timer` OOM, no boot-loop (repeated reset captures). ✅
- Serial alive (ping 0x01→0xF2), spam command path works over serial on the WiFi build.
- **BLE-only broadcast works**: `bleCycles` climbs ~15/s (0→19→33→48→63 over 4 s), STOP returns run=0. ✅

**What FAILED (the blocker, reproduced + measured, NOT a guess):**
- **WiFi broadcast does NOT transmit.** WiFi-only and BOTH modes: `running=1` but `wifiBeacons`
  stays **0**. In BOTH mode `bleCycles` is also 0 (WiFi bring-up disrupts BLE adv too).
- Serial (ESP_LOGE) shows the cause: `wifi:create wifi task: failed to create queue` +
  `wifi_init: Failed to deinit Wi-Fi driver (0x3001 = ESP_ERR_WIFI_NOT_INIT)`. **Runtime OOM** —
  the WiFi driver can't allocate its task queue. `wifiBringUp()` swallowed the failure (no return
  checks), so it falsely reported running=1.
- **MEASURED heap at WiFi bring-up (Serial.printf probe, reverted):** free INTERNAL (DMA-capable)
  DRAM = **15,584 B**, largest internal block = **13,812 B**. `WiFi.mode(AP)` grabbed ~12.7 KB then
  failed; left internal_free=2,892 B. **Default WiFi needs ~30–50 KB internal → shortfall is tens
  of KB, a RUNTIME constraint, not the ~10 KB boot one.** Device survives (ping F2 before+after).
- DIAGNOSTIC NOTE: precompiled libs gate `CONFIG_LOG_DEFAULT_LEVEL` at ERROR, so firmware
  `ESP_LOGW`/`ESP_LOGI` are compiled out (only `ESP_LOGE` prints). Use `Serial.printf` for probes.

### NimBLE-TEARDOWN FEASIBILITY PROBE (2026-11-26) — Direction B PROVEN on hardware
Temp raw serial cmd 0x09 (reverted): measure internal DRAM → `NimBLEDevice::deinit(true)` → remeasure
→ `WiFi.mode(AP)`+`softAP` → one raw `esp_wifi_80211_tx` beacon. Result on COM22:
```
TD pre:         internal=15,640  largest=13,812   (BLE up — WiFi can't fit)
TD post-BLEoff: internal=54,248  largest=22,516   (NimBLE teardown freed ~38.6 KB internal)
TD wifi.mode=1  softAP=1         internal=2,192   (WiFi came UP — default config ate ~52 KB)
TD beacon tx=0x0 (ESP_OK)                          (beacon actually TRANSMITTED)
```
**CONCLUSIONS (hardware-proven, not guesses):**
- **WiFi broadcast IS achievable by tearing down NimBLE first.** Freeing BLE's ~38.6 KB internal lets
  WiFi init and TX a real beacon. This DROPS the app BLE link while broadcasting (matches the original
  single-radio "run standalone" design note).
- **Simultaneous BLE+WiFi is NOT feasible** in this firmware: default WiFi needs ~52 KB internal; only
  ~15.5 KB is free with BLE resident. The PoC's "both radios at once" novelty does NOT survive the full
  firmware. → Remove simultaneous (BOTH) mode from scope, or gate it off.
- **Default WiFi leaves only 2,192 B internal** — LESS than the 4 KB the beacon `wifiTask` stack needs,
  so Direction B needs **lean WiFi init (Direction A) too**, or the beacon must run off an existing task.
  Clean answer = **B + A combined**.

### BLE-RESTORE CYCLE — FULLY PROVEN ON HARDWARE (2026-11-26, real BLE central)
Front-loaded the riskiest piece (does BLE come back after WiFi?). Temp cmd 0x09 (reverted) ran the
WHOLE cycle; a PC BLE central (bleak) was connected throughout to prove real reconnect.
- **First attempt FAILED** with Arduino `WiFi.mode(AP)/softAP`: after `WiFi.mode(WIFI_OFF)` only
  ~35.6 KB internal came back (not 54 KB) — the Arduino WiFi stack leaks ~18 KB of `esp_netif`/event-
  loop/LWIP that `WIFI_OFF` doesn't free → BLE re-init OOMed → `bleAdapter.begin()` HUNG (device
  needed a reset). `esp_wifi_stop/deinit` returned 0x3001 (already deinited), confirming the leak is
  netif/LWIP, not the driver.
- **FIX = RAW, netif-free WiFi** (bypass the Arduino `WiFi` class entirely): `esp_wifi_init(
  WIFI_INIT_CONFIG_DEFAULT())` + `esp_wifi_set_mode(AP)` + minimal `wifi_config_t` AP + `esp_wifi_start`
  + `esp_wifi_set_channel`; TX beacons with `esp_wifi_80211_tx`; teardown `esp_wifi_stop`+`esp_wifi_deinit`.
  We only need 802.11 beacon injection, NOT an IP stack, so skipping netif removes the leak AND lowers
  footprint. MEASURED full cycle:
  ```
  BLE up        internal=14,756
  BLE-off       internal=53,396   (freed ~38.6 KB)
  WiFi-up       init/mode/cfg/start all 0x0   internal=12,912   (raw WiFi ~41 KB, vs Arduino ~52 KB)
  beacons       sent=100 fail=0
  wifi_deinit=0 internal=53,444   (FULLY reclaimed — no leak)
  BLE-restored  internal=14,800   (bleAdapter.begin() OK; back to baseline)
  ```
- **REAL BLE CENTRAL RECONNECT CONFIRMED (bleak on the PC):** connected to `SleazyCrow`
  (F4:2D:C9:34:66:6A) → triggered cycle → **link DROPPED** when WiFi took over → after broadcast,
  **re-found + RECONNECTED: True**. Device alive (ping F2). So the BLE↔WiFi handoff works seamlessly,
  **no reboot fallback needed.** ✅✅
- Harmless: `wifi:failed to post WiFi event=NN ret=259` (AP events with no netif handler) — beacons
  still TX fine; suppress later with a no-op event handler or ignore.
- Production TODO (not blockers): `begin()` `new`s serverCallbacks/characteristicCallbacks each call —
  delete-old or guard before re-entry to avoid a per-cycle leak; repeated-cycle stress test (many
  WiFi broadcasts back-to-back) to confirm no cumulative leak.

### REFRAMED PATH FORWARD — Option 1 alone is INSUFFICIENT; the answer is B (+A), NOW PROVEN
The boot-OOM work was correct but the real wall is runtime internal-DRAM: only ~15.5 KB free with
NimBLE + all modules resident. (Matches the "heap-under-load" watch item in prelaunch QA.) The
minimal combospam PoC had ~132 KB free because it lacked the full firmware's modules/buffers.
Directions (B now proven; the user's call on shape — simultaneous mode is the casualty):
- **A. Lean WiFi init** — bypass Arduino `WiFi.mode()`, call `esp_wifi_init()` with a trimmed
  `wifi_init_config_t` (static RX buffers, 1 TX buffer, no AMPDU, smaller mgmt pool). Runtime
  config, NO lib rebuild. Risk: even lean WiFi may exceed ~15 KB free.
- **B. Tear down NimBLE for WiFi mode** — WiFi-only broadcast deinits the BLE stack first to free
  its internal DRAM, broadcasts, then restores BLE (drops the app link while broadcasting — matches
  the original single-radio "run standalone" design note). Likely makes WiFi-only feasible;
  **simultaneous BLE+WiFi probably NOT feasible in this budget** (revise that goal). Need to measure
  how much internal DRAM NimBLE teardown frees (next experiment).
- **C. Option 2** — full `esp32-arduino-lib-builder` rebuild with trimmed WiFi static buffers / BT
  Classic mem release. Heaviest; re-validate everything.
- **D. Ship BLE-only broadcast now**, treat WiFi SSID broadcast as a later/maybe. BLE works today.

## NEXT STEPS (for the resuming session — start here)
B+A is PROVEN end-to-end (teardown → netif-free WiFi broadcast → BLE restore → real central reconnect).
Core feasibility risk is RETIRED. Remaining = integrate it into `SpamModule` + full regression.
1. **Implement B+A in `SpamModule`** — replace the Arduino `WiFi.mode/softAP` path (which leaks ~18 KB
   and breaks restore) with the RAW netif-free sequence proven in cmd 0x09: WiFi START (mode has WiFi) →
   `NimBLEDevice::deinit(true)` → `esp_wifi_init(DEFAULT)`+set_mode(AP)+min AP cfg+start+set_channel →
   beacon loop (`esp_wifi_80211_tx`) → STOP (or timer/button) → `esp_wifi_stop`+`esp_wifi_deinit` →
   `bleAdapter.begin()`. Remove the BOTH (simultaneous) mode — infeasible. Fix `begin()` callbacks leak
   (delete-old/guard) + add a no-op WiFi event handler to silence the harmless post-event errors.
   WiFi STOP mechanism = USER DECISION (timed / button / both) — the app can't stop it (link is down).
   Verify on COM22: `wifiBeacons` climbs, BLE restores after STOP, app reconnects; back-to-back cycles.
2. Visibility (needs user + phone): SSIDs appear in a phone's WiFi list (adb `cmd wifi
   set-scan-throttle-enabled false`), BLE names on a scanner. Re-confirm on the real firmware.
3. Regression (bench, needs RF props + user): the ProtoPirate load-stack change must be re-proven on
   a REAL .sub — SD on COM22 is currently EMPTY (0 .sub files); user must drop real captures so the
   dynamic-stack load/decode path is tested with a real signal. Then full suite: TPMS, Sub-GHz
   record/replay, PP decode+forward, brute, RollJam, nRF spectrum/jammer, MouseJack.
4. Then: Flutter app UI (WiFi/BLE selector — drop BOTH); Karma PoC → Karma; Popup Packs; full OTA.

**COM22 currently runs the restore-test build** (source reverted; binary still has the temp 0x09 cmd).
Reflash a clean build before any further test.

**Note on the Option 1 change (uncommitted):** keep it — genuine improvement (fixes boot, frees
~12 KB) and needed by any WiFi direction. Stack DEPTH unchanged (still 12 KB), so the only new risk
is heap availability at load-task creation; still must be regression-tested with a real .sub.

**This doc is the live handoff channel — keep it updated at every milestone** (user's instruction).
Resume by reading this doc + the `sleazycrow-ble-spam.md` / `sleazycrow-wifi-ssid-spam.md` memory files.

## KEY RULES (standing)
- No guessing/assumptions; verify on real hardware; real data only. (User reinforced repeatedly.)
- Feasibility gate before building; test every function physically; fix firmware not signals.
- Commit locally, never publish without explicit word. Branch protects shipped code.

## 2026-12-01 — REAL-WORLD END-TO-END VERIFICATION (on hardware, independent scanners)
User report: "spoof and spam don't work — SSID and BLE pairings don't show; your tests were garbage."
Diagnosed and fixed on the bench Crow (COM22, ESP32-PICO-D4 v1.1, MAC f4:2d:c9:34:66:68).

ROOT CAUSE of "SSID doesn't show": WiFi was **compiled out** of the shipped build. `SPAM_ENABLE_WIFI`
defaulted to 0 and the prebuilt `firmware.bin` had NO WiFi code at all (esp_wifi_*/ieee80211/beacon
absent — verified by binary scan). Fix: `-DSPAM_ENABLE_WIFI=1` in platformio.ini + refreshed prebuilt
(commit 526d3cb). WiFi-enabled full firmware now boots clean (static RAM ~106 KB; ProtoPirate dynamic
load-stack keeps it under the early-boot margin).

VERIFIED (not beacon-counter theatre this time — independent receivers):
- **BLE control connect**: 10/10 connect+GATT-discover cycles from an independent PC BLE central (bleak).
- **BLE popup adverts ON AIR** (PC BLE radio, separate hardware): Fast Pair (svc fe2c), Apple (mfg 0x004C),
  Samsung (mfg 0x0075) — all present with rotating MACs, packet counters climbing.
- **WiFi SSID spam VISIBLE on a real phone**: Pixel 8 Pro `cmd wifi list-scan-results` SEES all broadcast
  SSIDs on ch6 at ~-47 dBm with rotating BSSIDs. (Device wifiBeacons also climbs ~120/s.)

LESSON / CORRECTION to earlier claims: the prior "30/30" and soak "PASS" rows measured the **transmitted**
beacon counter + BLE reconnect — they NEVER confirmed a scanner actually LISTS the SSID. That was the hole
the user hit. `netsh wlan show networks` on the PC is NOT a valid check while the PC's WiFi is associated
(it won't scan ch6 off-channel) — it showed 0 even though the phone saw all 3. Always verify spam with a
SEPARATE receiving device (phone WiFi scan / second radio), never only the TX counter.

FOLLOW-UPS (not yet fixed):
1. **Name leak in spoofed BLE adverts**: Fast Pair / Apple / Samsung adverts carry the real GATT name
   "SleazyCrow" in scan-response. Doesn't block the popup (keyed on svc/mfg data) but is an OPSEC/detection
   defect. Fix: suppress the device name while BleSpamModule advertising is active.
2. **App launch over adb**: this Pixel's shell can't resolve/launch ANY third-party activity (Magisk too) —
   package-visibility limit, not an app bug. App→Crow live-write test needs a human tap; command builders
   verified byte-identical to the validated 0x74/0x77 frames.

## 2026-12-01 (cont.) — TWO MORE REAL REGRESSIONS FIXED (connection + name spoof)
User: "you broke the apk<->phone connection path" + "all spoofing must actually SHOW ids —
who gives a fuck if it's transmitting and no one can see it." Both reproduced and fixed on
real hardware; verified by a real scanner SEEING the ids (not TX counters).

1) **App can't reconnect after a spam session** (commit 1590c8d). The spoof advertises via raw
   ble_gap_adv_set_data(), leaving NimBLE's m_advDataSet=true; on stop, adv->start() SKIPS the
   field rebuild, so the control advert (service 6e400001 + name) never comes back and the app —
   which discovers by that service UUID — can't find the Crow until a power cycle. Fix:
   setScanResponse(true) before start() in BleSpamModule::stop() + SpamModule::bleAdvRestore()
   (forces m_advDataSet=false -> rebuild). VERIFIED (PC BT, app's exact 6e400001 filter): findable
   idle, 0 during spam, FINDABLE AGAIN after stop (was 0 before). Plus 5/5 connect+handshake, MTU 512.

2) **BLE name spoof aired NOTHING** (commit 38fb1f1). rotateBleMac() built an NRPA (top bits 00);
   ble_hs_id_set_rnd() only accepts a STATIC random addr (top bits 11) and returns EINVAL otherwise,
   so ble_gap_adv_start failed every cycle (bleCycles=0) and no name was ever visible. Fix: v[5] |= 0xC0.
   VERIFIED (PC BT active scan): all 3 names visible; bleCycles climbs.

SUITE VISIBILITY — all verified on REAL radios (current firmware, every fix in):
- BLE names: 3/3 visible (PC BT, active scan).
- WiFi SSIDs: 3/3 visible (Pixel 8 Pro `cmd wifi list-scan-results`, ch6).
- Fast Pair: visible, 18 distinct MACs (PC BT active — NOTE: passive WinRT scan under-samples
  rotating-MAC adverts, use ACTIVE scan or it falsely reads 0). Apple + Samsung: visible.
- Reconnect-after-spam: app-findable restored.

STILL OPEN (needs the human — ntfy'd): confirm the PHONE APP itself connects + drives a spoof
end-to-end. adb cannot launch third-party apps on this Pixel (package-visibility limit, Magisk
control also fails), so this one step needs a tap. All firmware behind it is proven on real radios.
Also still open: BLE spoof name-leak (SleazyCrow name in popup scan-resp; OPSEC, non-blocking).
