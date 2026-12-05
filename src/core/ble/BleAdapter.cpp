#include "BleAdapter.h"
#include "Request.h"
#include "ClientsManager.h"
#include "SD.h"
#include <LittleFS.h>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include "ConfigManager.h"
#include "modules/spam/SpamModule.h"
#include "modules/spam/BleSpamModule.h"

static const char* TAG = "BleAdapter";

extern ClientsManager& clients;

// The SD card lives on a shared SPI bus and the Arduino SD + FATFS stack is NOT
// thread-safe. Other tasks (CC1101 worker, ProtoPirate saveRawCapture) serialize
// their SD access with this mutex (defined in CC1101_Worker.cpp). The file-upload
// path must take it too: without it, a chunk's SD.open racing another task's SD
// access corrupts the SPI transaction and panics (Guru Meditation / LoadProhibited
// in spiGetClockDiv during beginTransaction).
extern SemaphoreHandle_t sdMutex;
namespace {
struct SdLock {
    bool held = false;
    SdLock() { if (sdMutex) held = (xSemaphoreTake(sdMutex, pdMS_TO_TICKS(3000)) == pdTRUE); }
    ~SdLock() { if (held && sdMutex) xSemaphoreGive(sdMutex); }
};
}  // namespace

// Static member definitions
const char* BleAdapter::SERVICE_UUID = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
const char* BleAdapter::CHARACTERISTIC_UUID_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
const char* BleAdapter::CHARACTERISTIC_UUID_RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";

// Tell the Arduino core that BLE is in use. Arduino core 3.3.x releases the BLE controller
// memory at boot unless its *own* BLE library is linked; NimBLE-Arduino 1.x doesn't
// register itself, so NimBLEDevice::init() then aborts with
// esp_bt_controller_init -> ESP_ERR_INVALID_STATE. bleInUse() is a weak hook in 3.3.x
// (Classic BT memory is still freed); core 3.2.x never releases it and has no such hook.
extern "C" bool bleInUse(void) { return true; }

// Authoritative controller advertising state (NimBLE host). The spam suite drives
// advertising through the raw ble_gap_* API, so NimBLEAdvertising's cached m_advStarted
// flag can be stale after a session — ble_gap_adv_active() reports what the controller is
// REALLY doing. Used by the advertising self-heal watchdog below.
extern "C" int ble_gap_adv_active(void);

BleAdapter* BleAdapter::instance = nullptr;
SemaphoreHandle_t BleAdapter::sendChunkMutex = nullptr;
QueueHandle_t BleAdapter::inboundQueue = nullptr;
TaskHandle_t BleAdapter::inboundTaskHandle = nullptr;

BleAdapter::BleAdapter() : pServer(nullptr), pService(nullptr), pTxCharacteristic(nullptr), pRxCharacteristic(nullptr), serverCallbacks(nullptr), characteristicCallbacks(nullptr) {
    instance = this;
    // Create mutex for sendSingleChunk static buffer protection
    if (sendChunkMutex == nullptr) {
        sendChunkMutex = xSemaphoreCreateMutex();
    }
}

BleAdapter::~BleAdapter() {
    // Clean up callback objects
    if (serverCallbacks) {
        delete serverCallbacks;
        serverCallbacks = nullptr;
    }
    if (characteristicCallbacks) {
        delete characteristicCallbacks;
        characteristicCallbacks = nullptr;
    }
}

void BleAdapter::begin() {
    ESP_LOGI(TAG, "Initializing NimBLE adapter");
    ESP_LOGI(TAG, "Free heap before BLE init: %d bytes", ESP.getFreeHeap());
    
    // Initialize NimBLE device with configurable name from settings
    const char* bleName = ConfigManager::getDeviceName();
    NimBLEDevice::init(bleName);
    ESP_LOGI(TAG, "NimBLE device initialized with name: %s", bleName);
    
    // Request higher MTU for better throughput
    NimBLEDevice::setMTU(512);
    ESP_LOGI(TAG, "NimBLE MTU set to 512 bytes");
    
    // Create BLE server
    pServer = NimBLEDevice::createServer();
    ESP_LOGD(TAG, "NimBLE server created");
    
    // Create callbacks with proper memory management. begin() can run again after a
    // WiFi broadcast session tore NimBLE down (SpamModule), so free any previous
    // callbacks first to avoid a per-restore leak.
    if (serverCallbacks)         { delete serverCallbacks;         serverCallbacks = nullptr; }
    if (characteristicCallbacks) { delete characteristicCallbacks; characteristicCallbacks = nullptr; }
    serverCallbacks = new ServerCallbacks(this);
    characteristicCallbacks = new CharacteristicCallbacks(this);
    
    if (serverCallbacks == nullptr || characteristicCallbacks == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate memory for BLE callbacks");
        if (serverCallbacks) delete serverCallbacks;
        if (characteristicCallbacks) delete characteristicCallbacks;
        return; // Cannot continue without callbacks
    }
    
    ESP_LOGD(TAG, "NimBLE callbacks created");
    pServer->setCallbacks(serverCallbacks);
    
    // Create BLE service
    pService = pServer->createService(SERVICE_UUID);
    ESP_LOGD(TAG, "NimBLE service created with UUID: %s", SERVICE_UUID);
    
    // Create TX characteristic (notify)
    // NimBLE auto-creates the CCCD (0x2902) descriptor when NOTIFY property is set
    pTxCharacteristic = pService->createCharacteristic(
        CHARACTERISTIC_UUID_TX,
        NIMBLE_PROPERTY::NOTIFY
    );
    ESP_LOGD(TAG, "TX characteristic created with UUID: %s", CHARACTERISTIC_UUID_TX);
    
    // Create RX characteristic (write)
    pRxCharacteristic = pService->createCharacteristic(
        CHARACTERISTIC_UUID_RX,
        NIMBLE_PROPERTY::WRITE
    );
    pRxCharacteristic->setCallbacks(characteristicCallbacks);
    ESP_LOGD(TAG, "RX characteristic created with UUID: %s", CHARACTERISTIC_UUID_RX);
    
    // Start the service
    pService->start();
    ESP_LOGD(TAG, "NimBLE service started");

    // BLE stability fix: start the dedicated inbound command processor BEFORE advertising,
    // so no incoming write is ever handled on the NimBLE host task.
    if (inboundQueue == nullptr) {
        inboundQueue = xQueueCreate(16, sizeof(InboundMsg));
    }
    if (inboundQueue != nullptr && inboundTaskHandle == nullptr) {
        // 8KB stack: processBinaryData can run SD/FATFS/SPI work. Pinned to Core 1 so it
        // never competes with the BLE stack on Core 0.
        xTaskCreatePinnedToCore(inboundTask, "BleInbound", 16384, this, 1, &inboundTaskHandle, 1);
        ESP_LOGI(TAG, "BLE inbound processor task started (Core 1)");
    }

    // Start advertising
    NimBLEAdvertising *pAdvertising = NimBLEDevice::getAdvertising();
    pAdvertising->addServiceUUID(SERVICE_UUID);
    pAdvertising->setScanResponse(true);
    // Reconnect fix: advertise fast (20-40 ms, units of 0.625 ms) so the phone
    // re-acquires the device quickly after a reboot instead of timing out.
    pAdvertising->setMinInterval(0x20);
    pAdvertising->setMaxInterval(0x40);
    pAdvertising->start();
    ESP_LOGD(TAG, "NimBLE advertising started");
    
    ESP_LOGI(TAG, "NimBLE Server started, waiting for connections...");
    ESP_LOGI(TAG, "Free heap after BLE init: %d bytes", ESP.getFreeHeap());
}

