/********************************************************************
 * BitChat BLE client – ESP32 (Bluedroid/Arduino)
 * ---------------------------------------------------------------
 * - Scans for peripherals advertising the BitChat service UUID
 * - Connects, subscribes to notifications
 * - Immediately performs *handshake* step 1: KEY_EXCHANGE
 *   ▸ builds a 118‑byte packet that contains 96 random bytes
 *     (mocked public‑key bundle) as the payload
 *   ▸ broadcasts it (recipient = FF..FF)
 * - Simply echoes any incoming data back (demo)
 *
 * NOTE: `mock_get_combined_public_key()` returns 96 cryptographically
 *       random bytes using `esp_random()` – replace with your real
 *       key‑bundle generator later.
 ********************************************************************/
#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <BitchatPacket.hpp>
#include <Generate25519key.hpp> // still used by echo demo (can remove)
#include <array>
#include <vector>

/* ──────────────────────── Constants ─────────────────────────── */
static const BLEUUID SERVICE_UUID("F47B5E2D-4A9E-4C5A-9B3F-8E1D2C3A4B5C");
static const BLEUUID CHAR_UUID   ("A1B2C3D4-E5F6-4A5B-8C9D-0E1F2A3B4C5D");
static const std::string PEER_ID = "abcdefgh";   // 8‑byte ASCII hex
static const std::array<uint8_t, 8> BROADCAST_ID = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};

/* ──────────────────────── Globals ───────────────────────────── */
static BLERemoteCharacteristic *g_remoteChar = nullptr;
static BLEAddress g_targetAddr((uint8_t*)"\0\0\0\0\0\0");
static bool g_doConnect = false;
static bool g_connected = false;

uint64_t g_timestamp = 0;

/* Mock – returns 96 random bytes (replace with real key bundle) */
static std::array<uint8_t,96> mock_get_combined_public_key()
{
    std::array<uint8_t,96> buf{};
    for (auto &b : buf) b = static_cast<uint8_t>(esp_random() & 0xFF);
    return buf;
}

/* Utility: get ms since boot as 64‑bit */
static uint64_t now_ms() { return static_cast<uint64_t>(esp_timer_get_time() / 1000ULL); }

/* ──────────────────────── Handshake helpers ─────────────────── */
static void send_key_exchange()
{       
    Serial.println("\n[Handshake] Sending KEY_EXCHANGE packet …");
    if (!g_remoteChar || !g_remoteChar->canWriteNoResponse()) return;

    while(!g_timestamp){
        Serial.println("(waiting for timestamp)");
        delay(50);
    }

    /* 1. Build payload (96 B) */
    const auto keyBundle = mock_get_combined_public_key();
    
    Serial.println("Building packet …");
    /* 2. Fill BitChat packet struct */
    BitchatPacket pkt{};
    pkt.version = 1;
    pkt.type    = 0x02;          // MessageType::KEY_EXCHANGE
    pkt.ttl     = 7;             // default mesh TTL
    pkt.timestamp = g_timestamp;
    pkt.isCompressed = false;
    pkt.hasRecipient = true;     // broadcast field present
    pkt.hasSignature = false;    // key‑exchange packets are unsigned

    memcpy(pkt.senderID, PEER_ID.data(), 8);
    pkt.recipientID.clear();     // no recipient ID
    pkt.recipientID.reserve(8);
    pkt.recipientID.assign(BROADCAST_ID.begin(), BROADCAST_ID.end());
    pkt.payload.reserve(96);
    pkt.payload.assign(keyBundle.begin(), keyBundle.end());
    
    
    Serial.printf("Serializing packet");
    /* 3. Serialize & send */
    const std::vector<uint8_t> blob = BitchatPacketSerializer::serialize(pkt);
    uint8_t *blobData = new uint8_t[blob.size()];
    std::copy(blob.begin(), blob.end(), blobData);
    size_t blobSize = blob.size();

    Serial.printf("[Handshake] (%u bytes)\n", (unsigned)blobSize);
    Serial.printf("[Handshake] Packet content: ");
    for (size_t i = 0; i < blob.size(); ++i)
        Serial.printf("%02X ", blob[i]);
    Serial.println();

    Serial.println("[Handshake] Writing to characteristic …");

    Serial.printf("[Handshake] Can write? %s\n", g_remoteChar->canWriteNoResponse() ? "yes" : "no");

    g_remoteChar->writeValue(blobData, blobSize, false);

    Serial.println("[Handshake] Done writing to characteristic");

    delete[] blobData; // clean up
    Serial.printf("[Handshake] Sent KEY_EXCHANGE (%u bytes payload)\n", (unsigned)pkt.payload.size());
    Serial.printf("[Handshake] Packet size: %u bytes\n", (unsigned)blobSize);
    Serial.printf("[Handshake] Packet content: ");
    for (size_t i = 0; i < blob.size(); ++i)
        Serial.printf("%02X ", blob[i]);
    Serial.println();

    Serial.printf("\n[Handshake] Sent KEY_EXCHANGE (%u bytes payload)\n", (unsigned)keyBundle.size());

    /* -------------------------name announcement----------------------------- */
    BitchatPacket namePkt{};
    namePkt.version = 1;
    namePkt.type    = 0x01;          // MessageType::NAME_ANN
    namePkt.ttl     = 7;             // default mesh TTL
    namePkt.timestamp = g_timestamp;
    namePkt.isCompressed = false;
    namePkt.hasRecipient = false;     // broadcast field present
    namePkt.hasSignature = false;    // name packets are unsigned
    memcpy(namePkt.senderID, PEER_ID.data(), 8);
    namePkt.recipientID.clear();     // no recipient ID
    namePkt.payload.reserve(8);

    const char* myName = "bitchat-relay"; // replace with your name
    namePkt.payload.assign(myName, myName + strlen(myName)); // 12 bytes, including null terminator

    const std::vector<uint8_t> nameBlob = BitchatPacketSerializer::serialize(namePkt);
    uint8_t *nameBlobData = new uint8_t[nameBlob.size()];
    std::copy(nameBlob.begin(), nameBlob.end(), nameBlobData);
    size_t nameBlobSize = nameBlob.size();

    Serial.printf("[Handshake] Sending NAME_ANNOUNCEMENT (%u bytes)\n", (unsigned)nameBlobSize);
    Serial.printf("[Handshake] Packet content: ");
    for (size_t i = 0; i < nameBlob.size(); ++i)
        Serial.printf("%02X ", nameBlob[i]);
    Serial.println();

    g_remoteChar->writeValue(nameBlobData, nameBlobSize, false);

    Serial.println("[Handshake] Done sending NAME_ANNOUNCEMENT");

    BitchatPacket messagePacket{};
    messagePacket.version = 1;
    messagePacket.type = 0x04; // MessageType::MESSAGE
    messagePacket.ttl = 7; // default mesh TTL
    messagePacket.timestamp = g_timestamp;
    messagePacket.isCompressed = false;
    messagePacket.hasRecipient = false; // broadcast field present
    messagePacket.hasSignature = false; // message packets are unsigned

    const char * messageContent = "Hello, I am a bitchat relay client! I carry messages between peers.";
    messagePacket.payload.assign(messageContent, messageContent + strlen(messageContent));

    std::vector<uint8_t> messageBlob = BitchatPacketSerializer::serialize(messagePacket);
    uint8_t *messageBlobData = new uint8_t[messageBlob.size()];
    std::copy(messageBlob.begin(), messageBlob.end(), messageBlobData);
    size_t messageBlobSize = messageBlob.size();

    g_remoteChar->writeValue(messageBlobData, messageBlobSize, false);

    Serial.println("[Handshake] Done sending MESSAGE");

    delete[] messageBlobData; // clean up
}


