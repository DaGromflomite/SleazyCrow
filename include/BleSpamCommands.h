/**
 * @file BleSpamCommands.h
 * @brief BLE command handlers for the pop-up spam suite (BleSpamModule).
 *
 * Command protocol (app -> firmware):
 *   0x77 = BLE_SPAM_START  [attack:1]   attack per BleSpamModule::Attack
 *                          0x01 Apple (Sour) · 0x02 Apple crash (Bad Apple) ·
 *                          0x03 Fast Pair · 0x04 Swift Pair · 0x05 Samsung · 0x06 Kitchen Sink ·
 *                          0x07 Fast Pair stealth (fixed cast) · 0x08 crash-hunt fuzzer ·
 *                          0x09 Fast Pair rolling-identity (sustained stealth)
 *   0x78 = BLE_SPAM_STOP   (no payload)
 *   0x79 = BLE_SPAM_STATUS (no payload) -> status notification
 *   0x7A = BLE_SPAM_TUNE   [intervalMs:1][macHold:1][appleVariant:1]([dwellSec:1][cooldownSec:1]
 *                          [burstSec:1][quietSec:1])  (live; 0 = leave unchanged for iv/hold/variant/
 *                          dwell/cooldown; burst/quiet set directly when present, 0 burst=continuous;
 *                          macHold = cast size for 0x07/0x09)
 *
 * Notifications (firmware -> app) use NotificationType::SpamEvent:
 *   [MSG_BLE_SPAM_STATUS][running:1][attack:1][packets:4 LE][intervalMs:1][macHold:1][appleVariant:1]
 *   or [MSG_COMMAND_SUCCESS]/[MSG_COMMAND_ERROR][code:1] for start/stop acks.
 */
#ifndef BLE_SPAM_COMMANDS_H
#define BLE_SPAM_COMMANDS_H

#include <Arduino.h>
#include "core/ble/CommandHandler.h"
#include "core/ble/ClientsManager.h"
#include "BinaryMessages.h"
#include "modules/spam/BleSpamModule.h"
#include "esp_log.h"

class BleSpamCommands {
public:
    static void registerCommands(CommandHandler& handler) {
        handler.registerCommand(0x77, handleStart);
        handler.registerCommand(0x78, handleStop);
        handler.registerCommand(0x79, handleStatus);
        handler.registerCommand(0x7A, handleTune);
    }

private:
    static void ack(uint8_t code, uint8_t detail = 0) {
        uint8_t resp[2] = { code, detail };
        ClientsManager::getInstance().notifyAllBinary(
            NotificationType::SpamEvent, resp, sizeof(resp));
    }

    static void sendStatus() {
        uint32_t pk = BleSpamModule::packets();
        uint8_t resp[10] = {
            MSG_BLE_SPAM_STATUS,
            BleSpamModule::isRunning() ? (uint8_t)1 : (uint8_t)0,
            BleSpamModule::attack(),
            (uint8_t)(pk & 0xFF), (uint8_t)((pk >> 8) & 0xFF),
            (uint8_t)((pk >> 16) & 0xFF), (uint8_t)((pk >> 24) & 0xFF),
            BleSpamModule::tuneIntervalMs(),
            BleSpamModule::tuneMacHold(),
            BleSpamModule::tuneAppleVariant(),
        };
        ClientsManager::getInstance().notifyAllBinary(
            NotificationType::SpamEvent, resp, sizeof(resp));
    }

    // 0x77: BLE_SPAM_START [attack]
    static bool handleStart(const uint8_t* data, size_t len) {
        if (len < 1) { ack(MSG_COMMAND_ERROR, 2); return false; }
        uint8_t attack = data[0];
        bool ok = BleSpamModule::start(attack);
        if (ok) {
            ESP_LOGI("BleSpamCmd", "START attack=0x%02X", attack);
            sendStatus();
        } else {
            ack(MSG_COMMAND_ERROR, 5);
        }
        return ok;
    }

    // 0x78: BLE_SPAM_STOP
    static bool handleStop(const uint8_t* data, size_t len) {
        BleSpamModule::stop();
        ack(MSG_COMMAND_SUCCESS);
        return true;
    }

    // 0x79: BLE_SPAM_STATUS
    static bool handleStatus(const uint8_t* data, size_t len) {
        sendStatus();
        return true;
    }

    // 0x7A: BLE_SPAM_TUNE [intervalMs][macHold][appleVariant]([dwellSec]([cooldownSec]))
    //       (0 = leave unchanged). macHold doubles as device/cast count for the stealth modes.
    static bool handleTune(const uint8_t* data, size_t len) {
        if (len < 3) { ack(MSG_COMMAND_ERROR, 2); return false; }
        BleSpamModule::setTuning(data[0], data[1], data[2]);
        if (len >= 4) BleSpamModule::setDwellSec(data[3]);      // stealth dwell (paced rotation)
        if (len >= 5) BleSpamModule::setCooldownSec(data[4]);   // rolling-identity re-show cooldown
        if (len >= 7) BleSpamModule::setPacing(data[5], data[6]); // duty-cycle burst/quiet (0=continuous)
        if (len >= 8) BleSpamModule::setActionCode(data[7]);     // pin one Continuity action code (0=round-robin)
        sendStatus();
        return true;
    }
};

#endif // BLE_SPAM_COMMANDS_H
