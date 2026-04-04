#include <WiFi.h>
#include <WiFiUdp.h>

constexpr bool DEBUG_OUTPUT = false;
constexpr uint32_t SERIAL_BAUD = 921600;
constexpr uint16_t UDP_PORT = 3333;
constexpr size_t MAX_PAYLOAD_SIZE = 256;
constexpr uint32_t PACKET_MAGIC = 0x314D4350UL;  // "PCM1"

constexpr unsigned long WIFI_RETRY_MS = 5000;
constexpr unsigned long WIFI_CONNECT_TIMEOUT_MS = 15000;

const char *WIFI_SSID = "ESP32-AUDIO";
const char *WIFI_PASSWORD = "esp32audio";
IPAddress receiverIp(192, 168, 4, 1);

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

enum class SerialParseState {
  ReadingHeader,
  ReadingPayload,
};

PacketHeader serialHeader = {};
uint8_t serialPayload[MAX_PAYLOAD_SIZE];
SerialParseState parseState = SerialParseState::ReadingHeader;
size_t serialBytesRead = 0;

unsigned long lastWifiAttemptAt = 0;
wl_status_t lastWifiStatus = WL_IDLE_STATUS;
bool wifiConnectInProgress = false;
bool wifiWasConnected = false;

uint32_t packetsForwarded = 0;
uint32_t serialFrameErrors = 0;
uint32_t wifiDropCount = 0;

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

void resetSerialParser() {
  parseState = SerialParseState::ReadingHeader;
  serialBytesRead = 0;
  memset(&serialHeader, 0, sizeof(serialHeader));
}

void logLine(const char *message) {
  if (DEBUG_OUTPUT) {
    Serial.println(message);
  }
}

void logStatus(const char *prefix, wl_status_t status) {
  if (!DEBUG_OUTPUT) {
    return;
  }

  Serial.print(prefix);

  switch (status) {
    case WL_IDLE_STATUS:
      Serial.println("idle");
      break;
    case WL_NO_SSID_AVAIL:
      Serial.println("ssid not found");
      break;
    case WL_SCAN_COMPLETED:
      Serial.println("scan complete");
      break;
    case WL_CONNECTED:
      Serial.println("connected");
      break;
    case WL_CONNECT_FAILED:
      Serial.println("connect failed");
      break;
    case WL_CONNECTION_LOST:
      Serial.println("connection lost");
      break;
    case WL_DISCONNECTED:
      Serial.println("disconnected");
      break;
    default:
      Serial.println("unknown");
      break;
  }
}

void beginWifiConnection() {
  lastWifiAttemptAt = millis();
  wifiConnectInProgress = true;

  if (DEBUG_OUTPUT) {
    Serial.print("Connecting to ");
    Serial.println(WIFI_SSID);
  }

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void connectToWifiIfNeeded() {
  wl_status_t status = WiFi.status();

  if (status == WL_CONNECTED) {
    if (!wifiWasConnected) {
      logLine("Wi-Fi connected.");

      if (DEBUG_OUTPUT) {
        Serial.print("TX IP: ");
        Serial.println(WiFi.localIP());
      }
    }

    wifiWasConnected = true;
    wifiConnectInProgress = false;
    lastWifiStatus = status;
    return;
  }

  if (wifiWasConnected) {
    logStatus("Wi-Fi lost: ", status);
    wifiWasConnected = false;
    wifiConnectInProgress = false;
  }

  if (status != lastWifiStatus) {
    logStatus("Wi-Fi status: ", status);
    lastWifiStatus = status;
  }

  unsigned long now = millis();
  if (!wifiConnectInProgress) {
    beginWifiConnection();
    return;
  }

  if (now - lastWifiAttemptAt < WIFI_CONNECT_TIMEOUT_MS) {
    return;
  }

  logLine("Retrying Wi-Fi connection...");
  WiFi.disconnect(false, true);
  beginWifiConnection();
}

bool forwardPacket(const PacketHeader &header, const uint8_t *payload) {
  if (WiFi.status() != WL_CONNECTED) {
    ++wifiDropCount;
    return false;
  }

  if (!udp.beginPacket(receiverIp, UDP_PORT)) {
    ++wifiDropCount;
    return false;
  }

  udp.write(reinterpret_cast<const uint8_t *>(&header), sizeof(header));

  if (header.payloadLength > 0) {
    udp.write(payload, header.payloadLength);
  }

  if (!udp.endPacket()) {
    ++wifiDropCount;
    return false;
  }

  ++packetsForwarded;
  return true;
}

void processCompletedPacket() {
  if (serialHeader.magic != PACKET_MAGIC) {
    ++serialFrameErrors;
    logLine("Dropped packet with bad magic.");
    resetSerialParser();
    return;
  }

  if (serialHeader.payloadLength > MAX_PAYLOAD_SIZE) {
    ++serialFrameErrors;
    logLine("Dropped packet with invalid payload length.");
    resetSerialParser();
    return;
  }

  uint16_t calculatedCrc = crc16Ccitt(serialPayload, serialHeader.payloadLength);
  if (calculatedCrc != serialHeader.crc16) {
    ++serialFrameErrors;
    logLine("Dropped packet with bad CRC.");
    resetSerialParser();
    return;
  }

  forwardPacket(serialHeader, serialPayload);
  resetSerialParser();
}

void processSerialInput() {
  while (Serial.available()) {
    uint8_t incomingByte = static_cast<uint8_t>(Serial.read());

    if (parseState == SerialParseState::ReadingHeader) {
      reinterpret_cast<uint8_t *>(&serialHeader)[serialBytesRead++] = incomingByte;

      if (serialBytesRead < sizeof(PacketHeader)) {
        continue;
      }

      if (serialHeader.magic != PACKET_MAGIC || serialHeader.payloadLength > MAX_PAYLOAD_SIZE) {
        ++serialFrameErrors;
        logLine("Serial header sync lost.");
        resetSerialParser();
        continue;
      }

      parseState = SerialParseState::ReadingPayload;
      serialBytesRead = 0;

      if (serialHeader.payloadLength == 0) {
        processCompletedPacket();
      }

      continue;
    }

    serialPayload[serialBytesRead++] = incomingByte;

    if (serialBytesRead >= serialHeader.payloadLength) {
      processCompletedPacket();
    }
  }
}

void maybePrintStats() {
  static unsigned long lastPrintedAt = 0;
  unsigned long now = millis();

  if (!DEBUG_OUTPUT || now - lastPrintedAt < 3000) {
    return;
  }

  lastPrintedAt = now;
  Serial.print("TX stats packets=");
  Serial.print(packetsForwarded);
  Serial.print(" serialErrors=");
  Serial.print(serialFrameErrors);
  Serial.print(" wifiDrops=");
  Serial.println(wifiDropCount);
}

void setup() {
  Serial.begin(SERIAL_BAUD);

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  udp.begin(UDP_PORT);

  if (DEBUG_OUTPUT) {
    Serial.println();
    Serial.println("ESP32 TX PCM bridge ready.");
    Serial.println("Expecting framed PCM packets on USB serial.");
  }

  beginWifiConnection();
}

void loop() {
  connectToWifiIfNeeded();
  processSerialInput();
  maybePrintStats();
}
