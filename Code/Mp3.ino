#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "AudioTools.h"
#include "AudioTools/AudioCodecs/CodecMP3Helix.h"

constexpr int I2S_BCK = 26, I2S_LRCK = 25, I2S_DATA = 27;
constexpr int SD_CLK = 18, SD_MISO = 19, SD_MOSI = 23, SD_CS = 13;
constexpr int OLED_SDA = 21, OLED_SCL = 22;
constexpr int MAX_TRACKS = 100;
constexpr uint32_t REDRAW_MS = 500; // Full-frame redraws are slow; keep them rare.

Adafruit_SSD1306 oled(128, 64, &Wire, -1, 400000UL, 400000UL);
bool oledOK = false, sdOK = false, audioOK = false;
I2SStream audioOutput;
VolumeStream sdVolume(audioOutput);
audio_tools::MP3DecoderHelix *mp3 = nullptr;
EncodedAudioStream *decoded = nullptr;
StreamCopy copier(128);
File songFile;
String tracks[MAX_TRACKS];
int trackCount = 0, currentTrack = -1;
bool paused = false;
int volumePercent = 35;
String notice;
uint32_t noticeUntil = 0;
bool displayDirty = true;

bool startTrack(int index);

bool activeUntil(uint32_t deadline) {
  return deadline && int32_t(deadline - millis()) > 0;
}

void showNotice(const String &text) {
  notice = text;
  noticeUntil = millis() + 1600;
  displayDirty = true;
  Serial.println(text);
}

String shortName(const String &path) {
  const int slash = path.lastIndexOf('/');
  return path.substring(slash + 1);
}

// Decode UTF-8 and transliterate Vietnamese instead of displaying broken bytes.
String displayText(const String &input) {
  String result;
  result.reserve(input.length());
  for (size_t i = 0; i < input.length();) {
    uint32_t c = uint8_t(input[i++]);
    if (c >= 0xC2 && c <= 0xDF && i < input.length()) {
      c = ((c & 0x1F) << 6) | (uint8_t(input[i++]) & 0x3F);
    } else if (c >= 0xE0 && c <= 0xEF && i + 1 < input.length()) {
      const uint8_t a = input[i++], b = input[i++];
      c = ((c & 0x0F) << 12) | ((a & 0x3F) << 6) | (b & 0x3F);
    } else if (c >= 0xF0 && c <= 0xF4) {
      i = min(i + size_t(3), input.length());
      c = ' '; // Emoji have no glyph in the built-in font.
    }
    char letter = '?';
    if (c >= 32 && c <= 126) letter = char(c);
    else if (c >= 0x1EA0 && c <= 0x1EF9) {
      char base = c <= 0x1EB7 ? 'A' : c <= 0x1EC7 ? 'E' :
                  c <= 0x1ECB ? 'I' : c <= 0x1EE3 ? 'O' :
                  c <= 0x1EF1 ? 'U' : 'Y';
      letter = char(base + ((c & 1) ? 32 : 0));
    } else if (c >= 0x0300 && c <= 0x036F) continue; // Combining accent.
    else {
      switch (c) {
        case 0x00C0: case 0x00C1: case 0x00C2: case 0x00C3: case 0x0102: letter = 'A'; break;
        case 0x00E0: case 0x00E1: case 0x00E2: case 0x00E3: case 0x0103: letter = 'a'; break;
        case 0x00C8: case 0x00C9: case 0x00CA: letter = 'E'; break;
        case 0x00E8: case 0x00E9: case 0x00EA: letter = 'e'; break;
        case 0x00CC: case 0x00CD: case 0x0128: letter = 'I'; break;
        case 0x00EC: case 0x00ED: case 0x0129: letter = 'i'; break;
        case 0x00D2: case 0x00D3: case 0x00D4: case 0x00D5: case 0x01A0: letter = 'O'; break;
        case 0x00F2: case 0x00F3: case 0x00F4: case 0x00F5: case 0x01A1: letter = 'o'; break;
        case 0x00D9: case 0x00DA: case 0x0168: case 0x01AF: letter = 'U'; break;
        case 0x00F9: case 0x00FA: case 0x0169: case 0x01B0: letter = 'u'; break;
        case 0x00DD: letter = 'Y'; break;
        case 0x00FD: letter = 'y'; break;
        case 0x0110: letter = 'D'; break;
        case 0x0111: letter = 'd'; break;
        case 0x2018: case 0x2019: letter = '\''; break;
        case 0x201C: case 0x201D: letter = '"'; break;
        case 0x2013: case 0x2014: letter = '-'; break;
        default: if (c < 32) letter = ' '; break;
      }
    }
    result += letter;
  }
  return result;
}