// BLE advertising self-heal watchdog. See the header for the contract. This is the
// backstop that makes a reset-to-recover wedge impossible in the field: whatever path
// leaves the control advert off (an ill-timed app drop during a spam session, a stale
// raw-API advert state, even a half-dead host stack) is detected within a few seconds and
// repaired — by a forced clean advertising restart first, and by a controlled reboot only
// if that cannot bring the controller back.
void BleAdapter::advWatchdogTask(void* /*arg*/) {
    // Let the stack fully settle after boot before the first check (begin() + first
    // advertise + any auto-reconnect all need to land first).
    vTaskDelay(pdMS_TO_TICKS(8000));
    const TickType_t period = pdMS_TO_TICKS(2500);
    uint8_t fails = 0;
    for (;;) {
        vTaskDelay(period);

        // States where NOT advertising is correct — never interfere:
        //  - a WiFi SSID session has torn NimBLE down and reboots itself on teardown
        //  - any BLE name / pop-up spam is actively driving the radio via the raw API
        //  - a client is connected (single-connection peripheral: adv is off by design)
        bool wifiSession = SpamModule::isRunning() && (SpamModule::mode() & SpamModule::MODE_WIFI);
        if (wifiSession || BleSpamModule::isRunning() || SpamModule::isRunning()) { fails = 0; continue; }
        NimBLEServer* srv = NimBLEDevice::getServer();
        if (srv && srv->getConnectedCount() > 0) { fails = 0; continue; }

        // Idle and unconnected: the control advert (service 6e400001 + name) MUST be on air
        // or no app can ever find us to reconnect. Check the REAL controller state, not
        // NimBLE's cached flag (which the raw-API spam path can leave stale).
        if (ble_gap_adv_active()) { fails = 0; continue; }

        // WEDGED. Force a clean rebuild + restart (same recipe as the disconnect restore:
        // setScanResponse(true) flips m_advDataSet=false so start() rebuilds the real name +
        // service fields instead of re-airing a stale raw spoof payload).
        fails++;
        ESP_LOGW(TAG, "adv watchdog: idle but controller NOT advertising (fail #%u) -> forcing restart", fails);
        ble_gap_adv_stop();
        NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
        if (adv) {
            adv->setScanResponse(true);
            adv->start();
        } else {
            NimBLEDevice::startAdvertising();
        }

        // If several forced restarts in a row still leave the controller silent, the host
        // stack itself is wedged (not just advertising) — a controlled reboot is the only
        // guaranteed recovery. With no client connected this is INVISIBLE to the user: the
        // device just comes back advertising a second later. Same proven self-heal the WiFi
        // spam session uses on its own teardown.
        if (fails >= 4) {
            ESP_LOGE(TAG, "adv watchdog: advertising unrecoverable after %u attempts -> controlled reboot (self-heal)", fails);
            Serial.flush();
            vTaskDelay(pdMS_TO_TICKS(50));
            esp_restart();  // does not return
        }
    }
}

