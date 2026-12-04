#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "AudioTools.h"
#include "AudioTools/AudioCodecs/CodecMP3Helix.h"
#include "BluetoothA2DPSink.h"

constexpr int I2S_BCK = 26, I2S_LRCK = 25, I2S_DATA = 27;
constexpr int SD_CLK = 18, SD_MISO = 19, SD_MOSI = 23, SD_CS = 13;
constexpr int OLED_SDA = 21, OLED_SCL = 22;
constexpr int ENC_CLK = 32, ENC_DT = 33, ENC_SW = 14;
constexpr int BATTERY_ADC_PIN = 34;

constexpr int MAX_TRACKS = 100;
constexpr uint32_t IDLE_REDRAW_MS = 250;
constexpr uint32_t UI_FRAME_MS = 40;
constexpr int ENC_DIRECTION = 1;
constexpr int ENC_TRANSITIONS = 4;
constexpr uint32_t HOLD_MS = 650;
constexpr uint32_t SKIP_GAP_MS = 250;
constexpr uint32_t VOLUME_BAR_MS = 1000;
constexpr float BATTERY_DIVIDER_RATIO = 2.0f;
constexpr float BATTERY_CALIBRATION = 1.0f;
constexpr uint32_t BATTERY_SAMPLE_MS = 100;
constexpr uint8_t BATTERY_SAMPLES = 8;
constexpr char BT_NAME[] = "ESP32_Music_Player";

enum PlayerMode : uint8_t { MODE_SD = 0, MODE_BT = 1 };
PlayerMode mode = MODE_SD;
enum Screen : uint8_t { PLAYER, MENU, TRACK_LIST };
Screen screen = PLAYER;
Preferences settings;
bool settingsOK = false;

Adafruit_SSD1306 oled(128, 64, &Wire, -1, 400000UL, 400000UL);
bool oledOK = false, sdOK = false, audioOK = false;
uint8_t oledAddress = 0;

I2SStream audioOutput;
VolumeStream sdVolume(audioOutput);
BluetoothA2DPSink bluetooth(audioOutput);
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

int selectedTrack = 0, menuIndex = 0;
bool volumeDirty = false;
uint32_t lastVolumeChange = 0, volumeBarUntil = 0, lastInteraction = 0;

struct ButtonState {
  bool lastRaw = HIGH, down = false, holdDone = false, turned = false;
  uint32_t changedAt = 0, pressedAt = 0;
  Screen origin = PLAYER;
} button;

portMUX_TYPE encoderMux = portMUX_INITIALIZER_UNLOCKED;
volatile int encoderTicks = 0;
volatile uint8_t encoderPrevious = 0;
DRAM_ATTR const int8_t encoderTable[16] = {
  0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0
};

int btRaw = 0;
uint32_t btLocalChangeAt = 0;
String btTitle, btArtist;
portMUX_TYPE metadataMux = portMUX_INITIALIZER_UNLOCKED;
char pendingTitle[160] = {}, pendingArtist[128] = {};
bool metadataChanged = false;

String marqueeText[2];
uint32_t marqueeStarted[2] = {};
bool titleScrolling = false;

int batteryPercent = -1;
uint32_t batteryAdcMv = 0, batteryMv = 0;
float filteredBatteryMv = 0;

void showNotice(const String &text) {
  notice = text;
  noticeUntil = millis() + 1600;
  displayDirty = true;
  Serial.println(text);
}

String shortName(const String &path) {
  return path.substring(path.lastIndexOf('/') + 1);
}

bool activeUntil(uint32_t deadline) {
  return deadline && int32_t(deadline - millis()) > 0;
}

float volumeGain() {
  const float v = volumePercent / 100.0f;
  return v * v;
}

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
      i = min(i + size_t(3), size_t(input.length()));
      c = ' ';
    }
    char letter = '?';
    if (c >= 32 && c <= 126) letter = char(c);
    else if (c >= 0x1EA0 && c <= 0x1EF9) {
      const char base = c <= 0x1EB7 ? 'A' : c <= 0x1EC7 ? 'E' :
                        c <= 0x1ECB ? 'I' : c <= 0x1EE3 ? 'O' :
                        c <= 0x1EF1 ? 'U' : 'Y';
      letter = char(base + ((c & 1) ? 32 : 0));
    } else if (c >= 0x0300 && c <= 0x036F) continue;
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
  name.remove(name.length() - 4);
  return displayText(name);
}