String songTitle(int index) {
  if (index < 0 || index >= trackCount) return "Choose a song";
  String name = shortName(tracks[index]);
  name.remove(name.length() - 4); // Hide the .mp3 extension.
  return displayText(name);
}

void textAt(int x, int y, const String &text, uint8_t size = 1,
            uint16_t color = SSD1306_WHITE) {
  oled.setTextSize(size);
  oled.setTextColor(color);
  oled.setCursor(x, y);
  oled.print(text);
}

void setupOLED() {
  Wire.begin(OLED_SDA, OLED_SCL);
  uint8_t address = 0;
  for (uint8_t candidate : {uint8_t(0x3C), uint8_t(0x3D)}) {
    Wire.beginTransmission(candidate);
    if (Wire.endTransmission() == 0) { address = candidate; break; }
  }
  if (!address) {
    Serial.println("OLED not found at 0x3C/0x3D; continuing without display.");
    return;
  }
  oledOK = oled.begin(SSD1306_SWITCHCAPVCC, address, true, false);
  oled.setTextWrap(false);
  Wire.setClock(400000);
  Serial.printf("OLED 0x%02X: %s\n", address, oledOK ? "OK" : "FAILED");
}

void drawPlayer() {
  String title, detail;
  if (!audioOK) { title = "Audio error"; detail = "Check Serial Monitor"; }
  else if (!sdOK || !trackCount) {
    title = sdOK ? "No songs" : "No SD card";
    detail = "FAT32 / MP3 in root";
  } else {
    title = songTitle(currentTrack);
    detail = String(paused ? "PAUSED  " : "TRACK   ") + (currentTrack + 1) + " / " + trackCount;
  }
  textAt(2, 4, title.substring(0, 10), 2);
  textAt(2, 30, detail.substring(0, 21));
  if (songFile && songFile.size()) {
    const int progress = (uint64_t(songFile.position()) * 128) / songFile.size();
    oled.drawFastHLine(0, 63, progress, SSD1306_WHITE);
  }
}

void drawScreen() {
  if (!oledOK) return;
  oled.clearDisplay();
  drawPlayer();
  if (notice.length() && activeUntil(noticeUntil)) {
    oled.fillRoundRect(1, 46, 126, 17, 4, SSD1306_WHITE);
    textAt(4, 51, notice.substring(0, 20), 1, SSD1306_BLACK);
  }
  oled.display();
  displayDirty = false;
}

void scanSD() {
  SPI.begin(SD_CLK, SD_MISO, SD_MOSI, SD_CS);
  sdOK = SD.begin(SD_CS, SPI, 4000000);
  if (!sdOK) { showNotice("SD mount failed"); return; }
  File root = SD.open("/");
  if (!root || !root.isDirectory()) {
    sdOK = false;
    showNotice("SD root failed");
    return;
  }
  bool limited = false;
  while (true) {
    File entry = root.openNextFile();
    if (!entry) break;
    String name = entry.name();
    String lower = name;
    lower.toLowerCase();
    if (!entry.isDirectory() && lower.endsWith(".mp3") && !shortName(name).startsWith(".")) {
      if (trackCount < MAX_TRACKS) {
        tracks[trackCount++] = name.startsWith("/") ? name : "/" + name;
      } else {
        limited = true;
      }
    }
    entry.close();
  }
  root.close();
  for (int i = 1; i < trackCount; ++i) {
    String key = tracks[i];
    int j = i - 1;
    while (j >= 0 && tracks[j].compareTo(key) > 0) {
      tracks[j + 1] = tracks[j];
      --j;
    }
    tracks[j + 1] = key;
  }
  Serial.printf("SD ready: %d MP3 file(s)%s\n", trackCount, limited ? " (list limited)" : "");
}

