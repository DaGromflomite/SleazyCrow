/**
 * @file SpamModule.h
 * @brief "Message Broadcast" — push a user-typed list of lines out as BLE device
 *        names and/or WiFi SSIDs, so they appear in a target's Bluetooth / WiFi
 *        list. A passive messaging medium (NOT popup spam — those are separate).
 *
 * Proven feasible on ESP32-PICO-D4 (see PoCs): non-connectable rotating-NRPA BLE
 * advertising and AP-mode beacon injection both coexist with the companion-app
 * BLE link, individually AND simultaneously. App-controlled start/stop.
 *
 * Command IDs (SpamCommands.h): 0x74 START, 0x75 STOP, 0x76 STATUS.
 */
#ifndef SPAM_MODULE_H
#define SPAM_MODULE_H

#include <Arduino.h>

// WiFi SSID broadcast is a compile-time option. Linking the WiFi stack into the
// full (DRAM-tight, BT-controller-pinned) firmware OOMs esp_timer at boot on the
// ESP32-PICO-D4, so it is OFF by default while that is sorted. BLE name broadcast
// works regardless. Enable with -DSPAM_ENABLE_WIFI=1 once the boot-memory issue
// is resolved.
#ifndef SPAM_ENABLE_WIFI
#define SPAM_ENABLE_WIFI 0
#endif

class SpamModule {
public:
    static constexpr int MAX_ENTRIES = 32;   // lines the user can broadcast (see docs: raising needs a heap-backed list; 255 static panics at boot, naive heap panics on WiFi teardown)
    static constexpr int MAX_LEN     = 32;    // WiFi SSID max; BLE name truncated to 29

    enum ModeBits : uint8_t { MODE_BLE = 0x01, MODE_WIFI = 0x02 };

    // WiFi broadcast is a TIMED, standalone session: it tears down NimBLE to free the
    // internal DRAM the WiFi driver needs (they cannot coexist in this firmware), so it
    // CANNOT run together with BLE name spam. Max duration is capped (1 hour). It ends
    // when the timer expires, BUTTON1 is pressed, or STOP arrives over serial; then the
    // BLE stack is restored and the app can reconnect.
    static constexpr uint16_t WIFI_MAX_SECONDS     = 3600;  // 1 hour hard cap
    static constexpr uint16_t WIFI_DEFAULT_SECONDS = 60;

    /// Replace the broadcast list. Returns the number of entries stored.
    static uint8_t setList(const char entries[][MAX_LEN + 1], uint8_t count);
    static void    clearList();
    static bool    addEntry(const char* s);   // returns false if full/empty

    /// Start broadcasting with the current list. modeMask = MODE_BLE | MODE_WIFI.
    /// If MODE_WIFI is set it runs WiFi-ONLY (drops BLE) for durationSec (capped to
    /// WIFI_MAX_SECONDS; 0 -> WIFI_DEFAULT_SECONDS). BLE-only keeps the app link.
    static bool start(uint8_t modeMask, uint8_t channel = 1, uint16_t durationSec = 0);
    static void stop();

    static bool     isRunning();
    static uint8_t  mode();
    static uint8_t  listCount();
    static uint32_t bleCycles();
    static uint32_t wifiBeacons();
    static uint16_t wifiSecondsLeft();   // 0 when not in a WiFi session

private:
    static void bleTask(void*);
    static void wifiTask(void*);        // full WiFi session (teardown BLE -> broadcast -> restore)
    static void bleAdvRestore();
};

#endif // SPAM_MODULE_H
