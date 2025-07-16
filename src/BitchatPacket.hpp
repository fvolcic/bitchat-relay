#ifndef BITCHAT_PACKET_HPP
#define BITCHAT_PACKET_HPP

#include <Arduino.h>
#include <vector>
#include <cstdint>
#include <cstring>

enum BitchatPacketType : uint8_t {
    ANNOUNCE = 0x01,
    KEY_EXCHANGE = 0x02,
    LEAVE = 0x03,
    MESSAGE = 0x04,             // All user messages (private and broadcast)
    FRAGMENT_START = 0x05,
    FRAGMENT_CONTINUE = 0x06,
    FRAGMENT_END = 0x07,
    CHANNEL_ANNOUNCE = 0x08,    // Announce password-protected channel status
    CHANNEL_RETENTION = 0x09,   // Announce channel retention status
    DELIVERY_ACK = 0x0A,        // Acknowledge message received
    DELIVERY_STATUS_REQUEST = 0x0B, // Request delivery status update
    READ_RECEIPT = 0x0C         // Message has been read/viewed
};

class BitchatPacket
{
public:
    uint8_t version;
    uint8_t type;
    uint8_t ttl;
    uint64_t timestamp;
    uint8_t senderID[8];
    std::vector<uint8_t> recipientID;
    std::vector<uint8_t> payload;
    std::vector<uint8_t> signature;
    bool isCompressed;
    bool hasRecipient;
    bool hasSignature;

    BitchatPacket() : version(1), type(0), ttl(0), timestamp(0), isCompressed(false), hasRecipient(false), hasSignature(false)
    {
        memset(senderID, 0, 8);
    }
};

class BitchatPacketSerializer
{
public:
    static constexpr size_t HEADER_SIZE = 13;
    static constexpr size_t SENDER_ID_SIZE = 8;
    static constexpr size_t RECIPIENT_ID_SIZE = 8;
    static constexpr size_t SIGNATURE_SIZE = 64;

    struct Flags {
        static constexpr uint8_t HAS_RECIPIENT = 0x01;
        static constexpr uint8_t HAS_SIGNATURE = 0x02;
        static constexpr uint8_t IS_COMPRESSED = 0x04;
    };

    // Serialize a BitchatPacket to a byte vector
    static std::vector<uint8_t> serialize(const BitchatPacket &packet)
    {
        std::vector<uint8_t> data;
        
        // Try to compress payload if beneficial
        std::vector<uint8_t> payload = packet.payload;
        uint16_t originalPayloadSize = 0;
        bool isCompressed = packet.isCompressed;
        
        if (shouldCompress(payload) && !isCompressed) {
            auto compressedPayload = compress(payload);
            if (!compressedPayload.empty()) {
                originalPayloadSize = static_cast<uint16_t>(payload.size());
                payload = compressedPayload;
                isCompressed = true;
            }
        }
        
        // Header (13 bytes)
        data.push_back(packet.version);
        data.push_back(packet.type);
        data.push_back(packet.ttl);
        
        // Timestamp (8 bytes, big-endian)
        for (int i = 7; i >= 0; --i) {
            data.push_back((packet.timestamp >> (i * 8)) & 0xFF);
        }
        
        // Flags
        uint8_t flags = 0;
        if (packet.hasRecipient) {
            Serial.println("Adding recipient flag");
            flags |= Flags::HAS_RECIPIENT;
            Serial.printf("Flags: %02X\n", flags);
        }
        if (packet.hasSignature) {
            Serial.println("Adding signature flag");
            flags |= Flags::HAS_SIGNATURE;
            Serial.printf("Flags: %02X\n", flags);
        }
        if (isCompressed) {
            Serial.println("Adding compression flag");
            flags |= Flags::IS_COMPRESSED;
            Serial.printf("Flags: %02X\n", flags);
        }
        Serial.printf("Flags: %02X\n", flags);
        data.push_back(flags);
        
        // Payload length (2 bytes, big-endian) - includes original size if compressed
        uint16_t payloadDataSize = payload.size() + (isCompressed ? 2 : 0);
        data.push_back((payloadDataSize >> 8) & 0xFF);
        data.push_back(payloadDataSize & 0xFF);
        
        // SenderID (exactly 8 bytes)
        data.insert(data.end(), packet.senderID, packet.senderID + SENDER_ID_SIZE);
        
        // RecipientID (if present)
        if (packet.hasRecipient) {
            data.insert(data.end(), packet.recipientID.begin(), packet.recipientID.end());
            // Pad to 8 bytes if necessary
            if (packet.recipientID.size() < RECIPIENT_ID_SIZE) {
                data.insert(data.end(), RECIPIENT_ID_SIZE - packet.recipientID.size(), 0);
            }
        }
        
        // Payload (with original size prepended if compressed)
        if (isCompressed && originalPayloadSize > 0) {
            // Prepend original size (2 bytes, big-endian)
            data.push_back((originalPayloadSize >> 8) & 0xFF);
            data.push_back(originalPayloadSize & 0xFF);
        }
        data.insert(data.end(), payload.begin(), payload.end());
        
        // Signature (if present)
        if (packet.hasSignature) {
            data.insert(data.end(), packet.signature.begin(), packet.signature.end());
            // Pad to 64 bytes if necessary
            if (packet.signature.size() < SIGNATURE_SIZE) {
                data.insert(data.end(), SIGNATURE_SIZE - packet.signature.size(), 0);
            }
        }
        
        return data;
    }

