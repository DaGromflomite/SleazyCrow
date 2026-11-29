# BLE Pop-up Spam Suite

The **active** pairing-popup flood suite (distinct from the passive user-list name/SSID
broadcast in `SpamModule`). It broadcasts crafted BLE advertisements that trigger pairing /
setup pop-ups on nearby devices. BLE-only, so it coexists with the companion-app link and is
fully app start/stopped.

> **Authorized use only.** This is a security-research / pen-test capability. Use it only on
> devices you own or are explicitly authorized to test. The app surfaces the same caution.

## Attacks

| Selector | Name | Platform | What it sends |
|---|---|---|---|
| `0x01` | **Sour Apple** | iOS / macOS | Apple Continuity — alternates proximity-pair (AirPods/Beats battery popups, 19 models) and nearby-action (Setup New iPhone, Transfer Number, HomePod/AppleTV prompts, 12 actions) |
| `0x02` | **Bad Apple** | iOS 17 | the malformed nearby-action + nearby-info crash advertisement (≤ iOS 17.1) |
| `0x03` | **Fast Pair** | Android | Google Fast Pair service `0xFE2C` + 24-bit model id (Bose/JBL/Pixel Buds + a debug popup) |
| `0x04` | **Swift Pair** | Windows | Microsoft `0x0006` beacon "new device" popup |
| `0x05` | **Samsung** | Galaxy | EasySetup `0x0075` — round-robins 20 Buds + 30 Watch models |
| `0x06` | **Kitchen Sink** | all | round-robins every protocol above |
| `0x07` | **Fast Pair stealth** | Android | the anti-spoofing bypass — a small **fixed** cast of stable identities (fixed addr + genuine registered model each), jittered dwell. `macHold` = device count. Bursts then plateaus at Google's ~10/min per-model ceiling. |
| `0x08` | **Crash-hunt fuzzer** | iOS | deterministic malformed-Continuity fuzzer; each packet echoed over serial for replay. `appleVariant` = strategy. |
| `0x09` | **Fast Pair rolling-identity** | Android | the stealth bypass **sustained** — same stable-identity airing as `0x07`, but the small cast (≤4, under the clamp) is continuously refreshed from a large genuine-model pool so it never goes stale on the per-model cooldown. `macHold` = cast size, `dwellSec` = identity lifetime, `cooldownSec` = re-show window. |

## Rolling-identity mode (`0x09`) — sustaining the flood

The fixed-cast stealth mode (`0x07`) is the proven bypass, but it **bursts and dies**: once each
of its N models has fired its half-sheet, every model is on Google's per-model re-show cooldown
(~30–45 s) and the rate collapses to that cache's ~10/min ceiling. You can't escape by loading
more models — the **distinct-model clamp sits between 4 and 5** (≤4 stays clean; 5 re-trips
`detected spoofing`). Enough models to outrun the cooldown is too many to stay under the clamp.

`0x09` lives in the gap between those two limits, which run on **different clocks**:

- The clamp keys on how many distinct models are on stage **at once / recently** → keep the cast
  **small (≤4)**.
- The cooldown keys on **each model's own** last appearance → so a model the phone hasn't seen
  lately is still a fresh popup.

So the mode keeps ≤4 stable identities on air (each aired byte-for-byte like `0x07`: one fixed
random-static address + one genuine registered model + jittered dwell + ±25 % cadence jitter), and
the moment an identity has dwelled long enough to have fired, it **retires** — a brand-new fixed
address + a fresh genuine model (drawn at random from the ~44-model pool, excluding anything seen
within `cooldownSec`) takes its slot. Fresh faces arrive faster than any model's cooldown expires,
so the phone perceives "a few real earbuds nearby, and new ones keep showing up" — no churn, no
clamp trip, and no plateau. Initial cast lifetimes are staggered so retirements don't bunch up.

