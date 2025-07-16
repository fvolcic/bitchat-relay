#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <BitchatPacket.hpp>
#include <Generate25519key.hpp> // still used by echo demo (can remove)
#include <array>
#include <vector>
#include <queue>
#include <mutex>
#include <thread>

static const BLEUUID SERVICE_UUID("F47B5E2D-4A9E-4C5A-9B3F-8E1D2C3A4B5C");
static const BLEUUID CHAR_UUID   ("A1B2C3D4-E5F6-4A5B-8C9D-0E1F2A3B4C5D");
static std::string PEER_ID = "abcdefgh";   // 8‑byte ASCII hex

static uint64_t g_timestamp = 0; // Global timestamp for packets

// Keep track of all current connections
static constexpr size_t MAX_CLIENTS = 8; // Maximum number of BLE clients
static std::mutex g_clientsMutex; // Mutex to protect access to g_clients
static std::map<std::string, BLEClient*> g_clients; // map sender ID to BLEClient

static std::mutex g_packetQueueMutex; // Mutex to protect access to g_packetQueue
static std::queue<BitchatPacket> g_packetQueue;

TaskHandle_t g_packetProcessingTask;

static std::mutex g_scanQueueMutex; // Mutex to protect access to g_scanQueue
static std::queue<BLEAddress> g_scanQueue; // Queue for scan results

/*_______________________utils______________________________*/
static std::array<uint8_t, 96> mock_get_combined_public_key()
{
    std::array<uint8_t, 96> buf{};
    for (auto &b : buf) b = static_cast<uint8_t>(esp_random() & 0xFF);
    return buf;
}

/*
* Utility: get ms since boot as 64‑bit
*/
static void packetProcessingTask(void* arg)
{
    while (true) {
        std::unique_lock<std::mutex> lock(g_clientsMutex);
        if(g_packetQueue.empty()) {
            lock.unlock();
            vTaskDelay(100 / portTICK_PERIOD_MS); // Wait for new packets
            continue;
        }

        BitchatPacket packet = g_packetQueue.front();
        g_packetQueue.pop();

        lock.unlock();

        // Process the packet and send it
        std::string recipientID(packet.recipientID.begin(), packet.recipientID.end());
        auto it = g_clients.find(recipientID);
        if(it != g_clients.end()) {
            BLEClient* client = it->second;
            if (client && client->isConnected()) {
                Serial.printf("Sending packet to %s\n", recipientID.c_str());
                std::vector<uint8_t> serializedPacket = BitchatPacketSerializer::serialize(packet);
                client->setValue(SERVICE_UUID, CHAR_UUID, std::string(serializedPacket.begin(), serializedPacket.end()));
                Serial.printf("Successfully sent packet of size to %s\n", recipientID.c_str());

                // release the lock before sending
                lock.unlock();
                continue;
            } else {
                // Remove the disconnected client
                Serial.printf("Client %s disconnected, removing from list\n", recipientID.c_str());
                delete client; // Clean up the client object
                g_clients.erase(it); // Remove from the map
            }
        }

        // send the packet to all clients
        for(auto &client : g_clients) {
            if (client.second && client.second->isConnected()) {
                Serial.printf("Sending packet to %s\n", client.first.c_str());
                std::vector<uint8_t> serializedPacket = BitchatPacketSerializer::serialize(packet);
                client.second->setValue(SERVICE_UUID, CHAR_UUID, std::string(serializedPacket.begin(), serializedPacket.end()));
                Serial.printf("Successfully sent packet of size %zu to %s\n", serializedPacket.size(), client.first.c_str());
            } else {
                Serial.printf("Client %s disconnected, removing from list\n", client.first.c_str());
                delete client.second; // Clean up the client object
                g_clients.erase(client.first); // Remove from the map
            }
        }

        // release the lock after processing
        lock.unlock();
    }
}

/**
 * Add a packet to the processing queue.
 * This function is thread-safe and can be called from any thread.
 */
static void addPacketToQueue(const BitchatPacket& packet) {
    std::lock_guard<std::mutex> lock(g_packetQueueMutex);
    g_packetQueue.push(packet);
    Serial.printf("Packet added to queue, size: %zu\n", g_packetQueue.size());
}

static void handleAnnouncement(BitchatPacket& packet) {
    Serial.printf("Handling announcement packet from %s\n", std::string(packet.senderID, packet.senderID + sizeof(packet.senderID)).c_str());
}

static void handleKeyExchange(BitchatPacket& packet) {
    Serial.printf("Handling key exchange packet from %s\n", std::string(packet.senderID, packet.senderID + sizeof(packet.senderID)).c_str());
    Serial.printf("Key exchange with sender ID: %s\n", std::string(packet.senderID, packet.senderID + sizeof(packet.senderID)).c_str());
}

static void notifyCB(BLERemoteCharacteristic*, uint8_t* data, size_t len, bool)
{
    Serial.printf("RX %u B:", (unsigned)len);
    for (size_t i=0;i<len;++i) Serial.printf(" %02X", data[i]);
    Serial.println();

    BitchatPacket pkt;
    BitchatPacketSerializer::deserialize(std::vector<uint8_t>(data, data + len), pkt);
    Serial.printf("Received packet: version=%u type=%u ttl=%u timestamp=%llu\n",
                  pkt.version, pkt.type, pkt.ttl, pkt.timestamp);

    switch(pkt.type) {
        case BitchatPacketType::ANNOUNCE: // Announcement
            handleAnnouncement(pkt);
            break;
        case BitchatPacketType::KEY_EXCHANGE: // Key Exchange
            handleKeyExchange(pkt);
            break;
        default:
            Serial.printf("Unknown packet type %u\n", pkt.type);
            break;
    }

    g_timestamp = pkt.timestamp; // update global timestamp
}