void BleAdapter::notify(String type, std::string message) {
    if (!message.empty()) {
        // Check if this is a binary message (0x80-0xFF)
        // Use unsigned char to avoid sign issues
        uint8_t firstByte = static_cast<uint8_t>(static_cast<unsigned char>(message[0]));
        ESP_LOGD(TAG, "notify: firstByte=0x%02X, length=%d", firstByte, message.length());
        
        // Declare variables for both BLE and Serial
        String binaryData;
        String response;
        
        if (firstByte >= 0x80) {
            // BINARY MESSAGE: Send directly without JSON wrapper
            ESP_LOGD(TAG, "Binary message detected: 0x%02X, length=%d bytes", firstByte, message.length());
            // Convert std::string to String (binary data preserved)
            binaryData.reserve(message.length());
            for (size_t i = 0; i < message.length(); i++) {
                binaryData += (char)message[i];
            }
            if (deviceConnected) {
                sendBinaryResponse(binaryData);
            }
        } else {
            // JSON MESSAGE: Wrap in JSON structure
            response.reserve(message.length() + type.length() + 50); // +50 for JSON structure
            
            if (message[0] != '{' && message[0] != '[') {
                response = "{\"type\":\"" + type + "\", \"data\":\"" + String(message.c_str()) + "\"}";
            } else {
                response = "{\"type\":\"" + type + "\", \"data\":" + String(message.c_str()) + "}";
            }
            
            ESP_LOGD(TAG, "notify: response length=%d", response.length());
            if (response.length() > 100) {
                ESP_LOGD(TAG, "Response start: %.100s", response.c_str());
                ESP_LOGD(TAG, "Response end: %s", response.c_str() + response.length() - 100);
            }
            
            if (deviceConnected) {
                // Send response using binary protocol
                sendBinaryResponse(response);
            }
        }
        
        // If command was from serial, also send to Serial
        if (isSerialCommand) {
            if (firstByte >= 0x80) {
                // Binary message: send raw bytes
                Serial.write(binaryData.c_str(), binaryData.length());
            } else {
                // JSON message: send as string
                Serial.println(response);
            }
            // Reset flag after sending
            isSerialCommand = false;
        }
    }
}

void BleAdapter::processBinaryData(uint8_t *data, size_t len) {
    ESP_LOGD(TAG, "Processing binary data, length: %zu", len);
    
    // Small hex preview for short binary messages to aid debugging (works for both BLE and serial)
    if (len > 0 && len <= 16) {
        char hexPreview[3 * 16 + 1] = {0};
        for (size_t i = 0; i < len; ++i) {
            snprintf(hexPreview + i * 3, 4, "%02X ", data[i]);
        }
        ESP_LOGI(TAG, "payload preview (%zu bytes): %s", len, hexPreview);
    }

    // Cleanup old uploads periodically (every 100 packets to avoid overhead)
    static uint32_t cleanupCounter = 0;
    if (++cleanupCounter % 100 == 0) {
        cleanupOldUploads();
    }
    
    if (len < PACKET_HEADER_SIZE + 1) { // header (7 bytes) + checksum (1 byte) = 8 bytes minimum
        ESP_LOGW(TAG, "Message too short: %zu bytes", len);
        notifyError("Message too short");
        return;
    }
    
    // Extract packet fields (enhanced protocol format)
    // Format: [Magic:1][Type:1][ChunkID:1][ChunkNum:1][TotalChunks:1][DataLen:2][Data:variable][Checksum:1]
    uint8_t magic = data[0];
    uint8_t packetType = data[1];
    uint8_t chunkId = data[2];
    uint8_t chunkNum = data[3];
    uint8_t totalChunks = data[4];
    uint16_t dataLength = data[5] | (data[6] << 8);  // Little-endian: 2 bytes
    
    // Validate magic byte
    if (magic != MAGIC_BYTE) {
        ESP_LOGW(TAG, "Invalid magic byte: 0x%02X", magic);
        notifyError("Invalid magic byte");
        return;
    }
    
    // Validate packet type
    if (packetType != 0x01) { // DATA packet type
        ESP_LOGW(TAG, "Invalid packet type: 0x%02X", packetType);
        notifyError("Invalid packet type");
        return;
    }
    
    // Validate data length
    if (len < PACKET_HEADER_SIZE + dataLength + 1) {
        ESP_LOGW(TAG, "Packet length mismatch: expected %d, got %zu", PACKET_HEADER_SIZE + dataLength + 1, len);
        notifyError("Packet length mismatch");
        return;
    }
    
    // Extract payload and checksum
    uint8_t *payload = &data[PACKET_HEADER_SIZE];
    uint8_t receivedChecksum = data[PACKET_HEADER_SIZE + dataLength];
    
    // Calculate checksum (XOR of all bytes except checksum)
    uint8_t calculatedChecksum = 0;
    for (size_t i = 0; i < PACKET_HEADER_SIZE + dataLength; i++) {
        calculatedChecksum ^= data[i];
    }
    
    if (receivedChecksum != calculatedChecksum) {
        ESP_LOGW(TAG, "Invalid checksum: received 0x%02X, calculated 0x%02X", receivedChecksum, calculatedChecksum);
        notifyError("Invalid checksum");
        return;
    }
    
    // Handle chunked vs single packet
    if (totalChunks > 1) {
        ESP_LOGD(TAG, "Processing chunked packet: chunkId=%d, chunkNum=%d/%d", chunkId, chunkNum, totalChunks);
        handleChunkedCommand(chunkId, chunkNum, totalChunks, payload, dataLength);
    } else {
        ESP_LOGD(TAG, "Processing single packet: chunkId=%d", chunkId);
        handleSingleCommand(payload, dataLength);
    }
}

void BleAdapter::handleSingleCommand(uint8_t *payload, size_t payloadLength) {
    if (payloadLength < 1) {
        notifyError("Empty payload");
        return;
    }
    
    uint8_t messageType = payload[0];
    
    // Check if this is an upload command (0x0D) - handle specially even for single packet
    // (though uploads should normally be chunked, we handle single packet case too)
    if (messageType == 0x0D) {
        // Treat as single chunk upload (chunkId=0, chunkNum=1, totalChunks=1)
        handleUploadChunk(0, 1, 1, payload, payloadLength);
        return; // Always return — don't fall through to CommandHandler on failure
    }
    
    uint8_t *commandPayload = &payload[1];
    size_t commandPayloadLength = payloadLength - 1;
    
    ESP_LOGD(TAG, "Handling single command: type=0x%02X, payloadLen=%zu", messageType, commandPayloadLength);
    
    // Use CommandHandler to execute the command
    if (commandHandler_ && commandHandler_->executeCommand(messageType, commandPayload, commandPayloadLength)) {
        ESP_LOGD(TAG, "Command executed successfully: 0x%02X", messageType);
    } else {
        ESP_LOGW(TAG, "Command execution failed: 0x%02X", messageType);
        notifyError("Command not supported or execution failed");
    }
}

