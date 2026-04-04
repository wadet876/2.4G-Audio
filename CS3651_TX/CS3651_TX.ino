#include <WiFi.h>

constexpr uint16_t SERVER_PORT = 3333;
constexpr unsigned long SERIAL_IDLE_FLUSH_MS = 200;
constexpr unsigned long WIFI_RETRY_MS = 5000;
constexpr unsigned long WIFI_CONNECT_TIMEOUT_MS = 15000;
constexpr unsigned long SERVER_RETRY_MS = 2000;

const char *WIFI_SSID = "ESP32-RX";
const char *WIFI_PASSWORD = "esp32blink";
IPAddress receiverIp(192, 168, 4, 1);

WiFiClient client;
String serialBuffer;
unsigned long lastSerialByteAt = 0;
unsigned long lastWifiAttemptAt = 0;
unsigned long lastServerAttemptAt = 0;
wl_status_t lastWifiStatus = WL_IDLE_STATUS;
bool wifiConnectInProgress = false;
bool wifiWasConnected = false;

bool isIgnoredWhitespace(char c) {
  return c == ' ' || c == '\t';
}

const char *wifiStatusName(wl_status_t status) {
  switch (status) {
    case WL_IDLE_STATUS:
      return "idle";
    case WL_NO_SSID_AVAIL:
      return "ssid not found";
    case WL_SCAN_COMPLETED:
      return "scan complete";
    case WL_CONNECTED:
      return "connected";
    case WL_CONNECT_FAILED:
      return "connect failed";
    case WL_CONNECTION_LOST:
      return "connection lost";
    case WL_DISCONNECTED:
      return "disconnected";
    default:
      return "unknown";
  }
}

void beginWifiConnection() {
  lastWifiAttemptAt = millis();
  wifiConnectInProgress = true;

  Serial.print("Connecting to ");
  Serial.println(WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void connectToWifiIfNeeded() {
  wl_status_t status = WiFi.status();

  if (status == WL_CONNECTED) {
    if (!wifiWasConnected) {
      Serial.println("Wi-Fi connected.");
      Serial.print("TX IP: ");
      Serial.println(WiFi.localIP());
    }

    wifiWasConnected = true;
    wifiConnectInProgress = false;
    lastWifiStatus = status;
    return;
  }

  if (wifiWasConnected) {
    Serial.print("Wi-Fi lost: ");
    Serial.println(wifiStatusName(status));
    wifiWasConnected = false;
    wifiConnectInProgress = false;
    if (client.connected()) {
      client.stop();
    }
  }

  if (status != lastWifiStatus) {
    Serial.print("Wi-Fi status: ");
    Serial.println(wifiStatusName(status));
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

  if (status == WL_CONNECT_FAILED || status == WL_NO_SSID_AVAIL || status == WL_DISCONNECTED) {
    if (now - lastWifiAttemptAt >= WIFI_RETRY_MS) {
      Serial.println("Retrying Wi-Fi connection...");
      WiFi.disconnect(false, true);
      beginWifiConnection();
    }
    return;
  }

  Serial.println("Wi-Fi connect timed out, restarting join.");
  WiFi.disconnect(false, true);
  beginWifiConnection();
}

void connectToReceiverIfNeeded() {
  if (WiFi.status() != WL_CONNECTED) {
    if (client.connected()) {
      client.stop();
    }
    return;
  }

  if (client.connected()) {
    return;
  }

  unsigned long now = millis();
  if (lastServerAttemptAt != 0 && now - lastServerAttemptAt < SERVER_RETRY_MS) {
    return;
  }

  lastServerAttemptAt = now;
  Serial.println("Connecting to RX...");

  if (client.connect(receiverIp, SERVER_PORT)) {
    Serial.println("Connected to RX.");
  } else {
    Serial.println("RX connection failed.");
  }
}

bool sendSequence(const String &sequence) {
  if (sequence.length() == 0) {
    return true;
  }

  if (!client.connected()) {
    Serial.println("Cannot send yet, RX is not connected.");
    return false;
  }

  client.println(sequence);
  Serial.print("Sent: ");
  Serial.println(sequence);
  return true;
}

void flushSerialBufferIfReady() {
  if (serialBuffer.length() == 0) {
    return;
  }

  unsigned long now = millis();
  if (now - lastSerialByteAt < SERIAL_IDLE_FLUSH_MS) {
    return;
  }

  if (sendSequence(serialBuffer)) {
    serialBuffer = "";
  }
}

void readSerialInput() {
  while (Serial.available()) {
    char c = static_cast<char>(Serial.read());

    if (c == '\n' || c == '\r') {
      if (sendSequence(serialBuffer)) {
        serialBuffer = "";
      }
      continue;
    }

    if (c == '0' || c == '1') {
      serialBuffer += c;
      lastSerialByteAt = millis();
      continue;
    }

    if (!isIgnoredWhitespace(c)) {
      Serial.print("Ignored character: ");
      Serial.println(c);
    }
  }
}

void readReceiverMessages() {
  while (client.connected() && client.available()) {
    String line = client.readStringUntil('\n');
    line.trim();

    if (line.length() > 0) {
      Serial.print("RX: ");
      Serial.println(line);
    }
  }
}

void setup() {
  Serial.begin(115200);

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);

  Serial.println();
  Serial.println("ESP32 TX ready.");
  Serial.println("Type a 0/1 sequence into Serial Monitor and send it.");
  beginWifiConnection();
}

void loop() {
  connectToWifiIfNeeded();
  connectToReceiverIfNeeded();
  readSerialInput();
  flushSerialBufferIfReady();
  readReceiverMessages();
}