    // Deserialize a byte vector to a BitchatPacket
    static bool deserialize(const std::vector<uint8_t> &data, BitchatPacket &packet)
    {
        if (data.size() < HEADER_SIZE + SENDER_ID_SIZE) {
            return false; // Minimum size check
        }
        
        size_t offset = 0;
        
        // Header
        packet.version = data[offset++];
        // Only support version 1
        if (packet.version != 1) {
            return false;
        }
        
        packet.type = data[offset++];
        packet.ttl = data[offset++];
        
        // Timestamp (8 bytes, big-endian)
        packet.timestamp = 0;
        for (int i = 0; i < 8; ++i) {
            packet.timestamp = (packet.timestamp << 8) | data[offset++];
        }
        
        // Flags
        uint8_t flags = data[offset++];
        bool hasRecipient = (flags & Flags::HAS_RECIPIENT) != 0;
        bool hasSignature = (flags & Flags::HAS_SIGNATURE) != 0;
        bool isCompressed = (flags & Flags::IS_COMPRESSED) != 0;
        
        // Payload length (2 bytes, big-endian)
        uint16_t payloadLength = (data[offset] << 8) | data[offset + 1];
        offset += 2;
        
        // Calculate expected total size
        size_t expectedSize = HEADER_SIZE + SENDER_ID_SIZE + payloadLength;
        if (hasRecipient) {
            expectedSize += RECIPIENT_ID_SIZE;
        }
        if (hasSignature) {
            expectedSize += SIGNATURE_SIZE;
        }
        
        if (data.size() < expectedSize) {
            return false;
        }
        
        // SenderID
        memcpy(packet.senderID, &data[offset], SENDER_ID_SIZE);
        offset += SENDER_ID_SIZE;
        
        // RecipientID
        if (hasRecipient) {
            packet.recipientID.assign(data.begin() + offset, data.begin() + offset + RECIPIENT_ID_SIZE);
            packet.hasRecipient = true;
            offset += RECIPIENT_ID_SIZE;
        } else {
            packet.recipientID.clear();
            packet.hasRecipient = false;
        }
        
        // Payload
        if (isCompressed) {
            // First 2 bytes are original size
            if (payloadLength < 2) {
                return false;
            }
            uint16_t originalSize = (data[offset] << 8) | data[offset + 1];
            offset += 2;
            
            // Compressed payload
            std::vector<uint8_t> compressedPayload(data.begin() + offset, data.begin() + offset + payloadLength - 2);
            offset += payloadLength - 2;
            
            // Decompress
            auto decompressedPayload = decompress(compressedPayload, originalSize);
            if (decompressedPayload.empty()) {
                return false;
            }
            packet.payload = decompressedPayload;
            packet.isCompressed = true;
        } else {
            packet.payload.assign(data.begin() + offset, data.begin() + offset + payloadLength);
            packet.isCompressed = false;
            offset += payloadLength;
        }
        
        // Signature
        if (hasSignature) {
            packet.signature.assign(data.begin() + offset, data.begin() + offset + SIGNATURE_SIZE);
            packet.hasSignature = true;
        } else {
            packet.signature.clear();
            packet.hasSignature = false;
        }
        
        return true;
    }

    // Helper to read fields from a serialized packet (without full deserialization)
    static uint8_t getType(const std::vector<uint8_t> &data)
    {
        return (data.size() > 1) ? data[1] : 0;
    }
    
    static uint8_t getVersion(const std::vector<uint8_t> &data)
    {
        return (data.size() > 0) ? data[0] : 0;
    }
    
    static uint8_t getTTL(const std::vector<uint8_t> &data)
    {
        return (data.size() > 2) ? data[2] : 0;
    }
    
    static uint64_t getTimestamp(const std::vector<uint8_t> &data)
    {
        if (data.size() < 11) return 0;
        uint64_t timestamp = 0;
        for (int i = 0; i < 8; ++i) {
            timestamp = (timestamp << 8) | data[3 + i];
        }
        return timestamp;
    }

private:
    // Simple compression check - compress if payload is larger than 64 bytes
    static bool shouldCompress(const std::vector<uint8_t>& payload) {
        return false; // Disable compression for now
        return payload.size() > 64;
    }
    
    // Simple compression implementation (placeholder - replace with actual compression)
    static std::vector<uint8_t> compress(const std::vector<uint8_t>& data) {
        // For now, just return the original data
        // In a real implementation, you would use a compression library like zlib
        return data;
    }
    
    // Simple decompression implementation (placeholder - replace with actual decompression)
    static std::vector<uint8_t> decompress(const std::vector<uint8_t>& data, uint16_t originalSize) {
        // For now, just return the original data
        // In a real implementation, you would use a compression library like zlib
        return data;
    }
};

#endif