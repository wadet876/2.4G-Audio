#include <WiFi.h>

#ifndef LED_BUILTIN
#define LED_BUILTIN 2
#endif

constexpr uint8_t LED_PIN = LED_BUILTIN;
constexpr uint16_t SERVER_PORT = 3333;
constexpr unsigned long STEP_INTERVAL_MS = 500;

const char *AP_SSID = "ESP32-RX";
const char *AP_PASSWORD = "esp32blink";

WiFiServer server(SERVER_PORT);
WiFiClient activeClient;

String incomingLine;
String currentSequence;
size_t currentStep = 0;
unsigned long lastStepAt = 0;
bool sequenceRunning = false;

String sanitizeSequence(const String &raw) {
  String cleaned;

  for (size_t i = 0; i < raw.length(); ++i) {
    if (raw[i] == '0' || raw[i] == '1') {
      cleaned += raw[i];
    }
  }

  return cleaned;
}

void setLedFromBit(char bit) {
  digitalWrite(LED_PIN, bit == '1' ? HIGH : LOW);
}

void startSequence(const String &sequence) {
  currentSequence = sequence;
  currentStep = 0;
  sequenceRunning = currentSequence.length() > 0;

  if (!sequenceRunning) {
    digitalWrite(LED_PIN, LOW);
    return;
  }

  setLedFromBit(currentSequence[currentStep]);
  lastStepAt = millis();

  Serial.print("Playing sequence: ");
  Serial.println(currentSequence);
}

void processIncomingSequence(const String &rawSequence) {
  String cleaned = sanitizeSequence(rawSequence);

  if (cleaned.length() == 0) {
    Serial.println("Ignored empty/invalid sequence.");
    return;
  }

  startSequence(cleaned);

  if (activeClient && activeClient.connected()) {
    activeClient.print("Queued: ");
    activeClient.println(cleaned);
  }
}

void acceptClient() {
  WiFiClient newClient = server.available();
  if (newClient) {
    if (activeClient && activeClient.connected()) {
      activeClient.stop();
    }

    activeClient = newClient;
    incomingLine = "";

    Serial.println("TX connected.");
    activeClient.println("ESP32 RX ready");
  }

  if (activeClient && !activeClient.connected()) {
    activeClient.stop();
    incomingLine = "";
    Serial.println("TX disconnected.");
  }
}

void readClientData() {
  if (!activeClient || !activeClient.connected()) {
    return;
  }

  while (activeClient.available()) {
    char c = static_cast<char>(activeClient.read());

    if (c == '\n') {
      processIncomingSequence(incomingLine);
      incomingLine = "";
      continue;
    }

    if (c != '\r') {
      incomingLine += c;
    }
  }
}

void updateSequencePlayback() {
  if (!sequenceRunning) {
    return;
  }

  unsigned long now = millis();
  if (now - lastStepAt < STEP_INTERVAL_MS) {
    return;
  }

  lastStepAt = now;
  ++currentStep;

  if (currentStep >= currentSequence.length()) {
    sequenceRunning = false;
    digitalWrite(LED_PIN, LOW);
    Serial.println("Sequence complete.");
    return;
  }

  setLedFromBit(currentSequence[currentStep]);
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD);

  server.begin();

  Serial.println();
  Serial.println("ESP32 RX ready.");
  Serial.print("SSID: ");
  Serial.println(AP_SSID);
  Serial.print("Password: ");
  Serial.println(AP_PASSWORD);
  Serial.print("IP: ");
  Serial.println(WiFi.softAPIP());
}

void loop() {
  acceptClient();
  readClientData();
  updateSequencePlayback();
}
