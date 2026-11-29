/**
 * @file SpamCommands.h
 * @brief BLE command handlers for Message Broadcast (SpamModule).
 *
 * Command protocol (app -> firmware):
 *   0x74 = SPAM_START   [mode:1][channel:1][durationSec:2 LE][count:1]
 *                       then count x [len:1][utf8 bytes]
 *                       mode bit0 = BLE names, bit1 = WiFi SSIDs.
 *                       WiFi is a TIMED standalone session (drops BLE, cannot run with
 *                       it): durationSec is capped to 1 hour; 0 -> module default.
 *                       BLE-only ignores durationSec (app-controlled stop).
 *   0x75 = SPAM_STOP    (no payload)
 *   0x76 = SPAM_STATUS  (no payload) -> status notification
 *
 * Notifications (firmware -> app) use NotificationType::SpamEvent:
 *   [MSG_SPAM_STATUS][running:1][mode:1][count:1][bleCycles:4 LE][wifiBeacons:4 LE]
 *   or [MSG_COMMAND_SUCCESS]/[MSG_COMMAND_ERROR][code:1] for start/stop acks.
 */
#ifndef SPAM_COMMANDS_H
#define SPAM_COMMANDS_H

#include <Arduino.h>
#include "core/ble/CommandHandler.h"
#include "core/ble/ClientsManager.h"
#include "BinaryMessages.h"
#include "modules/spam/SpamModule.h"
#include "esp_log.h"

class SpamCommands {
public:
    static void registerCommands(CommandHandler& handler) {
        handler.registerCommand(0x74, handleStart);
        handler.registerCommand(0x75, handleStop);
        handler.registerCommand(0x76, handleStatus);
    }

private:
    static void ack(uint8_t code, uint8_t detail = 0) {
        uint8_t resp[2] = { code, detail };
        ClientsManager::getInstance().notifyAllBinary(
            NotificationType::SpamEvent, resp, sizeof(resp));
    }

    static void sendStatus() {
        uint32_t bc = SpamModule::bleCycles();
        uint32_t wb = SpamModule::wifiBeacons();
        uint8_t resp[12] = {
            MSG_SPAM_STATUS,
            SpamModule::isRunning() ? (uint8_t)1 : (uint8_t)0,
            SpamModule::mode(),
            SpamModule::listCount(),
            (uint8_t)(bc & 0xFF), (uint8_t)((bc >> 8) & 0xFF),
            (uint8_t)((bc >> 16) & 0xFF), (uint8_t)((bc >> 24) & 0xFF),
            (uint8_t)(wb & 0xFF), (uint8_t)((wb >> 8) & 0xFF),
            (uint8_t)((wb >> 16) & 0xFF), (uint8_t)((wb >> 24) & 0xFF),
        };
        ClientsManager::getInstance().notifyAllBinary(
            NotificationType::SpamEvent, resp, sizeof(resp));
    }

    // 0x74: SPAM_START [mode][channel][durationSec:2LE][count] then count x [len][bytes]
    static bool handleStart(const uint8_t* data, size_t len) {
        if (len < 5) { ack(MSG_COMMAND_ERROR, 2); return false; }  // bad payload
        uint8_t  mode     = data[0];
        uint8_t  channel  = data[1];
        uint16_t duration = (uint16_t)(data[2] | (data[3] << 8));
        uint8_t  count    = data[4];
        size_t off = 5;

        SpamModule::clearList();
        uint8_t stored = 0;
        for (uint8_t i = 0; i < count; i++) {
            if (off >= len) break;
            uint8_t l = data[off++];
            if (off + l > len) { ack(MSG_COMMAND_ERROR, 2); return false; }  // truncated
            char tmp[SpamModule::MAX_LEN + 1];
            uint8_t cl = l > SpamModule::MAX_LEN ? SpamModule::MAX_LEN : l;
            memcpy(tmp, data + off, cl);
            tmp[cl] = '\0';
            if (SpamModule::addEntry(tmp)) stored++;
            off += l;
        }
        if (stored == 0) { ack(MSG_COMMAND_ERROR, 4); return false; }  // empty list

        bool ok = SpamModule::start(mode, channel, duration);
        if (ok) {
            ESP_LOGI("SpamCmd", "START mode=0x%02X entries=%d dur=%us", mode, stored, duration);
            sendStatus();
        } else {
            ack(MSG_COMMAND_ERROR, 5);
        }
        return ok;
    }

    // 0x75: SPAM_STOP
    static bool handleStop(const uint8_t* data, size_t len) {
        SpamModule::stop();
        ack(MSG_COMMAND_SUCCESS);
        return true;
    }

    // 0x76: SPAM_STATUS
    static bool handleStatus(const uint8_t* data, size_t len) {
        sendStatus();
        return true;
    }
};

#endif // SPAM_COMMANDS_H