/* ──────────────────────── Advertised‑device callback ───────── */
class AdvertisedDeviceCB : public BLEAdvertisedDeviceCallbacks
{
    void onResult(BLEAdvertisedDevice dev) override
    {
        Serial.printf("Found %s RSSI %d\n", dev.getAddress().toString().c_str(), dev.getRSSI());
        if (dev.haveServiceUUID() && dev.isAdvertisingService(SERVICE_UUID))
        {
            
            Serial.println("→ BitChat service found – stopping scan");
            g_targetAddr = dev.getAddress();
            g_doConnect  = true;
            BLEDevice::getScan()->stop();
        }
    }
};

/* ──────────────────────── Notification callback ───────────── */
static void notifyCB(BLERemoteCharacteristic*, uint8_t* data, size_t len, bool)
{
    Serial.printf("RX %u B:", (unsigned)len);
    for (size_t i=0;i<len;++i) Serial.printf(" %02X", data[i]);
    Serial.println();

    BitchatPacket pkt;
    BitchatPacketSerializer::deserialize(std::vector<uint8_t>(data, data + len), pkt);
    Serial.printf("Received packet: version=%u type=%u ttl=%u timestamp=%llu\n",
                  pkt.version, pkt.type, pkt.ttl, pkt.timestamp);

    g_timestamp = pkt.timestamp; // update global timestamp
}

/* ──────────────────────── Connect to peripheral ────────────── */
static bool connectToPeer()
{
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
    g_remoteChar = svc->getCharacteristic(CHAR_UUID);
    if (!g_remoteChar) { Serial.println("Char not found"); return false; }

    Serial.printf("Found characteristic %s\n", g_remoteChar->getUUID().toString().c_str());
    if (g_remoteChar->canNotify()) g_remoteChar->registerForNotify(notifyCB);

    Serial.println("Beginning key exchange …");
    /* ---- HANDSHAKE: send key‑exchange immediately ---- */
    send_key_exchange();

    Serial.println("✓ Connected – waiting for data …");
    return true;
}

/* ──────────────────────── Arduino setup / loop ─────────────── */
void setup()
{
    Serial.begin(115200);
    delay(1000);
    Serial.println("\n=== BitChat ESP32 client ===");

    BLEDevice::init("");              // no local name
    BLEDevice::setPower(ESP_PWR_LVL_P9);

    BLEScan *scan = BLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(new AdvertisedDeviceCB());
    scan->setActiveScan(true);
    scan->setInterval(1000);
    scan->setWindow(500);
    scan->start(0, false);             // continuous

    Serial.println("Scanning …");
}

void loop()
{
    if (g_doConnect && !g_connected)
    {
        g_connected = connectToPeer();
        g_doConnect = false;
        if (!g_connected)
        {
            BLEDevice::getScan()->start(0, false); // resume scan
        }
    }
    // notifications handled in ISR
}
