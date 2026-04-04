#include <WiFi.h>
#include <WiFiUdp.h>

constexpr bool DEBUG_OUTPUT = false;
constexpr uint32_t SERIAL_BAUD = 921600;
constexpr uint16_t UDP_PORT = 3333;
constexpr size_t MAX_PAYLOAD_SIZE = 256;
constexpr uint32_t PACKET_MAGIC = 0x314D4350UL;  // "PCM1"

const char *AP_SSID = "ESP32-AUDIO";
const char *AP_PASSWORD = "esp32audio";

WiFiUDP udp;

#pragma pack(push, 1)
struct PacketHeader {
  uint32_t magic;
  uint16_t payloadLength;
  uint32_t sequence;
  uint16_t crc16;
};
#pragma pack(pop)

static_assert(sizeof(PacketHeader) == 12, "Unexpected packet header size.");

uint8_t udpPacketBuffer[sizeof(PacketHeader) + MAX_PAYLOAD_SIZE];
uint32_t packetsReceived = 0;
uint32_t packetsRejected = 0;
uint32_t packetsMissing = 0;
uint32_t lastSequence = 0;
bool haveLastSequence = false;

uint16_t crc16Ccitt(const uint8_t *data, size_t length) {
  uint16_t crc = 0xFFFF;

  for (size_t i = 0; i < length; ++i) {
    crc ^= static_cast<uint16_t>(data[i]) << 8;

    for (uint8_t bit = 0; bit < 8; ++bit) {
      if (crc & 0x8000) {
        crc = static_cast<uint16_t>((crc << 1) ^ 0x1021);
      } else {
        crc <<= 1;
      }
    }
  }

  return crc;
}

void logLine(const char *message) {
  if (DEBUG_OUTPUT) {
    Serial.println(message);
  }
}

void emitPayloadForVerification(const PacketHeader &header, const uint8_t *payload) {
  Serial.write(reinterpret_cast<const uint8_t *>(&header), sizeof(header));

  if (header.payloadLength > 0) {
    Serial.write(payload, header.payloadLength);
  }
}

void handlePcmPayload(const uint8_t *payload, size_t length) {
  (void)payload;
  (void)length;

  // Hook point for future audio output. For ESP32-S3 boards this will usually
  // be an external I2S DAC or amplifier rather than dacWrite().
}

void processIncomingUdpPackets() {
  while (true) {
    int packetSize = udp.parsePacket();
    if (packetSize <= 0) {
      return;
    }

    if (packetSize < static_cast<int>(sizeof(PacketHeader)) ||
        packetSize > static_cast<int>(sizeof(udpPacketBuffer))) {
      ++packetsRejected;
      while (udp.available()) {
        udp.read();
      }
      logLine("Rejected UDP packet with invalid size.");
      continue;
    }

    int bytesRead = udp.read(udpPacketBuffer, sizeof(udpPacketBuffer));
    if (bytesRead != packetSize) {
      ++packetsRejected;
      logLine("Rejected truncated UDP packet.");
      continue;
    }

    PacketHeader header = {};
    memcpy(&header, udpPacketBuffer, sizeof(header));
    uint8_t *payload = udpPacketBuffer + sizeof(header);
    size_t actualPayloadLength = static_cast<size_t>(bytesRead) - sizeof(header);

    if (header.magic != PACKET_MAGIC || header.payloadLength != actualPayloadLength) {
      ++packetsRejected;
      logLine("Rejected UDP packet with malformed header.");
      continue;
    }

    uint16_t calculatedCrc = crc16Ccitt(payload, header.payloadLength);
    if (calculatedCrc != header.crc16) {
      ++packetsRejected;
      logLine("Rejected UDP packet with bad CRC.");
      continue;
    }

    if (haveLastSequence && header.sequence > lastSequence + 1) {
      packetsMissing += header.sequence - lastSequence - 1;
    }

    haveLastSequence = true;
    lastSequence = header.sequence;
    ++packetsReceived;

    handlePcmPayload(payload, header.payloadLength);
    emitPayloadForVerification(header, payload);
  }
}

void maybePrintStats() {
  static unsigned long lastPrintedAt = 0;
  unsigned long now = millis();

  if (!DEBUG_OUTPUT || now - lastPrintedAt < 3000) {
    return;
  }

  lastPrintedAt = now;
  Serial.print("RX stats packets=");
  Serial.print(packetsReceived);
  Serial.print(" rejected=");
  Serial.print(packetsRejected);
  Serial.print(" missing=");
  Serial.println(packetsMissing);
}

void setup() {
  Serial.begin(SERIAL_BAUD);

  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  WiFi.softAP(AP_SSID, AP_PASSWORD);
  udp.begin(UDP_PORT);

  if (DEBUG_OUTPUT) {
    Serial.println();
    Serial.println("ESP32 RX PCM bridge ready.");
    Serial.print("SSID: ");
    Serial.println(AP_SSID);
    Serial.print("Password: ");
    Serial.println(AP_PASSWORD);
    Serial.print("IP: ");
    Serial.println(WiFi.softAPIP());
  }
}

void loop() {
  processIncomingUdpPackets();
  maybePrintStats();
}
