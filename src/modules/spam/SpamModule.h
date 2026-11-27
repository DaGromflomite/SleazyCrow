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

class SpamModule {
public:
    static constexpr int MAX_ENTRIES = 32;   // lines the user can broadcast
    static constexpr int MAX_LEN     = 32;    // WiFi SSID max; BLE name truncated to 29

    enum ModeBits : uint8_t { MODE_BLE = 0x01, MODE_WIFI = 0x02 };

    /// Replace the broadcast list. Returns the number of entries stored.
    static uint8_t setList(const char entries[][MAX_LEN + 1], uint8_t count);
    static void    clearList();
    static bool    addEntry(const char* s);   // returns false if full/empty

    /// Start broadcasting with the current list. modeMask = MODE_BLE | MODE_WIFI.
    /// WiFi is lazily brought up (AP mode) only when a WiFi mode is requested.
    static bool start(uint8_t modeMask, uint8_t channel = 1);
    static void stop();

    static bool     isRunning();
    static uint8_t  mode();
    static uint8_t  listCount();
    static uint32_t bleCycles();
    static uint32_t wifiBeacons();

private:
    static void bleTask(void*);
    static void wifiTask(void*);
    static void wifiBringUp(uint8_t channel);
    static void wifiTearDown();
    static void bleAdvRestore();
};

#endif // SPAM_MODULE_H