void BleAdapter::handleChunkedCommand(uint8_t chunkId, uint8_t chunkNum, uint8_t totalChunks, uint8_t *payload, size_t payloadLength) {
    ESP_LOGD(TAG, "Handling chunked command: chunkId=%d, chunkNum=%d/%d, payloadLength=%zu", chunkId, chunkNum, totalChunks, payloadLength);
    
    // Check if this is an upload command - check by chunkId (if upload is active) or by first byte
    bool isUploadCommand = false;
    
    // Check if we have an active upload for this chunkId
    auto uploadIt = fileUploads.find(chunkId);
    if (uploadIt != fileUploads.end() && uploadIt->second.isActive) {
        isUploadCommand = true;
    } else if (payloadLength > 0 && payload[0] == 0x0D) {
        // First chunk of upload command
        isUploadCommand = true;
    }
    
    if (isUploadCommand) {
        if (handleUploadChunk(chunkId, chunkNum, totalChunks, payload, payloadLength)) {
            return; // Upload handled
        }
    }
    
    // For other chunked commands, use default behavior
    if (chunkNum == 1) {
        // First chunk - extract command type
        if (payloadLength < 1) {
            notifyError("Empty chunked command");
            return;
        }
        
        uint8_t messageType = payload[0];
        ESP_LOGD(TAG, "Chunked command type: 0x%02X", messageType);
        
        // For chunked commands, we'll process them as single commands for now
        // In a full implementation, you'd accumulate all chunks first
        handleSingleCommand(payload, payloadLength);
    } else {
        ESP_LOGD(TAG, "Received chunk %d/%d for chunkId %d", chunkNum, totalChunks, chunkId);
        // In a full implementation, you'd accumulate this chunk
        // For now, we'll just log it
    }
}

void BleAdapter::sendBinaryResponse(const String& data) {
    if (!deviceConnected || !pTxCharacteristic) return;
    
    const char* dataPtr = data.c_str();
    uint16_t dataLen = data.length();
    
    // Check if this is a binary message (first byte >= 0x80)
    bool isBinaryMessage = (dataLen > 0 && static_cast<uint8_t>(static_cast<unsigned char>(dataPtr[0])) >= 0x80);
    
    if (isBinaryMessage) {
        // For small binary messages (like ModeSwitch = 4 bytes, SignalDetected = 12 bytes),
        // send as single packet to avoid chunking overhead and BLE truncation issues
        // For large binary messages (like State = 102 bytes, FileList), use chunking
        if (dataLen <= MAX_CHUNK_SIZE) {
            sendSingleChunk(0, 1, 1, dataPtr, dataLen);
        } else {
            // Large binary messages (like MSG_FILE_LIST 0xA1) should use chunking protocol
            sendChunkedResponse(data);
        }
    } else {
        // For small text responses, send as single packet
        if (dataLen <= MAX_CHUNK_SIZE) {
            sendSingleChunk(0, 1, 1, dataPtr, dataLen);
        } else {
            // For large text responses, use chunking
            sendChunkedResponse(data);
        }
    }
}

void BleAdapter::sendChunkedResponse(const String& data) {
    uint8_t chunkId = esp_random() % 255; // Random chunk ID
    uint16_t dataLen = data.length();
    uint8_t totalChunks = (dataLen + MAX_CHUNK_SIZE - 1) / MAX_CHUNK_SIZE;
    
    ESP_LOGI(TAG, "sendChunkedResponse: data length=%d, totalChunks=%d, chunkId=%d", dataLen, totalChunks, chunkId);
    
    // CRITICAL: Copy data pointer before loop to ensure it remains valid
    // String reference might be destroyed, so we need to ensure data stays alive
    const char* dataPtr = data.c_str();
    
    // Validate pointer before use
    if (dataPtr == nullptr) {
        ESP_LOGE(TAG, "Invalid data pointer in sendChunkedResponse");
        return;
    }
    
    for (uint8_t i = 0; i < totalChunks; i++) {
        uint8_t chunkNum = i + 1;
        uint16_t startPos = i * MAX_CHUNK_SIZE;
        uint16_t endPos = std::min((uint16_t)(startPos + MAX_CHUNK_SIZE), dataLen);
        uint16_t chunkLen = endPos - startPos;
        
        // Validate chunk parameters
        if (startPos >= dataLen || chunkLen == 0) {
            ESP_LOGE(TAG, "Invalid chunk parameters: startPos=%d, dataLen=%d, chunkLen=%d", 
                     startPos, dataLen, chunkLen);
            break;
        }
        
        ESP_LOGI(TAG, "Sending chunk %d/%d: chunkId=%d, startPos=%d, chunkLen=%d", 
                 chunkNum, totalChunks, chunkId, startPos, chunkLen);
        
        // Use pointer directly instead of String::substring to avoid memory allocation
        // sendSingleChunk now waits for BLE confirmation via semaphore
        sendSingleChunk(chunkId, chunkNum, totalChunks, dataPtr + startPos, chunkLen);
        
        // CRITICAL: Increased delay between chunks to ensure BLE stack processes each chunk
        // BLE notifications are queued, but we need to give the stack time to send them
        // First chunk needs extra time to establish the connection state
        if (chunkNum == 1) {
            vTaskDelay(pdMS_TO_TICKS(50));  // Extra delay for first chunk
        } else {
            vTaskDelay(pdMS_TO_TICKS(30));  // Standard delay for subsequent chunks
        }
    }
    
    // Removed final log to avoid potential memory issues - function should complete silently
}