void textAt(int x, int y, const String &text, uint8_t size = 1,
            uint16_t color = SSD1306_WHITE) {
  oled.setTextSize(size);
  oled.setTextColor(color);
  oled.setCursor(x, y);
  oled.print(text);
}

void rightText(int right, int y, const String &text) {
  textAt(right - int(text.length()) * 6, y, text);
}

void drawIcon(int kind, int x, int y) {
  if (kind == 0) {
    oled.drawRoundRect(x, y, 8, 9, 1, SSD1306_WHITE);
    for (int i = 0; i < 3; ++i) oled.drawFastVLine(x + 2 + i * 2, y + 1, 3, SSD1306_WHITE);
  } else if (kind == 1) {
    oled.drawFastVLine(x + 4, y, 10, SSD1306_WHITE);
    oled.drawLine(x + 4, y, x + 8, y + 3, SSD1306_WHITE);
    oled.drawLine(x + 8, y + 3, x, y + 8, SSD1306_WHITE);
    oled.drawLine(x, y + 2, x + 8, y + 7, SSD1306_WHITE);
    oled.drawLine(x + 8, y + 7, x + 4, y + 10, SSD1306_WHITE);
  } else if (kind == 2) {
    oled.fillRect(x, y + 3, 3, 4, SSD1306_WHITE);
    oled.fillTriangle(x + 2, y + 3, x + 6, y, x + 6, y + 9, SSD1306_WHITE);
    oled.drawLine(x + 8, y + 2, x + 9, y + 4, SSD1306_WHITE);
    oled.drawLine(x + 9, y + 4, x + 8, y + 7, SSD1306_WHITE);
  } else if (kind == 3 || kind == 4) {
    const bool next = kind == 4;
    oled.fillTriangle(x + (next ? 1 : 9), y, x + (next ? 1 : 9), y + 8,
                      x + (next ? 8 : 2), y + 4, SSD1306_WHITE);
    oled.fillRect(x + (next ? 9 : 0), y, 2, 9, SSD1306_WHITE);
  } else if (kind == 5) {
    oled.drawFastVLine(x + 3, y + 1, 7, SSD1306_WHITE);
    oled.drawFastVLine(x + 8, y, 7, SSD1306_WHITE);
    oled.drawLine(x + 3, y + 1, x + 8, y, SSD1306_WHITE);
    oled.fillCircle(x + 1, y + 8, 2, SSD1306_WHITE);
    oled.fillCircle(x + 6, y + 7, 2, SSD1306_WHITE);
  } else if (kind == 6) {
    oled.drawLine(x, y + 4, x + 4, y, SSD1306_WHITE);
    oled.drawLine(x, y + 4, x + 4, y + 8, SSD1306_WHITE);
    oled.drawFastHLine(x, y + 4, 10, SSD1306_WHITE);
  } else {
    for (int i = 0; i < 3; ++i) oled.drawFastHLine(x, y + i * 4, 10, SSD1306_WHITE);
  }
}

void marquee(const String &text, int x, int y, int width, uint8_t size, int slot) {
  if (marqueeText[slot] != text) {
    marqueeText[slot] = text;
    marqueeStarted[slot] = millis();
  }
  const int glyph = 6 * size;
  const int overflow = int(text.length()) * glyph - width;
  int offset = 0;
  if (overflow > 0) {
    titleScrolling = true;
    const uint32_t leg = 2000 + uint32_t(overflow) * 30;
    const uint32_t phase = (millis() - marqueeStarted[slot]) % (leg * 2);
    const uint32_t travel = phase <= leg ? phase : leg * 2 - phase;
    offset = travel <= 1000 ? 0 : min(overflow, int((travel - 1000) / 30));
  }
  oled.setTextSize(size);
  oled.setTextColor(SSD1306_WHITE);
  for (size_t i = 0; i < text.length(); ++i) {
    const int px = x + int(i) * glyph - offset;
    if (px >= x + width) break;
    if (px + glyph <= x) continue;
    oled.setCursor(px, y);
    oled.write(text[i]);
  }
  if (x > 0) oled.fillRect(0, y, x, size * 8, SSD1306_BLACK);
  if (x + width < 128) oled.fillRect(x + width, y, 128 - x - width, size * 8, SSD1306_BLACK);
}