// Avoid feeding ID3v2 cover art / metadata into the MP3 decoder.
void skipID3(File &file) {
  uint8_t header[10];
  if (file.read(header, sizeof(header)) == sizeof(header) &&
      header[0] == 'I' && header[1] == 'D' && header[2] == '3' &&
      !(header[6] & 0x80) && !(header[7] & 0x80) &&
      !(header[8] & 0x80) && !(header[9] & 0x80)) {
    const uint32_t size = (uint32_t(header[6]) << 21) |
                          (uint32_t(header[7]) << 14) |
                          (uint32_t(header[8]) << 7) | header[9];
    const uint32_t footer = (header[3] == 4 && (header[5] & 0x10)) ? 10 : 0;
    if (uint64_t(size) + 10 + footer < file.size()) {
      file.seek(size + 10 + footer);
      return;
    }
  }
  file.seek(0);
}

bool startTrack(int index) {
  if (!audioOK || !sdOK || !decoded || index < 0 || index >= trackCount) return false;
  copier.end();
  decoded->end();
  if (songFile) songFile.close();
  paused = true;
  currentTrack = -1;
  songFile = SD.open(tracks[index], FILE_READ);
  if (!songFile) { showNotice("Cannot open MP3"); return false; }
  skipID3(songFile);
  if (!decoded->begin()) {
    songFile.close();
    showNotice("MP3 decoder failed");
    return false;
  }
  sdVolume.setVolume(volumePercent / 100.0f);
  copier.begin(*decoded, songFile);
  currentTrack = index;
  paused = false;
  displayDirty = true;
  Serial.print("Playing: ");
  Serial.println(tracks[index]);
  return true;
}

void togglePlayback() {
  if (songFile && currentTrack >= 0) {
    paused = !paused;
  } else if (trackCount) {
    startTrack(0);
  }
  displayDirty = true;
}

void changeTrack(int movement) {
  if (!movement || !audioOK) return;
  if (!trackCount) { showNotice("No songs on SD"); return; }
  startTrack(((currentTrack + movement) % trackCount + trackCount) % trackCount);
  displayDirty = true;
}

void handleSerial() {
  while (Serial.available()) {
    const char key = Serial.read();
    if (key == 'p') togglePlayback();
    else if (key == 'n') changeTrack(1);
    else if (key == 'v') changeTrack(-1);
    else if (key == 'l') {
      Serial.printf("Volume: %d%% | SD tracks: %d\n", volumePercent, trackCount);
      for (int i = 0; i < trackCount; ++i) Serial.println(tracks[i]);
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(400);
  Serial.println("\nESP32 SD music player");
  Serial.println("Serial: p=play/pause, n=next, v=previous, l=list");
  setupOLED();

  auto config = audioOutput.defaultConfig(TX_MODE);
  config.pin_bck = I2S_BCK;
  config.pin_ws = I2S_LRCK;
  config.pin_data = I2S_DATA;
  config.sample_rate = 44100;
  config.bits_per_sample = 16;
  config.channels = 2;
  config.buffer_count = 8;
  config.buffer_size = 512;
  audioOK = audioOutput.begin(config);
  if (!audioOK) { showNotice("I2S init failed"); drawScreen(); return; }

  auto volumeConfig = sdVolume.defaultConfig();
  volumeConfig.sample_rate = 44100;
  volumeConfig.volume = volumePercent / 100.0f;
  sdVolume.begin(volumeConfig);
  mp3 = new audio_tools::MP3DecoderHelix();
  decoded = new EncodedAudioStream(&sdVolume, mp3);
  scanSD();
  if (trackCount) startTrack(0);
  drawScreen();
}

void loop() {
  handleSerial();
  if (audioOK && songFile && !paused) {
    copier.copy();
    if (!songFile.available()) startTrack((currentTrack + 1) % trackCount);
  } else {
    delay(1);
  }
  static uint32_t lastDraw = 0;
  const uint32_t now = millis();
  if (displayDirty || now - lastDraw >= REDRAW_MS) {
    drawScreen();
    lastDraw = now;
  }
}