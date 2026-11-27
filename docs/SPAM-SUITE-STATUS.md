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

## NEXT STEPS (for the resuming session — start here)
Margin bracketing is DONE (shortfall ~9–10 KB; data favors Option 1). Immediate next action:
1. **Test 3 — confirm Option 1 end-to-end.** On `feature/spam-suite`, convert ProtoPirate `loadStack_`
   (12 KB, > the whole shortfall) from a static xTaskCreateStatic buffer to dynamic `xTaskCreate`
   (read how it's created first; keep the same stack size). Build with `-DSPAM_ENABLE_WIFI=1`, flash
   COM22, confirm it BOOTS. Then REGRESSION: ProtoPirate decode, CC1101 record/replay, TPMS, nRF,
   BLE app link — all still work. Also test runtime-peak (ProtoPirate decode WHILE WiFi spam running).
2. If Test 3 passes → Option 1 is the answer; wire WiFi back on by default (or keep the flag + flip it),
   verify BLE+WiFi+simultaneous broadcast end-to-end over the real firmware.
3. If Test 3 shows runtime-peak OOM → reconsider Option 2 (WiFi static-buffer reduction via lib build).
4. Then: Flutter app UI (list editor + save/load lists + WiFi/BLE/both selector), once fw foundation done.
5. Then Karma PoC → Karma; Popup Packs (verified payloads + iPhone X); full OTA + regression pass.

**This doc is the live handoff channel — keep it updated at every milestone** (user's instruction).
Resume by reading this doc + the `sleazycrow-ble-spam.md` / `sleazycrow-wifi-ssid-spam.md` memory files.

## KEY RULES (standing)
- No guessing/assumptions; verify on real hardware; real data only. (User reinforced repeatedly.)
- Feasibility gate before building; test every function physically; fix firmware not signals.
- Commit locally, never publish without explicit word. Branch protects shipped code.