int estimateBatteryPercent(float millivolts) {
  const uint16_t voltage[] = {3300, 3500, 3600, 3700, 3750, 3800,
                              3850, 3900, 4000, 4100, 4200};
  const uint8_t percent[] = {0, 5, 10, 20, 35, 50, 60, 70, 85, 95, 100};
  if (millivolts <= voltage[0]) return 0;
  for (size_t i = 1; i < sizeof(voltage) / sizeof(voltage[0]); ++i) {
    if (millivolts <= voltage[i]) {
      const float fraction = (millivolts - voltage[i - 1]) /
                             float(voltage[i] - voltage[i - 1]);
      return int(percent[i - 1] + fraction * (percent[i] - percent[i - 1]) + 0.5f);
    }
  }
  return 100;
}

void updateBattery(bool immediate = false) {
  static uint32_t lastSample = 0, totalMv = 0;
  static uint8_t sampleCount = 0;
  const uint32_t now = millis();
  if (!immediate && now - lastSample < BATTERY_SAMPLE_MS) return;
  lastSample = now;
  totalMv += analogReadMilliVolts(BATTERY_ADC_PIN);
  ++sampleCount;
  if (!immediate && sampleCount < BATTERY_SAMPLES) return;
  batteryAdcMv = (totalMv + sampleCount / 2) / sampleCount;
  totalMv = 0;
  sampleCount = 0;

  const float measured = batteryAdcMv * BATTERY_DIVIDER_RATIO * BATTERY_CALIBRATION;
  const int previous = batteryPercent;
  if (measured < 2500 || measured > 4350) {
    filteredBatteryMv = 0;
    batteryMv = 0;
    batteryPercent = -1;
  } else {
    filteredBatteryMv = filteredBatteryMv == 0 ? measured :
                        filteredBatteryMv + 0.15f * (measured - filteredBatteryMv);
    batteryMv = uint32_t(filteredBatteryMv + 0.5f);
    const int estimate = estimateBatteryPercent(filteredBatteryMv);
    if (batteryPercent < 0 || abs(estimate - batteryPercent) >= 2 ||
        estimate == 0 || estimate == 100) batteryPercent = estimate;
  }
  if (previous != batteryPercent) displayDirty = true;
}

void printBatteryStatus() {
  Serial.printf("Battery ADC: %lu mV | filtered battery: %lu mV | estimate: ",
                (unsigned long)batteryAdcMv, (unsigned long)batteryMv);
  if (batteryPercent < 0) Serial.println("unknown; check divider and sense supply");
  else Serial.printf("%d%% (voltage estimate)\n", batteryPercent);
}

void drawBattery() {
  oled.drawRoundRect(108, 1, 18, 9, 1, SSD1306_WHITE);
  oled.fillRect(126, 3, 2, 5, SSD1306_WHITE);
  if (batteryPercent < 0) { textAt(114, 2, "?"); return; }
  const int bars = constrain((batteryPercent + 24) / 25, 0, 4);
  for (int i = 0; i < bars; ++i) oled.fillRect(110 + i * 4, 3, 2, 5, SSD1306_WHITE);
}

enum MenuAction : uint8_t { M_BROWSE, M_PREV, M_NEXT, M_SWITCH, M_BACK };