void BleAdapter::streamFileData(const uint8_t* header, size_t headerSize, File& file, size_t fileSize) {
    if (!deviceConnected || !pTxCharacteristic) return;
    
    // Calculate total message size and chunks
    size_t totalMessageSize = headerSize + fileSize;
    uint8_t chunkId = esp_random() % 255; // Random chunk ID
    uint8_t totalChunks = (totalMessageSize + MAX_CHUNK_SIZE - 1) / MAX_CHUNK_SIZE;
    
    // Reduced logging to avoid memory allocation - use ESP_LOGD for detailed info
    ESP_LOGD(TAG, "Streaming file: totalSize=%zu, headerSize=%zu, fileSize=%zu, totalChunks=%d", 
             totalMessageSize, headerSize, fileSize, totalChunks);
    
    // Buffer for reading file parts
    static uint8_t readBuffer[MAX_CHUNK_SIZE];
    
    size_t totalSent = 0;
    uint8_t chunkNum = 1;
    
    // First chunk: header + first part of file
    size_t firstChunkDataSize = (totalMessageSize > MAX_CHUNK_SIZE) ? 
                                 (MAX_CHUNK_SIZE - headerSize) : fileSize;
    
    // Create first chunk buffer (header + first file part)
    static uint8_t firstChunkBuffer[MAX_CHUNK_SIZE];
    memcpy(firstChunkBuffer, header, headerSize);
    
    if (firstChunkDataSize > 0) {
        size_t bytesRead = file.read(firstChunkBuffer + headerSize, firstChunkDataSize);
        if (bytesRead != firstChunkDataSize) {
            ESP_LOGE(TAG, "Failed to read first chunk: %zu/%zu bytes", bytesRead, firstChunkDataSize);
            return;
        }
        totalSent += bytesRead;
    }
    
    // Send first chunk (sendSingleChunk waits for BLE confirmation)
    sendSingleChunk(chunkId, chunkNum, totalChunks, (const char*)firstChunkBuffer, headerSize + (totalSent > 0 ? firstChunkDataSize : 0));
    chunkNum++;
    
    // Stream remaining file data in chunks
    while (file.available() && totalSent < fileSize) {
        size_t bytesToRead = (fileSize - totalSent > MAX_CHUNK_SIZE) ? MAX_CHUNK_SIZE : (fileSize - totalSent);
        size_t bytesRead = file.read(readBuffer, bytesToRead);
        
        if (bytesRead == 0) {
            ESP_LOGW(TAG, "Read 0 bytes at offset %zu", totalSent);
            break;
        }
        
        // Check heap before sending
        size_t freeHeap = ESP.getFreeHeap();
        if (freeHeap < 10000) {
            ESP_LOGW(TAG, "Low heap: %zu bytes", freeHeap);
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        
        // Send this chunk (waits for BLE confirmation)
        sendSingleChunk(chunkId, chunkNum, totalChunks, (const char*)readBuffer, bytesRead);
        totalSent += bytesRead;
        chunkNum++;
        
        // Yield to other tasks
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    
    ESP_LOGD(TAG, "File streamed: %zu bytes in %d chunks", totalSent, chunkNum - 1);
}

void BleAdapter::sendSingleChunk(uint8_t chunkId, uint8_t chunkNum, uint8_t totalChunks, const char* chunkData, uint16_t dataLen) {
    if (!deviceConnected || !pTxCharacteristic) return;
    
    // Limit data length to MAX_CHUNK_SIZE
    if (dataLen > MAX_CHUNK_SIZE) {
        dataLen = MAX_CHUNK_SIZE;
    }
    
    uint16_t packetSize = PACKET_HEADER_SIZE + dataLen + 1; // +1 for checksum
    
    // CRITICAL: BLE notify has a hard limit of 509 bytes
    // Ensure packet size doesn't exceed this limit
    const uint16_t BLE_NOTIFY_MAX_SIZE = 509;
    if (packetSize > BLE_NOTIFY_MAX_SIZE) {
        // Reduce data length to fit within BLE limit
        dataLen = BLE_NOTIFY_MAX_SIZE - PACKET_HEADER_SIZE - 1;
        packetSize = PACKET_HEADER_SIZE + dataLen + 1;
        ESP_LOGW(TAG, "Packet size exceeds BLE limit, reducing to %d bytes", packetSize);
    }
    
    // Use static buffer instead of VLA (Variable Length Array)
    // VLA on stack is dangerous on ESP32 with limited stack size
    static const size_t MAX_PACKET_SIZE = PACKET_HEADER_SIZE + MAX_CHUNK_SIZE + 1;
    static uint8_t packetBuffer[MAX_PACKET_SIZE];
    
    // CRITICAL: Acquire mutex to protect static buffer from concurrent access
    // (sendSingleChunk can be called from Core 0 BLE task and Core 1 bruter task)
    if (xSemaphoreTake(sendChunkMutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to acquire sendChunkMutex, dropping chunk %d/%d", chunkNum, totalChunks);
        return;
    }
    
    // Validate packet size
    if (packetSize > MAX_PACKET_SIZE) {
        ESP_LOGE(TAG, "Packet size %d exceeds maximum %zu", packetSize, MAX_PACKET_SIZE);
        xSemaphoreGive(sendChunkMutex);
        return;
    }
    
    uint8_t* packet = packetBuffer; // Use static buffer
    
    // Log first chunk to debug missing chunk issue
    if (chunkNum == 1) {
        ESP_LOGI(TAG, "Sending FIRST chunk: chunkId=%d, chunkNum=%d/%d, dataLen=%d, packetSize=%d", 
                 chunkId, chunkNum, totalChunks, dataLen, packetSize);
    }
    
    packet[0] = MAGIC_BYTE;        // Magic byte
    packet[1] = 0x01;             // Type: data
    packet[2] = chunkId;          // Chunk ID
    packet[3] = chunkNum;         // Chunk number
    packet[4] = totalChunks;       // Total chunks
    packet[5] = dataLen & 0xFF;           // Data length (low byte)
    packet[6] = (dataLen >> 8) & 0xFF;    // Data length (high byte)
    
    // Copy data using memcpy (faster and no stack allocation for loop counter)
    memcpy(packet + 7, chunkData, dataLen);
    
    // Calculate checksum
    packet[7 + dataLen] = calculateChecksum(packet, packetSize - 1);
    
    // Log first chunk data preview for debugging
    if (chunkNum == 1 && dataLen > 0) {
        ESP_LOGI(TAG, "First chunk first byte: 0x%02X, magic: 0x%02X", 
                 chunkData[0], packet[0]);
    }
    
    pTxCharacteristic->setValue(packet, packetSize);
    pTxCharacteristic->notify();
    
    if (chunkNum == 1) {
        ESP_LOGI(TAG, "First chunk notify() called, packetSize=%d", packetSize);
    }
    
    // Release mutex before delay
    xSemaphoreGive(sendChunkMutex);
    
    // CRITICAL: Increased delay to allow BLE stack to process and send the notification
    // BLE notifications are asynchronous and need time to be queued and transmitted
    // This is especially important for the first chunk which may need connection setup
    vTaskDelay(pdMS_TO_TICKS(10));
}

uint8_t BleAdapter::calculateChecksum(const uint8_t *data, size_t len) {
    uint8_t checksum = 0;
    for (size_t i = 0; i < len; i++) {
        checksum ^= data[i];
    }
    return checksum;
}

// Command handlers (same implementation as WebAdapter)


void BleAdapter::notifyError(const char *errorMsg) {
    notify("Error", errorMsg);
}

bool BleAdapter::moduleExists(uint8_t module) {
    return module >= 0 && module < CC1101_NUM_MODULES;
}


void BleAdapter::cleanupOldUploads() {
    uint32_t now = millis();
    auto it = fileUploads.begin();
    while (it != fileUploads.end()) {
        if (now - it->second.timestamp > 60000) { // 60 seconds timeout for uploads
            if (it->second.isActive && it->second.file) {
                it->second.file.close();
            }
            it = fileUploads.erase(it);
        } else {
            ++it;
        }
    }
}

bool BleAdapter::handleUploadChunk(uint8_t chunkId, uint8_t chunkNum, uint8_t totalChunks, uint8_t *payload, size_t payloadLength) {
    ESP_LOGD(TAG, "handleUploadChunk: chunkId=%d, chunkNum=%d/%d, payloadLength=%zu", chunkId, chunkNum, totalChunks, payloadLength);

    // Serialize this chunk's SD work against every other SD user (see SdLock note
    // above). RAII: released on every return path below.
    SdLock sdLock;
    
    // Check if this is the first chunk (initialization)
    if (chunkNum == 1) {
        if (payloadLength < 3) { // Need at least: messageType(1) + pathLength(1) + pathType(1)
            ESP_LOGE(TAG, "Upload chunk too short: %zu bytes", payloadLength);
            notifyError("Upload command too short");
            return false;
        }
        
        uint8_t messageType = payload[0];
        if (messageType != 0x0D) {
            return false; // Not an upload command
        }
        
        uint8_t pathLength = payload[1];
        uint8_t pathType = payload[2];
        
        if (payloadLength < 3 + pathLength) {
            ESP_LOGE(TAG, "Upload path length mismatch: expected %d, got %zu", 3 + pathLength, payloadLength);
            notifyError("Upload path length mismatch");
            return false;
        }
        
        // Extract path
        const char* path = reinterpret_cast<const char*>(payload + 3);
        
        // Build full path — pathType 4 uses LittleFS root, 5 uses SD root, 0-3 use SD /DATA/...
        char fullPath[256];
        if (pathType == 4) {
            // LittleFS internal storage
            fullPath[0] = '/';
            fullPath[1] = '\0';
        } else if (pathType == 5) {
            // SD card root — no /DATA/ prefix
            fullPath[0] = '/';
            fullPath[1] = '\0';
        } else {
            strcpy(fullPath, "/DATA/");
            switch (pathType) {
                case 0: strcat(fullPath, "RECORDS"); break;
                case 1: strcat(fullPath, "SIGNALS"); break;
                case 2: strcat(fullPath, "PRESETS"); break;
                case 3: strcat(fullPath, "TEMP"); break;
                default: strcat(fullPath, "RECORDS"); break;
            }
        }
        
        // Never let prefix + '/' + path overrun fullPath (path can be up to 255 bytes).
        if (strlen(fullPath) + 1 + pathLength >= sizeof(fullPath)) {
            ESP_LOGE(TAG, "Upload path too long: %d bytes", pathLength);
            notifyError("Upload path too long");
            return false;
        }

        if (pathLength > 0) {
            // pathType 4 (LittleFS root) and 5 (SD root) already end with '/'
            if (pathType != 4 && pathType != 5) strcat(fullPath, "/");
            if (path[0] == '/') {
                strncat(fullPath, path + 1, pathLength - 1);
            } else {
                strncat(fullPath, path, pathLength);
            }
        } else {
            if (pathType != 4 && pathType != 5) strcat(fullPath, "/");
        }
        
        ESP_LOGI(TAG, "Starting file upload: %s (pathType=%d)", fullPath, pathType);
        
        // Ensure parent directories exist (recursive mkdir)
        // SD/LittleFS mkdir() is NOT recursive — we must create each level
        fs::FS& fs = (pathType == 4) ? (fs::FS&)LittleFS : (fs::FS&)SD;
        {
            char dirBuf[256];
            strncpy(dirBuf, fullPath, sizeof(dirBuf) - 1);
            dirBuf[sizeof(dirBuf) - 1] = '\0';
            for (size_t i = 1; i < strlen(dirBuf); i++) {
                if (dirBuf[i] == '/') {
                    char saved = dirBuf[i];
                    dirBuf[i] = '\0';
                    if (!fs.exists(dirBuf)) {
                        fs.mkdir(dirBuf);
                        ESP_LOGD(TAG, "Created parent dir: %s", dirBuf);
                    }
                    dirBuf[i] = saved;
                }
            }
        }
        
        // Create/truncate the file, then CLOSE it immediately. Do NOT hold the
        // File handle across chunks: a handle kept in the static map between
        // separate command invocations does not reliably flush to SD (the write
        // "succeeds" but nothing lands on the card). Each data chunk re-opens in
        // append mode and closes, the same one-shot pattern saveRawCapture uses.
        {
            File file = fs.open(fullPath, FILE_WRITE);
            if (!file) {
                ESP_LOGE(TAG, "Failed to open file for upload: %s", fullPath);
                notifyError("Failed to open file for upload");
                return false;
            }
            file.close();
        }

        // Initialize upload state (path + progress only; no held handle).
        FileUploadState uploadState;
        uploadState.totalChunks = totalChunks;
        uploadState.receivedChunks = 1;
        uploadState.timestamp = millis();
        uploadState.isActive = true;
        uploadState.fsPtr = &fs;
        strncpy(uploadState.filePath, fullPath, sizeof(uploadState.filePath) - 1);
        uploadState.filePath[sizeof(uploadState.filePath) - 1] = '\0';

        fileUploads[chunkId] = uploadState;

        // First chunk contains command header - skip it, no data to write
        ESP_LOGI(TAG, "Upload initialized: %s, totalChunks=%d", fullPath, totalChunks);
        return true;
    } else {
        // Subsequent chunks - write data directly to file
        auto it = fileUploads.find(chunkId);
        if (it == fileUploads.end()) {
            ESP_LOGE(TAG, "Upload chunk received for unknown chunkId: %d", chunkId);
            return false;
        }
        
        FileUploadState& uploadState = it->second;
        if (!uploadState.isActive || uploadState.fsPtr == nullptr) {
            ESP_LOGE(TAG, "Upload state invalid for chunkId: %d", chunkId);
            return false;
        }

        // Chunks must arrive in order with no gaps; a missing chunk would leave a corrupt
        // file that still reports success. Abort the upload loudly instead.
        if (chunkNum != uploadState.receivedChunks + 1) {
            ESP_LOGE(TAG, "Upload chunk out of sequence for %s: got %d, expected %d",
                     uploadState.filePath, chunkNum, uploadState.receivedChunks + 1);
            uploadState.file.close();
            uploadState.isActive = false;
            fileUploads.erase(it);
            notifyError("Upload chunk missing or out of order");
            return true;  // consumed: don't fall through to the generic command path
        }

        // Re-open in append mode, write this chunk, close. Opening and closing
        // per chunk is what makes the data actually reach the SD card.
        File f = uploadState.fsPtr->open(uploadState.filePath, FILE_APPEND);
        if (!f) {
            ESP_LOGE(TAG, "Upload append-open failed: %s", uploadState.filePath);
            uploadState.isActive = false;
            fileUploads.erase(it);
            notifyError("Failed to re-open file for upload chunk");
            return false;
        }
        size_t bytesWritten = f.write(payload, payloadLength);
        f.close();
        if (bytesWritten != payloadLength) {
            ESP_LOGE(TAG, "Failed to write chunk %d: wrote %zu/%zu bytes", chunkNum, bytesWritten, payloadLength);
            uploadState.isActive = false;
            fileUploads.erase(it);
            notifyError("Failed to write chunk to file");
            return false;
        }
        
        uploadState.receivedChunks++;
        uploadState.timestamp = millis();
        
        ESP_LOGD(TAG, "Upload chunk %d/%d written: %zu bytes", chunkNum, uploadState.totalChunks, bytesWritten);
        
        // Check if all chunks received
        if (chunkNum >= totalChunks) {
            size_t fileSize = 0;
            {
                File rf = uploadState.fsPtr->open(uploadState.filePath, FILE_READ);
                if (rf) { fileSize = rf.size(); rf.close(); }
            }
            uploadState.isActive = false;
            
            ESP_LOGI(TAG, "Upload completed: %s, %d chunks, %zu bytes", 
                     uploadState.filePath, uploadState.receivedChunks, fileSize);
            
            // Send success response
            String response;
            response.reserve(200);
            response = "{\"action\":\"upload\",\"success\":true,\"path\":\"";
            response += uploadState.filePath;
            response += "\",\"size\":";
            response += String((unsigned)fileSize);
            response += ",\"exists\":";
            response += uploadState.fsPtr->exists(uploadState.filePath) ? "true" : "false";
            response += ",\"chunks\":";
            response += String(uploadState.receivedChunks);
            response += "}";
            
            clients.enqueueMessage(NotificationType::FileSystem, response.c_str());
            
            fileUploads.erase(it);
        }
        
        return true;
    }
}

// Dedicated inbound command processor — keeps heavy command work (SD/SPI/CC1101) off the
// NimBLE host task so the BLE link is never starved. See InboundMsg/onWrite (stability fix).
void BleAdapter::submitSerialCommand(const uint8_t* data, size_t len) {
    // Mirror the BLE onWrite path: copy and hand to the inbound worker so the
    // command (including multi-chunk SD uploads) runs in the task context whose
    // SD/SPI writes actually persist. Falls back to inline only before init.
    if (inboundQueue != nullptr) {
        uint8_t* buf = (uint8_t*)malloc(len);
        if (buf != nullptr) {
            memcpy(buf, data, len);
            InboundMsg msg{ buf, (uint16_t)len, true };
            if (xQueueSend(inboundQueue, &msg, pdMS_TO_TICKS(2000)) != pdTRUE) {
                free(buf);
                ESP_LOGE(TAG, "Inbound queue full, dropping %u serial bytes",
                         static_cast<unsigned>(len));
            }
            return;
        }
        ESP_LOGE(TAG, "malloc failed for serial inbound %u bytes",
                 static_cast<unsigned>(len));
        return;
    }
    // Pre-init fallback: process inline on the caller (serial) task.
    setSerialCommand(true);
    processBinaryData(const_cast<uint8_t*>(data), len);
}

void BleAdapter::inboundTask(void* arg) {
    BleAdapter* self = static_cast<BleAdapter*>(arg);
    InboundMsg msg;
    for (;;) {
        if (xQueueReceive(inboundQueue, &msg, portMAX_DELAY) == pdTRUE) {
            if (msg.data != nullptr) {
                // Route the response to the origin (serial vs BLE) of THIS message.
                self->setSerialCommand(msg.serial);
                self->processBinaryData(msg.data, msg.len);
                free(msg.data);
            }
        }
    }
}

// Server callbacks implementation
void BleAdapter::ServerCallbacks::onConnect(NimBLEServer* pServer) {
    instance->deviceConnected = true;
    ESP_LOGI(TAG, "BLE Client connected");
}

// BLE stability fix: negotiate stable connection parameters immediately on connect.
// Without this, the link uses whatever the central proposes and can renegotiate into
// parameters that drop with CONNECTION_TIMEOUT on Android. Values: connection interval
// 30-50 ms (24-40 * 1.25 ms), slave latency 0, supervision timeout 6 s (600 * 10 ms).
void BleAdapter::ServerCallbacks::onConnect(NimBLEServer* pServer, ble_gap_conn_desc* desc) {
    instance->deviceConnected = true;
    pServer->updateConnParams(desc->conn_handle, 24, 40, 0, 600);
    ESP_LOGI(TAG, "BLE conn params requested: interval 30-50ms, latency 0, supervision 6s");
}

void BleAdapter::ServerCallbacks::onDisconnect(NimBLEServer* pServer) {
    instance->deviceConnected = false;
    ESP_LOGI(TAG, "BLE Client disconnected");

    // SAFETY AUTO-STOP: the app is the spam controller. If the BLE link drops while a
    // broadcast is running, stop it — otherwise BLE name/Fast-Pair spam runs forever with
    // no off switch short of a reboot (observed: Fast Pair popups persisting across
    // sessions). The app's STOP (0x75) is the normal stop; this is the guarantee that a
    // dropped/closed app can never leave spam running. EXCEPTION: a WiFi SSID session
    // intentionally tears NimBLE down
    // (which fires this callback) and manages its own lifecycle + clean reboot — never
    // abort that here, or starting WiFi spam would immediately kill itself.
    bool wifiSession = SpamModule::isRunning() && (SpamModule::mode() & SpamModule::MODE_WIFI);
    if (!wifiSession) {
        if (BleSpamModule::isRunning()) BleSpamModule::stop();
        if (SpamModule::isRunning())    SpamModule::stop();
    }

    // Restart advertising with a FORCED clean rebuild. A prior spam session raw-set the advert
    // payload (e.g. Fast Pair service data) via ble_gap_adv_set_data, leaving NimBLE's
    // m_advDataSet=true; a plain restart would re-air that stale spoof payload on our real
    // address — triggering pairing popups AND hiding our 6e400001 service so the app can't
    // find us to reconnect. setScanResponse(true) flips m_advDataSet=false so start() rebuilds
    // the real name + service fields.
    vTaskDelay(pdMS_TO_TICKS(500));
    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    if (adv) { adv->setScanResponse(true); adv->start(); }
    else     { NimBLEDevice::startAdvertising(); }
    ESP_LOGI(TAG, "NimBLE Advertising restarted (clean rebuild)");
}

// Characteristic callbacks implementation
void BleAdapter::CharacteristicCallbacks::onWrite(NimBLECharacteristic* pCharacteristic) {
    // NimBLE getValue() returns NimBLEAttValue with direct byte access
    NimBLEAttValue val = pCharacteristic->getValue();
    size_t len = val.length();
    
    if (len > 0) {
        ESP_LOGD(TAG, "BLE Data received, len=%u", static_cast<unsigned>(len));

        // Small hex preview for short payloads to aid debugging (<=16 bytes)
        if (len <= 16) {
            char hexPreview[3 * 16 + 1] = {0};
            for (size_t i = 0; i < len; ++i) {
                snprintf(hexPreview + i * 3, 4, "%02X ", val.data()[i]);
            }
            ESP_LOGI(TAG, "BLE payload preview (%u bytes): %s", static_cast<unsigned>(len), hexPreview);
        }

        // BLE stability fix: do NOT process on the NimBLE host task. Blocking SD/SPI/CC1101
        // work here stalls the stack, the link misses connection events and Android drops it
        // with CONNECTION_TIMEOUT. Copy the payload and hand it to the inbound worker task.
        if (BleAdapter::inboundQueue != nullptr) {
            uint8_t* buf = (uint8_t*)malloc(len);
            if (buf != nullptr) {
                memcpy(buf, val.data(), len);
                BleAdapter::InboundMsg msg{ buf, (uint16_t)len, false };
                // Queue full = the worker is behind (e.g. slow SD write). Wait briefly instead of
                // dropping: this delays the write response, so the phone backs off (flow control).
                // A silently dropped upload chunk would otherwise corrupt the file on the SD card.
                if (xQueueSend(BleAdapter::inboundQueue, &msg, pdMS_TO_TICKS(2000)) != pdTRUE) {
                    free(buf);
                    ESP_LOGE(TAG, "Inbound queue full, dropping %u bytes", static_cast<unsigned>(len));
                    adapter->notifyError("Inbound queue full, packet dropped");
                }
            } else {
                ESP_LOGE(TAG, "malloc failed for inbound %u bytes", static_cast<unsigned>(len));
            }
        } else {
            // Fallback (pre-init): process inline
            adapter->processBinaryData(const_cast<uint8_t*>(val.data()), len);
        }
    }
}
