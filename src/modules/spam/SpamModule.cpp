/**
 * @file SpamModule.cpp
 * @brief Implementation of Message Broadcast (BLE name + WiFi SSID). Logic ported
 *        from the bench-proven combospam PoC.
 */
#include "SpamModule.h"
#include <NimBLEDevice.h>
#include <esp_random.h>
#if SPAM_ENABLE_WIFI
#include <WiFi.h>
#include <esp_wifi.h>
#endif
#include "esp_log.h"

// ble_hs_id_set_rnd lives in host/ble_hs_id.h, not exposed to our include path.
extern "C" int ble_hs_id_set_rnd(const uint8_t *rnd_addr);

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
static bool            s_wifiUp      = false;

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
static void rotateBleMac() {
    uint8_t v[6];
    for (int i = 0; i < 6; i++) v[i] = (uint8_t)(esp_random() & 0xFF);
    v[5] &= 0x3F;                              // NRPA (top two bits 00)
    ble_hs_id_set_rnd(v);
}
void SpamModule::bleTask(void*) {
    uint8_t buf[31];
    int idx = 0;
    while (s_running && (s_mode & MODE_BLE)) {
        if (s_count == 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        ble_gap_adv_stop();
        rotateBleMac();
        int len = buildNameAdv(buf, s_list[idx++ % s_count]);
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

// ── WiFi SSID spam (AP-mode beacon injection, rotating BSSID) ─────────────────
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
void SpamModule::wifiBringUp(uint8_t channel) {
    if (s_wifiUp) return;
    WiFi.mode(WIFI_MODE_AP);
    WiFi.softAP("crow-bcast", nullptr, channel);
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    s_wifiUp = true;
    ESP_LOGI(TAG, "WiFi AP up on ch %d for broadcast", channel);
}
void SpamModule::wifiTearDown() {
    if (!s_wifiUp) return;
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_MODE_NULL);
    s_wifiUp = false;
    ESP_LOGI(TAG, "WiFi torn down");
}
void SpamModule::wifiTask(void*) {
    uint8_t buf[160];
    while (s_running && (s_mode & MODE_WIFI)) {
        if (s_count == 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        for (uint8_t i = 0; i < s_count && s_running; i++) {
            uint8_t bssid[6];
            for (int b = 0; b < 6; b++) bssid[b] = (uint8_t)(esp_random() & 0xFF);
            bssid[0] = (bssid[0] & 0xFE) | 0x02;           // locally administered
            int len = buildBeacon(buf, s_list[i], s_channel, bssid);
            if (esp_wifi_80211_tx(WIFI_IF_AP, buf, len, false) == ESP_OK) s_wifiBeacons++;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    s_wifiTask = nullptr;
    vTaskDelete(nullptr);
}
#else  // SPAM_ENABLE_WIFI
void SpamModule::wifiBringUp(uint8_t) {}
void SpamModule::wifiTearDown() {}
void SpamModule::wifiTask(void*) { s_wifiTask = nullptr; vTaskDelete(nullptr); }
#endif // SPAM_ENABLE_WIFI

// ── lifecycle ────────────────────────────────────────────────────────────────
void SpamModule::bleAdvRestore() {
    ble_gap_adv_stop();
    NimBLEServer* srv = NimBLEDevice::getServer();
    if (srv == nullptr || srv->getConnectedCount() == 0) {
        // No app connected: resume the normal connectable advertising so the app
        // can find us again. If a client is connected, leave advertising off.
        NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
        if (adv) adv->start();
    }
}

bool SpamModule::start(uint8_t modeMask, uint8_t channel) {
    if (s_running) stop();
    if (s_count == 0 || (modeMask & (MODE_BLE | MODE_WIFI)) == 0) return false;
    s_mode = modeMask & (MODE_BLE | MODE_WIFI);
#if !SPAM_ENABLE_WIFI
    if (s_mode & MODE_WIFI) {
        ESP_LOGW(TAG, "WiFi broadcast requested but compiled out; running BLE only");
        s_mode &= ~MODE_WIFI;
    }
    if (s_mode == 0) return false;   // WiFi-only request with WiFi disabled
#endif
    s_channel = (channel >= 1 && channel <= 13) ? channel : 1;
    s_bleCycles = 0; s_wifiBeacons = 0;
    s_running = true;
    if (s_mode & MODE_WIFI) {
        wifiBringUp(s_channel);
        xTaskCreatePinnedToCore(wifiTask, "spam_wifi", 4096, nullptr, 1, &s_wifiTask, 1);
    }
    if (s_mode & MODE_BLE) {
        xTaskCreatePinnedToCore(bleTask, "spam_ble", 4096, nullptr, 1, &s_bleTask, 0);
    }
    ESP_LOGI(TAG, "Broadcast START mode=0x%02X entries=%d ch=%d", s_mode, s_count, s_channel);
    return true;
}

void SpamModule::stop() {
    if (!s_running) return;
    s_running = false;
    // let the tasks observe the flag and self-delete
    for (int i = 0; i < 20 && (s_bleTask || s_wifiTask); i++) vTaskDelay(pdMS_TO_TICKS(20));
    if (s_mode & MODE_BLE) bleAdvRestore();
    if (s_mode & MODE_WIFI) wifiTearDown();
    s_mode = 0;
    ESP_LOGI(TAG, "Broadcast STOP");
}