int menuCount() { return mode == MODE_SD ? 5 : 4; }
MenuAction menuAction(int i) {
  static const MenuAction sd[] = {M_BROWSE, M_PREV, M_NEXT, M_SWITCH, M_BACK};
  static const MenuAction bt[] = {M_PREV, M_NEXT, M_SWITCH, M_BACK};
  return mode == MODE_SD ? sd[i] : bt[i];
}

const char *menuLabel(MenuAction a) {
  switch (a) {
    case M_BROWSE: return "Browse songs";
    case M_PREV: return "Previous track";
    case M_NEXT: return "Next track";
    case M_SWITCH: return mode == MODE_SD ? "Use Bluetooth" : "Use SD card";
    default: return "Back";
  }
}

int menuIcon(MenuAction a) {
  switch (a) {
    case M_BROWSE: return 5;
    case M_PREV: return 3;
    case M_NEXT: return 4;
    case M_SWITCH: return mode == MODE_SD ? 1 : 0;
    default: return 6;
  }
}

void drawPlayer() {
  const bool connected = mode == MODE_BT && bluetooth.is_connected();
  const bool playing = audioOK && (mode == MODE_SD ? (songFile && !paused) :
                       (connected && bluetooth.get_audio_state() == ESP_A2D_AUDIO_STATE_STARTED));
  drawIcon(mode == MODE_SD ? 0 : 1, 1, 0);
  textAt(14, 2, mode == MODE_SD ? "SD" : "BT");
  if (mode == MODE_BT) {
    if (connected) oled.fillCircle(32, 5, 2, SSD1306_WHITE);
    else oled.drawCircle(32, 5, 2, SSD1306_WHITE);
  }
  drawIcon(2, 57, 0);
  rightText(99, 2, String(volumePercent));
  if (!volumePercent) oled.drawLine(57, 0, 66, 9, SSD1306_WHITE);
  drawBattery();
  oled.drawFastHLine(0, 12, 128, SSD1306_WHITE);

  String title, detail;
  if (!audioOK) { title = "Audio error"; detail = "Check Serial Monitor"; }
  else if (mode == MODE_BT) {
    title = connected ? (btTitle.length() ? btTitle : "Phone audio") : "Pair phone";
    detail = connected ? (btArtist.length() ? btArtist : playing ? "Bluetooth streaming" : "Paused / ready")
                       : BT_NAME;
  }
  else if (!sdOK || !trackCount) {
    title = sdOK ? "No songs" : "No SD card";
    detail = "FAT32 / MP3 in root";
  } else {
    title = songTitle(currentTrack);
    detail = String(paused ? "PAUSED  " : "TRACK   ") + (currentTrack + 1) + " / " + trackCount;
  }

  marquee(title, 2, 19, 124, 2, 0);
  if (activeUntil(volumeBarUntil)) {
    oled.drawRoundRect(2, 37, 100, 9, 2, SSD1306_WHITE);
    oled.fillRect(4, 39, volumePercent * 96 / 100, 5, SSD1306_WHITE);
  } else {
    textAt(2, 37, detail.substring(0, 21));
  }
  drawIcon(3, 25, 49);
  drawIcon(4, 92, 49);
  oled.fillCircle(64, 53, button.down ? 8 : 9, SSD1306_WHITE);
  if (playing) {
    oled.fillRect(61, 49, 2, 9, SSD1306_BLACK);
    oled.fillRect(66, 49, 2, 9, SSD1306_BLACK);
  } else {
    oled.fillTriangle(62, 49, 62, 57, 68, 53, SSD1306_BLACK);
  }
  if (songFile && songFile.size()) {
    const int progress = (uint64_t(songFile.position()) * 128) / songFile.size();
    oled.drawFastHLine(0, 63, progress, SSD1306_WHITE);
  }
}