static bool connectToPeer(BLEAddress g_targetAddr)
{

    // if there are already 8 clients, do not connect
    std::unique_lock<std::mutex> lock(g_clientsMutex);
    if (g_clients.size() >= MAX_CLIENTS) {
        Serial.println("Maximum number of clients reached, cannot connect to new peer.");
        return false;
    }
    lock.unlock();

    BLEClient *client = BLEDevice::createClient();
    Serial.printf("Connecting to %s ...\n", g_targetAddr.toString().c_str());
    if (!client->connect(g_targetAddr))
    {
        Serial.println("❌ Connection failed");
        return false;
    }
    const bool mtuSuccess = client->setMTU(512);

    Serial.printf("Connected to %s (MTU %u)\n", g_targetAddr.toString().c_str(), mtuSuccess ? client->getMTU() : 0);

    Serial.println("Getting services …");
    BLERemoteService *svc = client->getService(SERVICE_UUID);
    if (!svc) { Serial.println("Service not found"); return false; }

    Serial.printf("Found service %s\n", svc->getUUID().toString().c_str());

    Serial.println("Getting characteristic …");
    const auto g_remoteChar = svc->getCharacteristic(CHAR_UUID);
    if (!g_remoteChar) { Serial.println("Char not found"); return false; }

    Serial.printf("Found characteristic %s\n", g_remoteChar->getUUID().toString().c_str());
    if (g_remoteChar->canNotify()) g_remoteChar->registerForNotify(notifyCB);

    Serial.printf("Beginning key exchange for device %s …\n", g_targetAddr.toString().c_str());
    /* ---- HANDSHAKE: send key‑exchange immediately ---- */
    //send_key_exchange();

    Serial.printf("✓ Connected to device %s - waiting for data …\n", g_targetAddr.toString().c_str());

    // Add the client to the map
    std::lock_guard<std::mutex> clientLock(g_clientsMutex);
    std::string peerAddr = g_targetAddr.toString();
    g_clients[peerAddr] = client;

    return true;
}

/* ──────────────────────── Advertised‑device callback ───────── */
class AdvertisedDeviceCB : public BLEAdvertisedDeviceCallbacks
{
    void onResult(BLEAdvertisedDevice dev) override
    {
        Serial.printf("Found %s RSSI %d\n", dev.getAddress().toString().c_str(), dev.getRSSI());
        // check if we are already connected to this device
        std::lock_guard<std::mutex> lock(g_clientsMutex);
        if (g_clients.find(dev.getAddress().toString()) != g_clients.end()) {
            Serial.printf("Already connected to %s, skipping\n", dev.getAddress().toString().c_str());
            return;
        }
        if (dev.haveServiceUUID() && dev.isAdvertisingService(SERVICE_UUID))
        {
            std::lock_guard<std::mutex> lock(g_scanQueueMutex);
            Serial.println("→ BitChat service found -> Will connect");
            g_scanQueue.push(dev.getAddress());
        }
    }
};

static void xScanForPeersTask(void* arg)
{
    BLEScan* pBLEScan = BLEDevice::getScan();
    pBLEScan->setAdvertisedDeviceCallbacks(new AdvertisedDeviceCB());
    pBLEScan->setActiveScan(true);
    
    while (true) {
        Serial.println("Starting BLE scan for peers...");
        pBLEScan->start(1, false); // Scan for 1 second
        Serial.println("BLE scan completed.");
        pBLEScan->stop();

        // Connect to any found devices
        std::lock_guard<std::mutex> lock(g_scanQueueMutex);
        while (!g_scanQueue.empty()) {
            BLEAddress targetAddr = g_scanQueue.front();
            g_scanQueue.pop();
            Serial.printf("Connecting to found device: %s\n", targetAddr.toString().c_str());
            if (connectToPeer(targetAddr)) {
                Serial.println("→ Connected successfully");
            } else {
                Serial.println("→ Connection failed");
            }
        }

        vTaskDelay(5000 / portTICK_PERIOD_MS); // Wait 5 seconds before next scan
    }
}

void setup(){
    Serial.begin(115200); // Initialize serial communication
    delay(1000); // Wait for serial to be ready

    Serial.println("======= Starting BitChat Relay =======");

    // Initialize BLE
    BLEDevice::init("bitchat-relay");
    BLEDevice::setPower(ESP_PWR_LVL_P9); // Set maximum power level

    // Create packet processing task 
    xTaskCreate(packetProcessingTask, "PacketProcessing", 4096, NULL, 1, &g_packetProcessingTask);
    xTaskCreate(xScanForPeersTask, "ScanForPeers", 4096, NULL, 1, NULL);
}

void loop(){
    // Main loop does nothing, all work is done in the packet processing task
    vTaskDelay(1000 / portTICK_PERIOD_MS); // Sleep to reduce CPU usage
}