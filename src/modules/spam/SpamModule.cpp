/**
 * @file SpamModule.cpp
 * @brief Implementation of Message Broadcast (BLE name + WiFi SSID).
 *
 * BLE name spam runs alongside the companion-app BLE link (non-connectable rotating
 * NRPA advertising). WiFi SSID spam CANNOT coexist: linking + running the WiFi driver
 * needs ~40 KB of internal DRAM the full firmware does not have free while NimBLE is
 * resident. So a WiFi broadcast is a TIMED standalone session that tears NimBLE down
 * (freeing ~38 KB), brings WiFi up RAW (netif-free — we only need 802.11 beacon
 * injection, not an IP stack, which also avoids the ~18 KB netif/LWIP leak that hangs
 * the restore), broadcasts, then on timeout / BUTTON1 / STOP tears WiFi down and
 * restores NimBLE so the app reconnects. Proven end-to-end on COM22 (ESP32-PICO-D4),
 * including a real BLE central reconnecting after the session. See docs/SPAM-SUITE-STATUS.md.
 */
#include "SpamModule.h"
#include <NimBLEDevice.h>
#include <esp_random.h>
#if SPAM_ENABLE_WIFI
#include <esp_wifi.h>
#include <esp_event.h>           // esp_event_loop_create_default() — WiFi driver posts to it
#include <esp_system.h>          // esp_restart() — clean session-end reboot
#include "config.h"              // BUTTON1 (GPIO34, active LOW) for the early-stop press
#endif
#include "esp_log.h"

// ble_hs_id_set_rnd lives in host/ble_hs_id.h, not exposed to our include path.
extern "C" int ble_hs_id_set_rnd(const uint8_t *rnd_addr);
// Clear the scan-response payload so our scannable (ADV_SCAN_IND) name adverts don't also
// answer active scans with the device's "SleazyCrow" Complete Local Name (BT-pollution fix).
extern "C" int ble_gap_adv_rsp_set_data(const uint8_t *data, int data_len);

static const char* TAG = "Spam";

// ── state ───────────────────────────────────────────────────────────────────
static char            s_list[SpamModule::MAX_ENTRIES][SpamModule::MAX_LEN + 1] = {};
static uint8_t         s_count       = 0;
static volatile bool   s_running     = false;
static volatile uint8_t s_mode       = 0;
static uint8_t         s_channel     = 1;
static TaskHandle_t    s_bleTask     = nullptr;
static TaskHandle_t    s_wifiTask    = nullptr;
static volatile uint32_t s_bleCycles = 0;
static volatile uint32_t s_wifiBeacons = 0;
static volatile uint32_t s_wifiDeadlineMs = 0;   // millis() deadline for the WiFi session

// ── list management ──────────────────────────────────────────────────────────
void SpamModule::clearList() { s_count = 0; }

bool SpamModule::addEntry(const char* s) {
    if (!s || !*s || s_count >= MAX_ENTRIES) return false;
    strncpy(s_list[s_count], s, MAX_LEN);
    s_list[s_count][MAX_LEN] = '\0';
    s_count++;
    return true;
}

uint8_t SpamModule::setList(const char entries[][MAX_LEN + 1], uint8_t count) {
    clearList();
    for (uint8_t i = 0; i < count && i < MAX_ENTRIES; i++) addEntry(entries[i]);
    return s_count;
}

uint8_t  SpamModule::listCount()   { return s_count; }
bool     SpamModule::isRunning()   { return s_running; }
uint8_t  SpamModule::mode()        { return s_mode; }
uint32_t SpamModule::bleCycles()   { return s_bleCycles; }
uint32_t SpamModule::wifiBeacons() { return s_wifiBeacons; }
uint16_t SpamModule::wifiSecondsLeft() {
#if SPAM_ENABLE_WIFI
    if (!s_running || !(s_mode & MODE_WIFI)) return 0;
    int32_t rem = (int32_t)(s_wifiDeadlineMs - millis());
    if (rem <= 0) return 0;
    return (uint16_t)(rem / 1000);
#else
    return 0;
#endif
}

