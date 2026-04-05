#include <ESP_I2S.h>
#include <LittleFS.h>
#include <Wire.h>

#include "ES8388.h"

constexpr uint32_t SERIAL_BAUD = 115200;
constexpr uint32_t I2C_FREQUENCY = 400000;

constexpr uint8_t I2C_SDA_PIN = 17;
constexpr uint8_t I2C_SCL_PIN = 18;

constexpr uint8_t I2S_MCLK_PIN = 4;
constexpr uint8_t I2S_BCLK_PIN = 5;
constexpr uint8_t I2S_LRCLK_PIN = 6;
constexpr uint8_t I2S_DOUT_PIN = 7;

constexpr uint32_t STARTUP_SAMPLE_RATE = 44100;
constexpr char AUDIO_FILE_PATH[] = "/BAK.wav";

I2SClass i2s;
ES8388 codec;

bool playbackRequested = true;
bool codecReady = false;

struct RiffHeader {
  char riff[4];
  uint32_t chunkSize;
  char wave[4];
};

struct ChunkHeader {
  char id[4];
  uint32_t size;
};

struct FmtChunkBody {
  uint16_t audioFormat;
  uint16_t numChannels;
  uint32_t sampleRate;
  uint32_t byteRate;
  uint16_t blockAlign;
  uint16_t bitsPerSample;
};

bool readExact(File &file, uint8_t *buffer, size_t length) {
  return file.read(buffer, length) == static_cast<int>(length);
}

void skipChunkPadding(File &file, uint32_t chunkSize) {
  if (chunkSize & 1U) {
    file.seek(file.position() + 1);
  }
}

void printHelp() {
  Serial.println("TX audio test ready.");
  Serial.println("Commands:");
  Serial.println("  p = play /BAK.wav from LittleFS");
}

bool initializeAudioHardware() {
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN, I2C_FREQUENCY);

  i2s.setPins(I2S_BCLK_PIN, I2S_LRCLK_PIN, I2S_DOUT_PIN, -1, I2S_MCLK_PIN);

  if (!i2s.begin(I2S_MODE_STD, STARTUP_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)) {
    Serial.println("Failed to initialize I2S.");
    return false;
  }

  if (!codec.begin(i2s)) {
    Serial.println("Failed to initialize ES8388.");
    return false;
  }

  codec.setOutputVolume(85, 50);
  return true;
}

bool initializeFilesystem() {
  if (LittleFS.begin(false)) {
    return true;
  }

  Serial.println("Failed to mount LittleFS. Upload CS3651_TX/data/BAK.wav first.");
  return false;
}

bool playWavFromFilesystem(const char *path) {
  File audioFile = LittleFS.open(path, FILE_READ);
  if (!audioFile) {
    Serial.print("Could not open ");
    Serial.println(path);
    return false;
  }

  RiffHeader riffHeader = {};
  if (!readExact(audioFile, reinterpret_cast<uint8_t *>(&riffHeader), sizeof(riffHeader))) {
    Serial.println("Failed to read WAV header.");
    return false;
  }

  if (memcmp(riffHeader.riff, "RIFF", 4) != 0 || memcmp(riffHeader.wave, "WAVE", 4) != 0) {
    Serial.println("File is not a RIFF/WAVE file.");
    return false;
  }

  FmtChunkBody format = {};
  bool haveFormat = false;
  uint32_t audioBytes = 0;

  while (audioFile.available()) {
    ChunkHeader chunk = {};
    if (!readExact(audioFile, reinterpret_cast<uint8_t *>(&chunk), sizeof(chunk))) {
      Serial.println("Failed while reading WAV chunks.");
      return false;
    }

    if (memcmp(chunk.id, "fmt ", 4) == 0) {
      if (chunk.size < sizeof(FmtChunkBody)) {
        Serial.println("Unsupported fmt chunk.");
        return false;
      }

      if (!readExact(audioFile, reinterpret_cast<uint8_t *>(&format), sizeof(format))) {
        Serial.println("Failed to read fmt chunk.");
        return false;
      }

      uint32_t fmtExtraBytes = chunk.size - sizeof(FmtChunkBody);
      if (fmtExtraBytes > 0) {
        audioFile.seek(audioFile.position() + fmtExtraBytes);
      }

      skipChunkPadding(audioFile, chunk.size);
      haveFormat = true;
      continue;
    }

    if (memcmp(chunk.id, "data", 4) == 0) {
      audioBytes = chunk.size;
      break;
    }

    audioFile.seek(audioFile.position() + chunk.size);
    skipChunkPadding(audioFile, chunk.size);
  }

  if (!haveFormat || audioBytes == 0) {
    Serial.println("Could not find usable WAV data.");
    return false;
  }

  if (format.audioFormat != 1) {
    Serial.println("Only PCM WAV files are supported.");
    return false;
  }

  if (format.bitsPerSample != 16) {
    Serial.println("This sketch currently expects 16-bit PCM.");
    return false;
  }

  if (format.numChannels < 1 || format.numChannels > 2) {
    Serial.println("Only mono or stereo WAV files are supported.");
    return false;
  }

  Serial.print("Playing ");
  Serial.print(path);
  Serial.print(" at ");
  Serial.print(format.sampleRate);
  Serial.print(" Hz, ");
  Serial.print(format.bitsPerSample);
  Serial.print("-bit, ");
  Serial.print(format.numChannels);
  Serial.print(" channel, ");
  Serial.print(audioBytes);
  Serial.println(" bytes of PCM.");

  codec.beginPlayback(format.sampleRate, format.bitsPerSample, format.numChannels);

  static uint8_t audioBuffer[4096];
  uint32_t remaining = audioBytes;
  while (remaining > 0) {
    size_t requestSize = remaining > sizeof(audioBuffer) ? sizeof(audioBuffer) : remaining;
    size_t bytesRead = audioFile.read(audioBuffer, requestSize);

    if (bytesRead == 0) {
      Serial.println("Stopped early while reading audio data.");
      codec.endPlayback();
      return false;
    }

    size_t bytesWritten = i2s.write(audioBuffer, bytesRead);
    if (bytesWritten != bytesRead) {
      Serial.println("I2S write underrun.");
      codec.endPlayback();
      return false;
    }

    remaining -= static_cast<uint32_t>(bytesRead);
  }

  codec.endPlayback();
  Serial.println("Playback finished.");
  return true;
}

void handleSerialCommands() {
  while (Serial.available()) {
    char command = static_cast<char>(Serial.read());

    if (command == 'p' || command == 'P') {
      playbackRequested = true;
    }
  }
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(300);

  Serial.println();
  Serial.println("Booting TX audio test...");

  if (!initializeFilesystem()) {
    return;
  }

  codecReady = initializeAudioHardware();
  if (!codecReady) {
    Serial.println("Audio init failed. Check wiring.txt power, I2C, I2S, and MCLK.");
    return;
  }

  printHelp();
}

void loop() {
  handleSerialCommands();

  if (!codecReady || !playbackRequested) {
    delay(10);
    return;
  }

  playbackRequested = false;
  playWavFromFilesystem(AUDIO_FILE_PATH);
}