void drawList(bool songs) {
  const int count = songs ? trackCount : menuCount();
  const int selected = songs ? selectedTrack : menuIndex;
  drawIcon(songs ? 5 : 7, 1, 0);
  textAt(16, 1, songs ? "LIBRARY" : "MENU");
  rightText(127, 1, count ? String(selected + 1) + "/" + String(count) : String("0/0"));
  oled.drawFastHLine(0, 11, 128, SSD1306_WHITE);
  if (!count) {
    textAt(2, 26, sdOK ? "No MP3 in SD root" : "SD not ready");
  } else {
    const int first = constrain(selected - 1, 0, max(0, count - 3));
    for (int row = 0; row < 3 && first + row < count; ++row) {
      const int index = first + row, y = 14 + row * 14;
      const String label = songs ? songTitle(index) : String(menuLabel(menuAction(index)));
      if (index == selected) marquee(label, 17, y + 3, 94, 1, 1);
      else textAt(17, y + 3, label.substring(0, 15));
      drawIcon(songs ? 5 : menuIcon(menuAction(index)), 3, y + 2);
      if (songs && index == currentTrack) oled.fillCircle(115, y + 6, 1, SSD1306_WHITE);
    }
    oled.fillRoundRect(0, 14 + (selected - first) * 14, 120, 13, 3, SSD1306_INVERSE);
    const int thumb = max(5, 40 * min(3, count) / count);
    const int thumbY = 14 + (count <= 1 ? 0 : selected * (40 - thumb) / (count - 1));
    oled.drawFastVLine(125, 14, 40, SSD1306_WHITE);
    oled.fillRect(124, thumbY, 3, thumb, SSD1306_WHITE);
  }
  textAt(3, 57, "Click:OK   Hold:Back");
}

void setScreen(Screen target) {
  if (screen == target) return;
  screen = target;
  displayDirty = true;
}

void flushOLED() {
  static uint8_t sent[1024];
  static bool sentOnce = false;
  uint8_t *buffer = oled.getBuffer();
  for (int page = 0; page < 8; ++page) {
    int first = 0, last = 127;
    if (sentOnce) {
      while (first < 128 && sent[page * 128 + first] == buffer[page * 128 + first]) ++first;
      if (first == 128) continue;
      while (last > first && sent[page * 128 + last] == buffer[page * 128 + last]) --last;
    }
    Wire.beginTransmission(oledAddress);
    const uint8_t commands[] = {0x00, SSD1306_COLUMNADDR, uint8_t(first), uint8_t(last),
                                SSD1306_PAGEADDR, uint8_t(page), uint8_t(page)};
    Wire.write(commands, sizeof(commands));
    if (Wire.endTransmission() != 0) { sentOnce = false; return; }
    for (int column = first; column <= last; column += 31) {
      const int bytes = min(31, last - column + 1);
      Wire.beginTransmission(oledAddress);
      Wire.write(uint8_t(0x40));
      Wire.write(buffer + page * 128 + column, bytes);
      if (Wire.endTransmission() != 0) { sentOnce = false; return; }
    }
    memcpy(sent + page * 128 + first, buffer + page * 128 + first, last - first + 1);
  }
  sentOnce = true;
}

