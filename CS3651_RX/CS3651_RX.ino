#include <ESP_I2S.h>

constexpr uint32_t SERIAL_BAUD = 115200;
constexpr uint32_t AUDIO_SAMPLE_RATE = 44100;
constexpr i2s_data_bit_width_t AUDIO_BITS = I2S_DATA_BIT_WIDTH_16BIT;
constexpr size_t AUDIO_CHANNELS = 2;
constexpr size_t FRAMES_PER_CHUNK = 128;

// MAX98357A wiring for the RX ESP32-S3.
constexpr uint8_t I2S_BCLK_PIN = 5;
constexpr uint8_t I2S_LRCLK_PIN = 6;
constexpr uint8_t I2S_DOUT_PIN = 7;

I2SClass i2s;
bool audioReady = false;

void printHelp() {
  Serial.println("RX MAX98357A audio test ready.");
  Serial.println("Commands:");
  Serial.println("  e = echo ping");
  Serial.println("  t = 440 Hz tone");
  Serial.println("  h = help");
}

bool initializeAudioOutput() {
  i2s.setPins(I2S_BCLK_PIN, I2S_LRCLK_PIN, I2S_DOUT_PIN);
  return i2s.begin(I2S_MODE_STD, AUDIO_SAMPLE_RATE, AUDIO_BITS, I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH);
}

bool writeStereoFrames(const int16_t *samples, size_t frameCount) {
  size_t totalBytes = frameCount * AUDIO_CHANNELS * sizeof(int16_t);
  size_t writtenBytes = i2s.write(reinterpret_cast<const uint8_t *>(samples), totalBytes);
  return writtenBytes == totalBytes;
}

bool playSineTone(float frequencyHz, uint32_t durationMs, float amplitudeScale) {
  static int16_t sampleBuffer[FRAMES_PER_CHUNK * AUDIO_CHANNELS];
  const float twoPi = 6.28318530718f;
  const uint32_t totalFrames = static_cast<uint32_t>((static_cast<uint64_t>(AUDIO_SAMPLE_RATE) * durationMs) / 1000ULL);
  uint32_t framesGenerated = 0;
  float phase = 0.0f;
  float phaseStep = twoPi * frequencyHz / static_cast<float>(AUDIO_SAMPLE_RATE);
  int16_t peak = static_cast<int16_t>(32767.0f * amplitudeScale);

  while (framesGenerated < totalFrames) {
    size_t framesThisChunk = totalFrames - framesGenerated;
    if (framesThisChunk > FRAMES_PER_CHUNK) {
      framesThisChunk = FRAMES_PER_CHUNK;
    }

    for (size_t frame = 0; frame < framesThisChunk; ++frame) {
      int16_t sample = static_cast<int16_t>(sinf(phase) * peak);
      sampleBuffer[frame * 2] = sample;
      sampleBuffer[frame * 2 + 1] = sample;

      phase += phaseStep;
      if (phase >= twoPi) {
        phase -= twoPi;
      }
    }

    if (!writeStereoFrames(sampleBuffer, framesThisChunk)) {
      Serial.println("I2S write failed during tone playback.");
      return false;
    }

    framesGenerated += static_cast<uint32_t>(framesThisChunk);
    yield();
  }

  return true;
}

bool playSilence(uint32_t durationMs) {
  static int16_t silentBuffer[FRAMES_PER_CHUNK * AUDIO_CHANNELS] = {};
  const uint32_t totalFrames = static_cast<uint32_t>((static_cast<uint64_t>(AUDIO_SAMPLE_RATE) * durationMs) / 1000ULL);
  uint32_t framesWritten = 0;

  while (framesWritten < totalFrames) {
    size_t framesThisChunk = totalFrames - framesWritten;
    if (framesThisChunk > FRAMES_PER_CHUNK) {
      framesThisChunk = FRAMES_PER_CHUNK;
    }

    if (!writeStereoFrames(silentBuffer, framesThisChunk)) {
      Serial.println("I2S write failed during silence section.");
      return false;
    }

    framesWritten += static_cast<uint32_t>(framesThisChunk);
    yield();
  }

  return true;
}

void playSimpleTone() {
  Serial.println("Playing 440 Hz tone...");
  if (playSineTone(440.0f, 1500, 0.32f)) {
    Serial.println("Tone finished.");
  }
}

void playEchoPing() {
  Serial.println("Playing echo ping...");

  bool ok = true;
  ok = ok && playSineTone(880.0f, 120, 0.48f);
  ok = ok && playSilence(110);
  ok = ok && playSineTone(880.0f, 90, 0.28f);
  ok = ok && playSilence(100);
  ok = ok && playSineTone(880.0f, 70, 0.16f);
  ok = ok && playSilence(90);
  ok = ok && playSineTone(880.0f, 50, 0.10f);

  if (ok) {
    Serial.println("Echo ping finished.");
  }
}

void handleSerialCommands() {
  while (Serial.available()) {
    char command = static_cast<char>(Serial.read());

    if (command == 'e' || command == 'E') {
      playEchoPing();
    } else if (command == 't' || command == 'T') {
      playSimpleTone();
    } else if (command == 'h' || command == 'H') {
      printHelp();
    }
  }
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(300);

  Serial.println();
  Serial.println("Booting RX MAX98357A audio test...");

  audioReady = initializeAudioOutput();
  if (!audioReady) {
    Serial.println("I2S init failed. Check BCLK, LRCLK, DIN, power, and speaker wiring.");
    return;
  }

  printHelp();
  playEchoPing();
}

void loop() {
  if (!audioReady) {
    delay(100);
    return;
  }

  handleSerialCommands();
  delay(10);
}