**Tuning** (via `0x7A`, 0 = leave unchanged): `macHold` cast size (default **3**, keep ≤4),
`dwellSec` identity lifetime (default **4 s** — the measured best), `cooldownSec` per-model re-show
window (default **45 s**), `intervalMs` per-ad cadence. The genuine pool starts with the five
proven-genuine `FASTPAIR_REAL` models plus ~39 high-entropy premium registered ids from the public
Fast Pair device list; any entry that never fires in scanner-verified testing is a dud to prune.

## Protocol byte layouts (as implemented)

- **Apple Continuity**: `len · 0xFF · 4C 00 · type · contLen · …`
  - Proximity-pair (`type 0x07`, 31 B): prefix · model(BE) · 0x55 · battery · charge/case · lid · color·0 · 16 random. Prefix 0x01 (paired → battery widget), 0x05 (AirTag).
  - Nearby-action (`type 0x0F`, 11 B): flags · action · 3 random auth. Flag 0xC0 (0x40 glitch for Setup-New-iPhone).
  - Crash (17 B): nearby-action header + `00 00` + nearby-info (`0x10`) trailer.
- **Fast Pair** (14 B): `03 03 2C FE · 06 16 2C FE · <model 24-bit BE> · 02 0A <txpwr>`.
- **Swift Pair** (7 + name): `len · FF · 06 00 · 03 · 00 · 80 · <utf8 name>`.
- **Samsung Buds** (31 B) / **Watch** (15 B): company `0x0075`, model bytes patched into a fixed template.

## Improvements over the stock port

The payload templates are faithful ports, but effectiveness is tuned beyond the reference
Flipper/ESP32 implementations:

1. **Max TX power** — advertising power is set to the ESP32 maximum `ESP_PWR_LVL_P9` (+9 dBm)
   via `NimBLEDevice::setPower(…, ESP_BLE_PWR_TYPE_ADV)`. The stock ports leave default power;
   only the ADV power type is touched, so the app connection link is unaffected. → more range,
   more devices reached.
2. **2× new-device rate** — a fresh random NRPA address is assigned per advertisement and the
   loop cadence is 20 ms (~50 fresh-MAC advertisements/sec, double the stock ~40 ms). Each new
   MAC is a potential new pop-up, so this directly increases pop-up volume.
3. **Round-robin coverage** — every model / action / Fast-Pair id / Samsung model is cycled
   deterministically instead of random-with-repeats, so a target is guaranteed to see *all*
   device types (and Apple alternates battery-popup ↔ setup-prompt) rather than luck of the draw.
4. **Spec-clean 100 ms interval** set explicitly in the adv params so the first burst fires
   immediately on all three primary channels after each fresh-MAC start.

Hardware ceiling: the ESP32-PICO-D4 is BT 4.2 (no BLE 5 extended advertising / coded-PHY
long range), so those are not available on this board.

## Command protocol

App → firmware (`BleSpamCommands`):
- `0x77` START `[attack:1]`
- `0x78` STOP
- `0x79` STATUS

Firmware → app (`NotificationType::SpamEvent`):
- `0xDB` `[running:1][attack:1][packets:4 LE]`
- `MSG_COMMAND_SUCCESS` / `MSG_COMMAND_ERROR[code]` acks

## Credits & licensing

Payload byte templates and model/action tables ported from open-source references:
- **fl-BLE_SPAM** (GPL-3.0) — @Willy-JL, @Spooks4576, @ECTO-1A (continuity, fastpair, swiftpair)
- **furiousMAC/continuity** — Apple Continuity message structure & nearby-action IDs
- **ECTO-1A/AppleJuice** — proximity-pair model IDs
- **Xtreme-Apps `easysetup.c`** — Samsung EasySetup Buds/Watch templates (research by @Spooks4576)

Because the Apple/Fast Pair/Swift Pair templates derive from GPL-3.0 code, this module and its
distribution are subject to GPL-3.0 copyleft; credit the upstream authors in release notes.

## Status

Firmware + app built. Pending: on-air frame verification (PC BLE scan) and real-device popup
confirmation (iPhone / Android / Windows / Galaxy). See [SPAM-SUITE-STATUS.md](SPAM-SUITE-STATUS.md).