void drawScreen() {
  if (!oledOK) return;
  titleScrolling = false;
  oled.clearDisplay();
  if (screen == PLAYER) drawPlayer();
  else drawList(screen == TRACK_LIST);
  if (notice.length() && activeUntil(noticeUntil)) {
    oled.fillRoundRect(1, 46, 126, 17, 4, SSD1306_WHITE);
    textAt(4, 51, notice.substring(0, 20), 1, SSD1306_BLACK);
  }
  flushOLED();
  displayDirty = false;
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
  oledAddress = address;
  oledOK = oled.begin(SSD1306_SWITCHCAPVCC, address, true, false);
  oled.setTextWrap(false);
  Wire.setClock(400000);
  Serial.printf("OLED 0x%02X: %s\n", address, oledOK ? "OK" : "FAILED");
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
      if (trackCount < MAX_TRACKS) tracks[trackCount++] = name.startsWith("/") ? name : "/" + name;
      else limited = true;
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

void skipID3(File &file) {
  uint8_t header[10];
  if (file.read(header, sizeof(header)) == sizeof(header) &&
      header[0] == 'I' && header[1] == 'D' && header[2] == '3' &&
      !(header[6] & 0x80) && !(header[7] & 0x80) &&
      !(header[8] & 0x80) && !(header[9] & 0x80)) {
    const uint32_t size = (uint32_t(header[6]) << 21) | (uint32_t(header[7]) << 14) |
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
  sdVolume.setVolume(volumeGain());
  copier.begin(*decoded, songFile);
  currentTrack = index;
  if (screen != TRACK_LIST) selectedTrack = index;
  paused = false;
  displayDirty = true;
  Serial.print("Playing: ");
  Serial.println(tracks[index]);
  return true;
}

bool stepTrack(int step) {
  if (!trackCount) { showNotice("No songs on SD"); return false; }
  int index = currentTrack >= 0 ? currentTrack : (step > 0 ? -1 : 0);
  for (int tries = 0; tries < trackCount; ++tries) {
    index = ((index + step) % trackCount + trackCount) % trackCount;
    if (startTrack(index)) return true;
  }
  return false;
}

void togglePlayback() {
  if (mode == MODE_BT) {
    if (!audioOK) return;
    if (!bluetooth.is_connected()) showNotice("Connect phone first");
    else if (bluetooth.get_audio_state() == ESP_A2D_AUDIO_STATE_STARTED) bluetooth.pause();
    else bluetooth.play();
    displayDirty = true;
    return;
  }
  if (songFile && currentTrack >= 0) paused = !paused;
  else if (trackCount) startTrack(selectedTrack);
  displayDirty = true;
}

void changeTrack(int movement) {
  if (!movement || !audioOK) return;
  if (mode == MODE_BT) {
    if (!bluetooth.is_connected()) showNotice("Connect phone first");
    else if (movement > 0) bluetooth.next();
    else bluetooth.previous();
    displayDirty = true;
    return;
  }
  stepTrack(movement > 0 ? 1 : -1);
  displayDirty = true;
}

void applyVolume() {
  if (mode == MODE_BT) {
    btRaw = (volumePercent * 127 + 50) / 100;
    bluetooth.set_volume(btRaw);
    btLocalChangeAt = millis();
  } else {
    sdVolume.setVolume(volumeGain());
  }
  volumeDirty = true;
  lastVolumeChange = millis();
  displayDirty = true;
}

void onMetadata(uint8_t attribute, const uint8_t *value) {
  if (!value) return;
  portENTER_CRITICAL(&metadataMux);
  if (attribute == ESP_AVRC_MD_ATTR_TITLE) strlcpy(pendingTitle, (const char *)value, sizeof(pendingTitle));
  else if (attribute == ESP_AVRC_MD_ATTR_ARTIST) strlcpy(pendingArtist, (const char *)value, sizeof(pendingArtist));
  metadataChanged = true;
  portEXIT_CRITICAL(&metadataMux);
}

void onBTConnection(esp_a2d_connection_state_t state, void *context) {
  if (state != ESP_A2D_CONNECTION_STATE_DISCONNECTED) return;
  portENTER_CRITICAL(&metadataMux);
  pendingTitle[0] = pendingArtist[0] = 0;
  metadataChanged = true;
  portEXIT_CRITICAL(&metadataMux);
}

void updateMetadata() {
  char title[sizeof(pendingTitle)], artist[sizeof(pendingArtist)];
  portENTER_CRITICAL(&metadataMux);
  const bool changed = metadataChanged;
  if (changed) {
    memcpy(title, pendingTitle, sizeof(title));
    memcpy(artist, pendingArtist, sizeof(artist));
    metadataChanged = false;
  }
  portEXIT_CRITICAL(&metadataMux);
  if (changed) {
    btTitle = displayText(String(title));
    btArtist = displayText(String(artist));
    displayDirty = true;
  }
}

void startBluetooth() {
  bluetooth.set_auto_reconnect(false);
  bluetooth.set_avrc_metadata_attribute_mask(ESP_AVRC_MD_ATTR_TITLE | ESP_AVRC_MD_ATTR_ARTIST);
  bluetooth.set_avrc_metadata_callback(onMetadata);
  bluetooth.set_on_connection_state_changed(onBTConnection);
  bluetooth.start(BT_NAME);
  btRaw = (volumePercent * 127 + 50) / 100;
  bluetooth.set_volume(btRaw);
  Serial.print("Bluetooth name: ");
  Serial.println(BT_NAME);
}

void switchMode(PlayerMode target) {
  if (target == mode) { setScreen(PLAYER); return; }
  if (!settingsOK) { showNotice("Settings unavailable"); return; }
  settings.putUChar("mode", target);
  settings.putUChar("volume", volumePercent);
  if (mode == MODE_SD && currentTrack >= 0) settings.putString("song", tracks[currentTrack]);
  showNotice(target == MODE_SD ? "Restart -> SD" : "Restart -> Bluetooth");
  drawScreen();
  delay(250);
  ESP.restart();
}

void startSdPlayer() {
  auto volumeConfig = sdVolume.defaultConfig();
  volumeConfig.sample_rate = 44100;
  volumeConfig.volume = volumeGain();
  sdVolume.begin(volumeConfig);
  mp3 = new audio_tools::MP3DecoderHelix();
  decoded = new EncodedAudioStream(&sdVolume, mp3);
  scanSD();
  if (!trackCount) return;
  int resume = 0;
  const String saved = settingsOK ? settings.getString("song", "") : "";
  for (int i = 0; i < trackCount; ++i) if (tracks[i] == saved) { resume = i; break; }
  startTrack(resume);
}

void ARDUINO_ISR_ATTR encoderISR() {
  const uint8_t next = (digitalRead(ENC_CLK) << 1) | digitalRead(ENC_DT);
  portENTER_CRITICAL_ISR(&encoderMux);
  encoderTicks += encoderTable[(encoderPrevious << 2) | next];
  encoderPrevious = next;
  portEXIT_CRITICAL_ISR(&encoderMux);
}

void runMenuAction(MenuAction action) {
  switch (action) {
    case M_BROWSE:
      selectedTrack = currentTrack >= 0 ? currentTrack : 0;
      setScreen(TRACK_LIST);
      break;
    case M_PREV: changeTrack(-1); setScreen(PLAYER); break;
    case M_NEXT: changeTrack(1); setScreen(PLAYER); break;
    case M_SWITCH: switchMode(mode == MODE_SD ? MODE_BT : MODE_SD); break;
    default: setScreen(PLAYER); break;
  }
}

void onClick() {
  if (screen == PLAYER) togglePlayback();
  else if (screen == TRACK_LIST) { if (startTrack(selectedTrack)) setScreen(PLAYER); }
  else runMenuAction(menuAction(menuIndex));
  displayDirty = true;
}

void onHold() {
  if (screen == TRACK_LIST) setScreen(MENU);
  else if (screen == MENU) setScreen(PLAYER);
  else { menuIndex = 0; setScreen(MENU); }
}

void handleButton() {
  const uint32_t now = millis();
  const bool raw = digitalRead(ENC_SW);
  if (raw != button.lastRaw) { button.lastRaw = raw; button.changedAt = now; }
  if ((raw == LOW) != button.down && now - button.changedAt >= 25) {
    button.down = raw == LOW;
    lastInteraction = now;
    if (button.down) {
      button.pressedAt = now;
      button.holdDone = button.turned = false;
      button.origin = screen;
    } else if (!button.holdDone && !button.turned && button.origin == screen) {
      onClick();
    }
    displayDirty = true;
  }
  if (button.down && !button.holdDone && !button.turned && now - button.pressedAt >= HOLD_MS) {
    button.holdDone = true;
    onHold();
    lastInteraction = now;
  }
}

void handleEncoder() {
  portENTER_CRITICAL(&encoderMux);
  const int steps = encoderTicks / ENC_TRANSITIONS;
  encoderTicks -= steps * ENC_TRANSITIONS;
  portEXIT_CRITICAL(&encoderMux);
  const int movement = steps * ENC_DIRECTION;
  if (!movement) return;
  const uint32_t now = millis();
  lastInteraction = now;

  if (button.down) {
    if (screen == PLAYER) {
      static uint32_t lastSkip = 0;
      button.turned = true;
      if (now - lastSkip >= SKIP_GAP_MS) { lastSkip = now; changeTrack(movement); }
    }
    return;
  }
  if (screen == MENU) {
    const int count = menuCount();
    menuIndex = ((menuIndex + movement) % count + count) % count;
  } else if (screen == TRACK_LIST && trackCount) {
    selectedTrack = ((selectedTrack + movement) % trackCount + trackCount) % trackCount;
  } else if (screen == PLAYER && audioOK) {
    static uint32_t lastTurn = 0;
    const int step = (lastTurn && now - lastTurn < 65) ? 4 : 2;
    lastTurn = now;
    const int before = volumePercent;
    volumePercent = constrain(volumePercent + movement * step, 0, 100);
    if (volumePercent != before) applyVolume();
    volumeBarUntil = now + VOLUME_BAR_MS;
  }
  displayDirty = true;
}

void handleSerial() {
  while (Serial.available()) {
    const char key = Serial.read();
    if (key == 'b') switchMode(MODE_BT);
    else if (key == 's') switchMode(MODE_SD);
    else if (key == 't') printBatteryStatus();
    else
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
  Serial.println("\nESP32 SD / Bluetooth player");
  Serial.println("Serial: s=SD, b=Bluetooth, p=play/pause, n=next, v=previous, l=list, t=battery");
  Serial.println("Encoder: turn=volume, click=play/pause, hold=menu, press+turn=skip");

  settingsOK = settings.begin("music-player", false);
  if (settingsOK) {
    mode = settings.getUChar("mode", MODE_SD) == MODE_BT ? MODE_BT : MODE_SD;
    volumePercent = constrain(int(settings.getUChar("volume", 50)), 0, 100);
  }
  pinMode(ENC_CLK, INPUT_PULLUP);
  pinMode(ENC_DT, INPUT_PULLUP);
  pinMode(ENC_SW, INPUT_PULLUP);
  encoderPrevious = (digitalRead(ENC_CLK) << 1) | digitalRead(ENC_DT);
  attachInterrupt(digitalPinToInterrupt(ENC_CLK), encoderISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENC_DT), encoderISR, CHANGE);
  pinMode(BATTERY_ADC_PIN, INPUT);
  analogReadResolution(12);
  analogSetPinAttenuation(BATTERY_ADC_PIN, ADC_11db);
  updateBattery(true);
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

  if (mode == MODE_BT) startBluetooth();
  else startSdPlayer();
  drawScreen();
}

void loop() {
  handleButton();
  handleEncoder();
  handleSerial();
  updateMetadata();
  updateBattery();

  if (audioOK && songFile && !paused) {
    copier.copy();
    if (!songFile.available()) stepTrack(1);
  } else {
    delay(1);
  }
  const uint32_t now = millis();

  static uint32_t lastBluetoothPoll = 0;
  if (mode == MODE_BT && audioOK && now - lastBluetoothPoll >= 250 &&
      now - btLocalChangeAt >= 500) {
    lastBluetoothPoll = now;
    const int raw = bluetooth.get_volume();
    if (raw != btRaw) {
      btRaw = raw;
      volumePercent = (raw * 100 + 63) / 127;
      volumeDirty = true;
      lastVolumeChange = now;
      volumeBarUntil = now + VOLUME_BAR_MS;
      displayDirty = true;
    }
  }
  if (volumeDirty && now - lastVolumeChange >= 2000) {
    if (settingsOK) settings.putUChar("volume", volumePercent);
    volumeDirty = false;
  }
  if (screen == MENU && !button.down && now - lastInteraction >= 20000) setScreen(PLAYER);

  static uint32_t lastDraw = 0;
  const uint32_t gap = (displayDirty || titleScrolling) ? UI_FRAME_MS : IDLE_REDRAW_MS;
  if (now - lastDraw >= gap) {
    drawScreen();
    lastDraw = now;
  }
}