// ── BLE name spam (non-connectable, rotating NRPA) ───────────────────────────
static int buildNameAdv(uint8_t* buf, const char* name) {
    size_t nl = strlen(name);
    if (nl > 29) nl = 29;                      // 31-byte legacy adv minus AD header
    int n = 0;
    buf[n++] = (uint8_t)(nl + 1);
    buf[n++] = 0x09;                           // Complete Local Name
    memcpy(buf + n, name, nl); n += nl;
    return n;
}
void SpamModule::bleTask(void*) {
    uint8_t buf[31];
    int idx = 0;
    // BT-POLLUTION FIX (same as BleSpamModule): strip the "SleazyCrow" scan response so the
    // spoofed per-name MACs are nameless and don't flood the phone's cache as fake Crows. The
    // user's list name still airs in the ADV data (0x09); only the leaked device name is gone.
    ble_gap_adv_stop();
    ble_gap_adv_rsp_set_data(nullptr, 0);
    while (s_running && (s_mode & MODE_BLE)) {
        if (s_count == 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        uint8_t ni = (uint8_t)(idx % s_count); idx++;
        const char* name = s_list[ni];
        // STABLE per-name BLE address (same fix proven for WiFi SSIDs): keep ONE fixed
        // address per name so every scanner locks onto it and KEEPS it in the list,
        // instead of a flood of one-shot random MACs that scanners key by address and
        // age out (that churn dropped names, exactly like WiFi's 2/3 problem). Static
        // random addr => top two bits MUST be 11 (0xC0) or ble_hs_id_set_rnd rejects it.
        uint8_t v[6];
        uint32_t h = 2166136261u;
        for (const char* p = name; *p; ++p) { h ^= (uint8_t)*p; h *= 16777619u; }
        v[0]=(uint8_t)h; v[1]=(uint8_t)(h>>8); v[2]=(uint8_t)(h>>16);
        v[3]=(uint8_t)(h>>24); v[4]=ni; v[5]=0xC0 | ((uint8_t)(h>>3) & 0x3F);
        ble_gap_adv_stop();
        ble_hs_id_set_rnd(v);
        int len = buildNameAdv(buf, name);
        ble_gap_adv_set_data(buf, len);
        struct ble_gap_adv_params p; memset(&p, 0, sizeof(p));
        p.conn_mode = BLE_GAP_CONN_MODE_NON;
        p.disc_mode = BLE_GAP_DISC_MODE_GEN;
        if (ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, NULL, BLE_HS_FOREVER, &p, NULL, NULL) == 0)
            s_bleCycles++;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    s_bleTask = nullptr;
    vTaskDelete(nullptr);
}

// ── WiFi SSID spam (RAW netif-free AP-mode beacon injection, rotating BSSID) ──
#if SPAM_ENABLE_WIFI
static int buildBeacon(uint8_t* buf, const char* ssid, uint8_t ch, const uint8_t* bssid) {
    int n = 0;
    buf[n++] = 0x80; buf[n++] = 0x00; buf[n++] = 0x00; buf[n++] = 0x00;
    for (int i = 0; i < 6; i++) buf[n++] = 0xFF;          // DA broadcast
    memcpy(buf + n, bssid, 6); n += 6;                    // SA
    memcpy(buf + n, bssid, 6); n += 6;                    // BSSID
    buf[n++] = 0x00; buf[n++] = 0x00;                     // seq
    for (int i = 0; i < 8; i++) buf[n++] = 0x00;          // timestamp
    buf[n++] = 0x64; buf[n++] = 0x00;                     // beacon interval
    buf[n++] = 0x21; buf[n++] = 0x04;                     // capability
    size_t sl = strlen(ssid); if (sl > 32) sl = 32;
    buf[n++] = 0x00; buf[n++] = (uint8_t)sl;
    memcpy(buf + n, ssid, sl); n += sl;
    static const uint8_t rates[] = {0x01,0x08,0x82,0x84,0x8b,0x96,0x24,0x30,0x48,0x6c};
    memcpy(buf + n, rates, sizeof(rates)); n += sizeof(rates);
    buf[n++] = 0x03; buf[n++] = 0x01; buf[n++] = ch;
    return n;
}

// Bring WiFi up WITHOUT the Arduino WiFi class / esp_netif. We only inject beacons, so
// no IP stack is needed; skipping netif removes the ~18 KB leak and lowers the footprint.
static bool wifiRawUp(uint8_t ch) {
    // CRITICAL: the ESP32 WiFi driver posts ALL its internal events (AP_START, etc.) to
    // the DEFAULT esp_event loop. If that loop does not exist, every post fails with
    // ESP_ERR_INVALID_STATE (259) — the serial floods "wifi: failed to post WiFi event"
    // and the AP/beacon engine never advances to "started", so esp_wifi_80211_tx emits
    // NOTHING even though esp_wifi_start() returns OK. The NimBLE-first boot path never
    // creates this loop, so after the session's esp_restart() every subsequent WiFi
    // broadcast transmitted zero beacons (the "worked once then never again" wedge).
    // Create it here, idempotently: ESP_ERR_INVALID_STATE just means already created.
    // netif is deliberately NOT initialised — raw beacon TX needs the event loop, not an
    // IP stack (keeps the ~18 KB netif/LWIP leak out, per the comment above).
    esp_err_t le = esp_event_loop_create_default();
    if (le != ESP_OK && le != ESP_ERR_INVALID_STATE) return false;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    // DRAM is tight here (NimBLE was just torn down; internal/DMA-capable heap is
    // fragmented). The default RX buffer counts need more DMA-capable internal RAM than
    // is free, so esp_wifi_init() fails with "Expected to init N rx buffer, actual is M".
    // This is a BEACON-ONLY INJECTOR: it never receives, so the RX path can be minimal.
    // Shrink RX buffers to the floor and make TX dynamic so nothing large is reserved
    // statically. AMPDU/AMSDU are RX/aggregation features we don't use.
    cfg.static_rx_buf_num  = 4;    // default ~10: each is DMA-capable internal RAM
    cfg.dynamic_rx_buf_num = 8;    // default 32
    cfg.tx_buf_type        = 1;    // dynamic TX buffers (no static DMA reservation)
    cfg.dynamic_tx_buf_num = 8;
    cfg.ampdu_rx_enable    = 0;
    cfg.ampdu_tx_enable    = 0;
    cfg.amsdu_tx_enable    = 0;
    cfg.nvs_enable         = 0;    // we use WIFI_STORAGE_RAM; no NVS needed
    if (esp_wifi_init(&cfg) != ESP_OK) return false;
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    wifi_config_t apc; memset(&apc, 0, sizeof(apc));
    const char* apName = "crow-bcast";
    strncpy((char*)apc.ap.ssid, apName, sizeof(apc.ap.ssid) - 1);
    apc.ap.ssid_len      = (uint8_t)strlen(apName);
    apc.ap.channel       = ch;
    apc.ap.authmode      = WIFI_AUTH_OPEN;
    apc.ap.max_connection = 1;
    apc.ap.beacon_interval = 100;
    esp_wifi_set_mode(WIFI_MODE_AP);
    esp_wifi_set_config(WIFI_IF_AP, &apc);
    if (esp_wifi_start() != ESP_OK) { esp_wifi_deinit(); return false; }
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    return true;
}
// Full WiFi broadcast SESSION. Runs on its own task: drop BLE -> WiFi up -> beacon loop
// (until timer / BUTTON1 / STOP) -> WiFi down -> restore BLE. Self-deletes when done.
void SpamModule::wifiTask(void*) {
    // Let the START ack flush over BLE before we tear the link down.
    vTaskDelay(pdMS_TO_TICKS(250));
    NimBLEDevice::deinit(true);
    vTaskDelay(pdMS_TO_TICKS(150));

    bool wifiOk = wifiRawUp(s_channel);
    if (wifiOk) {
        uint8_t buf[160];
        // CHANNEL HOPPING (reverse-engineered from the WiFi Pineapple's PineAP:
        // PINEAPPLE_SSID_POOL_START is paired with PINEAPPLE_HOPPING_START). A victim's
        // radio sits on / scans whatever channel it favours; beaconing one fixed channel
        // (old behaviour) means anyone not on that channel never sees the SSIDs. We sweep
        // the whole SSID list on each non-overlapping 2.4 GHz channel in turn (1/6/11 — the
        // set phones dwell on), re-emitting per channel so the names show up regardless of
        // where the target is listening. The DS-param IE in each beacon is set to the
        // channel we're actually transmitting on (a mismatch makes scanners drop the frame).
        static const uint8_t HOP_CH[] = {1, 6, 11};
        uint8_t hop = 0;
        while (s_running && (int32_t)(s_wifiDeadlineMs - millis()) > 0) {
            // BUTTON1 (active LOW) early-stop, confirmed stable to reject noise.
            if (digitalRead(BUTTON1) == LOW) {
                vTaskDelay(pdMS_TO_TICKS(30));
                if (digitalRead(BUTTON1) == LOW) break;
            }
            if (s_count == 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
            uint8_t ch = HOP_CH[hop++ % (sizeof(HOP_CH))];
            esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
            for (uint8_t i = 0; i < s_count && s_running; i++) {
                // STABLE BSSID per SSID (reverse-engineered from PineAP's 100%-hit behaviour):
                // a real/Pineapple AP keeps ONE fixed BSSID and beacons it continuously, so
                // every scanner locks onto it and keeps it in the list. We were randomising the
                // BSSID on EVERY beacon — scanners key their table by BSSID and age out that
                // churn, so some SSIDs (esp. a consistent one) kept getting dropped (the 2/3
                // problem). Derive a deterministic, unique, locally-administered BSSID from the
                // SSID text (FNV-1a) + its index, so each name is a persistent AP.
                uint8_t bssid[6];
                uint32_t h = 2166136261u;                  // FNV-1a
                for (const char* p = s_list[i]; *p; ++p) { h ^= (uint8_t)*p; h *= 16777619u; }
                bssid[0] = 0x02;                           // locally administered, unicast
                bssid[1] = (uint8_t)(h);
                bssid[2] = (uint8_t)(h >> 8);
                bssid[3] = (uint8_t)(h >> 16);
                bssid[4] = (uint8_t)(h >> 24);
                bssid[5] = i;                              // guarantee uniqueness across the list
                int len = buildBeacon(buf, s_list[i], ch, bssid);
                if (esp_wifi_80211_tx(WIFI_IF_AP, buf, len, false) == ESP_OK) s_wifiBeacons++;
                vTaskDelay(pdMS_TO_TICKS(10));
                if ((int32_t)(s_wifiDeadlineMs - millis()) <= 0) break;
            }
        }
    }

    // End the session with a CLEAN controlled reboot. We do NOT call esp_wifi_stop/
    // deinit here: that teardown is itself what trips the interrupt watchdog (the
    // reset hit during AP-stop), and esp_restart() resets the WiFi peripheral anyway. Re-initializing NimBLE in place
    // (after esp_wifi_deinit) reliably trips the ESP32 interrupt watchdog (TG1WDT) from
    // this task context — interrupts stay masked too long inside the IDF/NimBLE re-init,
    // and that watchdog can't be fed or disabled at runtime on the precompiled Arduino
    // libs. A controlled esp_restart() brings the firmware up fresh (NimBLE advertises,
    // the app reconnects) and is far safer than the hard watchdog reset the in-place
    // restore caused. The broadcast has already finished (timer / BUTTON1), so nothing
    // in-flight is lost. If WiFi failed to come up at all, the reboot still restores BLE.
    s_running = false;
    s_mode = 0;
    s_wifiTask = nullptr;
    Serial.flush();
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();   // does not return
}
#endif // SPAM_ENABLE_WIFI

// ── lifecycle ────────────────────────────────────────────────────────────────
void SpamModule::bleAdvRestore() {
    ble_gap_adv_stop();
    // setScanResponse(true) forces m_advDataSet=false so start() REBUILDS the control advert
    // (service 6e400001 + name) instead of re-airing the stale raw ble_gap_adv_set_data spoof
    // payload (which would hide our service AND trigger pairing popups). Do it ALWAYS — even
    // while the app is connected — so the NEXT advert start (on disconnect) is clean too.
    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    if (adv) {
        adv->setScanResponse(true);
        NimBLEServer* srv = NimBLEDevice::getServer();
        if (srv == nullptr || srv->getConnectedCount() == 0) adv->start();  // not connected: re-air now
    }
}

bool SpamModule::start(uint8_t modeMask, uint8_t channel, uint16_t durationSec) {
    if (s_running) stop();
    if (s_count == 0 || (modeMask & (MODE_BLE | MODE_WIFI)) == 0) return false;
    uint8_t m = modeMask & (MODE_BLE | MODE_WIFI);
#if !SPAM_ENABLE_WIFI
    if (m & MODE_WIFI) {
        ESP_LOGW(TAG, "WiFi broadcast requested but compiled out; running BLE only");
        m &= ~MODE_WIFI;
    }
    if (m == 0) return false;   // WiFi-only request with WiFi disabled
#endif
    s_channel = (channel >= 1 && channel <= 13) ? channel : 1;
    s_bleCycles = 0; s_wifiBeacons = 0;

#if SPAM_ENABLE_WIFI
    if (m & MODE_WIFI) {
        // WiFi is a standalone TIMED session (drops BLE) — never simultaneous with BLE.
        uint32_t dur = durationSec ? durationSec : WIFI_DEFAULT_SECONDS;
        if (dur > WIFI_MAX_SECONDS) dur = WIFI_MAX_SECONDS;
        s_mode = MODE_WIFI;
        s_running = true;
        s_wifiDeadlineMs = millis() + dur * 1000UL;
        // 8 KB stack: the task runs NimBLE deinit + esp_wifi_init + NimBLE re-init.
        xTaskCreatePinnedToCore(wifiTask, "spam_wifi", 8192, nullptr, 1, &s_wifiTask, 1);
        ESP_LOGI(TAG, "WiFi broadcast session START entries=%d ch=%d dur=%us",
                 s_count, s_channel, (unsigned)dur);
        return true;
    }
#endif

    // BLE-only broadcast (keeps the app link).
    s_mode = m;
    s_running = true;
    xTaskCreatePinnedToCore(bleTask, "spam_ble", 4096, nullptr, 1, &s_bleTask, 0);
    ESP_LOGI(TAG, "BLE broadcast START entries=%d", s_count);
    return true;
}

void SpamModule::stop() {
    if (!s_running) return;
    s_running = false;
#if SPAM_ENABLE_WIFI
    if (s_mode & MODE_WIFI) {
        // The WiFi session task observes s_running, tears WiFi down and restores BLE
        // itself. Wait for it (BLE restore takes a moment); then it is fully stopped.
        for (int i = 0; i < 200 && s_wifiTask; i++) vTaskDelay(pdMS_TO_TICKS(20));  // ~4 s
        s_mode = 0;
        return;
    }
#endif
    // BLE-only: let the task observe the flag and self-delete, then restore app adv.
    for (int i = 0; i < 20 && s_bleTask; i++) vTaskDelay(pdMS_TO_TICKS(20));
    if (s_mode & MODE_BLE) bleAdvRestore();
    s_mode = 0;
}
