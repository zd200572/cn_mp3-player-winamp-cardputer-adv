/*
 * 中文MP3播放器 for M5Stack Cardputer ADV
 * Chinese MP3 Player with full CJK display support (GBK / UTF-16 / UTF-8 ID3 & APEv2 tags)
 *
 * Based on M5Mp3 by VolosR (https://github.com/VolosR/M5Mp3),
 * Cardputer-Adv adaptation by AndyAiCardputer.
 *
 * Chinese support additions:
 *  - WenQuanYi Micro Hei rasterized 16px/12px bitmap fonts (GB2312 charset)
 *  - ID3v2 / ID3v1 / APEv2 tag parsing with GBK, UTF-16LE/BE and UTF-8 decoding
 *  - UTF-8 filename display (long file names from SD card)
 *  - Track/volume/brightness persisted in NVS (mutex-guarded)
 *  - Subdirectory scan + sorted playlist (skipping hidden files/folders)
 *
 * Libraries: M5Cardputer(M5Unified/M5GFX) + ESP8266Audio 1.9.7 (NOT 2.x)
 */

#include <Arduino.h>
#include <SPI.h>
#include <FS.h>
#include <SD.h>
#include <M5Cardputer.h>
#include <Preferences.h>
#include <algorithm>
#include <vector>

#include <AudioOutput.h>
#include <AudioFileSourceSD.h>
#include <AudioFileSourceID3.h>
#include <AudioGeneratorMP3.h>

#include "cjk_text.h"
#include "id3.h"

M5Canvas sprite(&M5Cardputer.Display);
M5Canvas spr(&M5Cardputer.Display);

// microSD card pins (Cardputer / Cardputer ADV)
#define SD_SCK 40
#define SD_MISO 39
#define SD_MOSI 14
#define SD_CS 12

#define MAX_FILES 500

// ======================================================================
// SD TagReader adapter for id3.h
// ======================================================================

class SdTagReader : public TagReader {
public:
    explicit SdTagReader(File &file) : _f(file) {}
    int read(uint8_t *buf, size_t n) override {
        return (int)_f.read(buf, n);
    }
    bool seek(size_t pos) override {
        return _f.seek(pos);
    }
    size_t size() override {
        return _f.size();
    }
private:
    File &_f;
};

// file path -> playlist display leaf name without extension
static String leafName(const String &path) {
    int slash = path.lastIndexOf('/');
    String leaf = (slash >= 0) ? path.substring(slash + 1) : path;
    int dot = leaf.lastIndexOf('.');
    if (dot > 0) leaf = leaf.substring(0, dot);
    return leaf;
}

// ======================================================================
// Audio output (M5.Speaker on Cardputer ADV ES8311 codec)
// ======================================================================

class AudioOutputM5CardputerSpeaker : public AudioOutput {
public:
    explicit AudioOutputM5CardputerSpeaker(m5::Speaker_Class *m5sound, uint8_t virtual_ch = 0)
        : _m5sound(m5sound), _virtual_ch(virtual_ch) {}
    virtual ~AudioOutputM5CardputerSpeaker(void) {}

    virtual bool begin(void) override { return true; }

    virtual bool ConsumeSample(int16_t sample[2]) override {
        if (_tri_buffer_index < tri_buf_size) {
            int32_t sum = (int32_t)sample[0] + (int32_t)sample[1];
            int16_t mono = (int16_t)(sum / 2);
            _tri_buffer[_tri_index][_tri_buffer_index] = mono;
            _tri_buffer_index++;
            return true;
        }
        flush();
        return false;
    }

    virtual void flush(void) override {
        if (_tri_buffer_index > 0) {
            uint32_t waitCount = 0;
            // Wait only while M5Speaker already has 2 queued/playing buffers on this channel,
            // keeping the pipeline continuously fed without inter-chunk gaps.
            while (_m5sound->isPlaying(_virtual_ch) >= 2 && waitCount < 1000) {
                vTaskDelay(1);
                waitCount++;
            }
            _m5sound->playRaw(_tri_buffer[_tri_index], _tri_buffer_index, hertz, false, 1, _virtual_ch);
            _tri_index = (_tri_index < 2) ? (_tri_index + 1) : 0;
            _tri_buffer_index = 0;
        }
    }

    virtual bool stop(void) override {
        _tri_buffer_index = 0;
        _m5sound->stop(_virtual_ch);
        return true;
    }

protected:
    m5::Speaker_Class *_m5sound;
    uint8_t _virtual_ch = 0;
    static constexpr size_t tri_buf_size = 1536;
    int16_t _tri_buffer[3][tri_buf_size];
    size_t _tri_buffer_index = 0;
    size_t _tri_index = 0;
};

// ======================================================================
// Global state
// ======================================================================

unsigned short grays[18];
unsigned short gray;
unsigned short light;

int volume = 10;        // 5..20
int bri = 0;            // 0..4
int brightness[5] = {50, 100, 150, 200, 250};

// Separated playlist cursor vs active playing track
int cursorIdx = 0;           // UI highlight cursor (Task_TFT)
volatile int playingIdx = 0; // Active/requested track index (guarded by stateMutex)
volatile bool paused = false;
volatile bool switchTrack = false;
volatile bool volChanged = false;
volatile bool pauseActionPending = false;
volatile bool rescanRequested = false;
volatile bool rescanInProgress = false;
volatile int scanFoundCount = 0;

static const char *INDEX_CACHE_PATH = "/.cnmp3_index.txt";
static const char *INDEX_CACHE_MAGIC = "#CNMP3_IDX_V1";

int g[14] = {0};
int graphSpeed = 0;
int marqueeX = 86;
int sliderPos = 0;

TaskHandle_t handleAudioTask = NULL;
SemaphoreHandle_t stateMutex = NULL;
SemaphoreHandle_t prefsMutex = NULL;
SemaphoreHandle_t listMutex = NULL;

// Playback clock (guarded by stateMutex)
unsigned long playResumeMs = 0;
unsigned long pausedElapsedMs = 0;

String audioFiles[MAX_FILES];
int fileCount = 0;

String marqueeTitle;           // guarded by stateMutex
Preferences prefs;

AudioFileSourceSD *audioFile = nullptr;
AudioFileSourceID3 *audioId3 = nullptr;
AudioGeneratorMP3 *audioMp3 = nullptr;
AudioOutputM5CardputerSpeaker *audioOut = nullptr;

// ======================================================================
// Thread-safe NVS helpers
// ======================================================================

static void savePrefLast(int idx) {
    if (xSemaphoreTake(prefsMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        prefs.putUShort("last", (uint16_t)idx);
        xSemaphoreGive(prefsMutex);
    }
}

static void savePrefVol(int v) {
    if (xSemaphoreTake(prefsMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        prefs.putUChar("vol", (uint8_t)v);
        xSemaphoreGive(prefsMutex);
    }
}

static void savePrefBri(int b) {
    if (xSemaphoreTake(prefsMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        prefs.putUChar("bri", (uint8_t)b);
        xSemaphoreGive(prefsMutex);
    }
}

// ======================================================================
// Playback clock helpers
// ======================================================================

static void resetClockLocked() {
    pausedElapsedMs = 0;
    playResumeMs = millis();
}

static void getClockSnapshot(bool &isPausedOut, unsigned long &elapsedSecOut) {
    unsigned long ms = 0;
    bool p = false;
    if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        p = paused;
        ms = pausedElapsedMs;
        if (!p && playResumeMs > 0) {
            ms += (millis() - playResumeMs);
        }
        xSemaphoreGive(stateMutex);
    }
    isPausedOut = p;
    elapsedSecOut = ms / 1000;
}

static String formatTime(unsigned long elapsedSec) {
    char timeStr[12];
    snprintf(timeStr, sizeof(timeStr), "%02lu:%02lu", elapsedSec / 60, elapsedSec % 60);
    return String(timeStr);
}

// ======================================================================
// Metadata parsing (called from Task_Audio only - single-owner SD access)
// ======================================================================

static String buildMarquee(int idx) {
    File f = SD.open(audioFiles[idx].c_str());
    if (f) {
        SdTagReader reader(f);
        TrackMeta meta;
        bool hasTitle = readTags(reader, meta);
        f.close();
        if (hasTitle && meta.title[0]) {
            if (meta.artist[0]) {
                return String(meta.artist) + " - " + String(meta.title);
            }
            return String(meta.title);
        }
    }
    return leafName(audioFiles[idx]);
}

static void publishMarqueeText(const String &text) {
    if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        marqueeTitle = text;
        marqueeX = 86;
        xSemaphoreGive(stateMutex);
    }
}

static void publishMeta(int idx) {
    publishMarqueeText(buildMarquee(idx));
}

// ======================================================================
// Boot screens
// ======================================================================

static void splashLine(const char *text, int x, int y, uint16_t color) {
    cjkDrawString(Font16, M5Cardputer.Display, text, x, y, color);
}

static void updateSplashStatus(const char *status, const char *subLine = nullptr) {
    M5Cardputer.Display.fillRect(0, 84, 240, 51, BLACK);
    if (status) {
        char buf[64];
        cjkFitText(Font16, status, 224, buf, sizeof(buf));
        int w = cjkTextWidth(Font16, buf);
        splashLine(buf, (240 - w) / 2, 88, WHITE);
    }
    if (subLine && subLine[0]) {
        char buf[96];
        cjkFitText(Font12, subLine, 224, buf, sizeof(buf));
        int w = cjkTextWidth(Font12, buf);
        cjkDrawString(Font12, M5Cardputer.Display, buf, (240 - w) / 2, 112, 0x7BEF);
    }
}

static void showSplash() {
    M5Cardputer.Display.fillScreen(BLACK);
    splashLine("中文MP3播放器", 34, 24, GREEN);
    splashLine("Chinese MP3 Player", 40, 52, 0x5555);
    updateSplashStatus("正在挂载SD卡...");
}

static void showError(const char *line1, const char *line2) {
    M5Cardputer.Display.fillScreen(BLACK);
    splashLine(line1, 40, 40, RED);
    if (line2) splashLine(line2, 30, 70, YELLOW);
}

// ======================================================================
// SD scanning (fast readdir via getNextFileName, 1 open handle at a time)
// ======================================================================

static bool isSystemOrHiddenName(const char *baseName) {
    if (!baseName || !baseName[0]) return true;
    if (baseName[0] == '.' || baseName[0] == '$') return true;
    if (asciiEqIgnoreCase(baseName, "System Volume Information")) return true;
    if (asciiEqIgnoreCase(baseName, "LOST.DIR")) return true;
    if (asciiEqIgnoreCase(baseName, "FOUND.000")) return true;
    return false;
}

static unsigned long lastScanUiMs = 0;

static void listFiles(fs::FS &fs, const String &dirname, uint8_t levels, bool showOnSplash) {
    if (fileCount >= MAX_FILES) return;

    File root = fs.open(dirname);
    if (!root || !root.isDirectory()) return;

    if (showOnSplash) {
        unsigned long now = millis();
        if (now - lastScanUiMs >= 300) {
            lastScanUiMs = now;
            char msg[48];
            snprintf(msg, sizeof(msg), "正在扫描: 已找到 %d 首", fileCount);
            updateSplashStatus(msg, dirname.c_str());
        }
    }

    std::vector<String> subdirs;
    bool isDir = false;
    while (fileCount < MAX_FILES) {
        String entry = root.getNextFileName(&isDir);
        if (entry.length() == 0) break;

        const char *raw = entry.c_str();
        const char *slash = strrchr(raw, '/');
        const char *baseName = slash ? (slash + 1) : raw;

        if (isSystemOrHiddenName(baseName)) continue;

        String fullPath = entry;
        if (!fullPath.startsWith("/")) {
            String dir = dirname;
            if (!dir.endsWith("/")) dir += "/";
            fullPath = dir + baseName;
        }

        if (isDir) {
            if (levels > 0) {
                subdirs.push_back(fullPath);
            }
        } else {
            int len = fullPath.length();
            if (len >= 4) {
                const char *ext = fullPath.c_str() + len - 4;
                if (asciiEqIgnoreCase(ext, ".mp3")) {
                    audioFiles[fileCount++] = fullPath;
                    scanFoundCount = fileCount;
                    if (showOnSplash && (millis() - lastScanUiMs >= 300)) {
                        lastScanUiMs = millis();
                        char msg[48];
                        snprintf(msg, sizeof(msg), "正在扫描: 已找到 %d 首", fileCount);
                        updateSplashStatus(msg, dirname.c_str());
                    }
                }
            }
        }
    }
    // Close parent directory handle BEFORE recursing so at most 1 FD is open.
    root.close();

    for (const String &sub : subdirs) {
        if (fileCount >= MAX_FILES) break;
        listFiles(fs, sub, levels - 1, showOnSplash);
    }
}

static void saveIndexCache() {
    File f = SD.open(INDEX_CACHE_PATH, FILE_WRITE);
    if (!f) {
        Serial.println("WARN: Failed to write index cache");
        return;
    }
    f.println(INDEX_CACHE_MAGIC);
    for (int i = 0; i < fileCount; i++) {
        f.println(audioFiles[i]);
    }
    f.close();
    Serial.printf("Saved %d tracks to %s\n", fileCount, INDEX_CACHE_PATH);
}

static bool loadIndexCache(int checkIdx) {
    unsigned long t0 = millis();
    File f = SD.open(INDEX_CACHE_PATH, FILE_READ);
    if (!f) return false;

    String header = f.readStringUntil('\n');
    header.trim();
    if (header != INDEX_CACHE_MAGIC) {
        f.close();
        return false;
    }

    fileCount = 0;
    while (f.available() && fileCount < MAX_FILES) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (line.length() > 4 && line.startsWith("/")) {
            audioFiles[fileCount++] = line;
        }
    }
    f.close();
    if (fileCount == 0) return false;

    // Quick sanity check: verify first track and last-played track still exist
    int probe = (checkIdx >= 0 && checkIdx < fileCount) ? checkIdx : 0;
    if (!SD.exists(audioFiles[0].c_str()) || (probe != 0 && !SD.exists(audioFiles[probe].c_str()))) {
        Serial.println("Index cache stale (missing file), will rescan.");
        fileCount = 0;
        return false;
    }

    scanFoundCount = fileCount;
    Serial.printf("Loaded %d MP3 files from cache in %lu ms\n", fileCount, millis() - t0);
    return true;
}

static void scanAndSaveIndex(bool showOnSplash) {
    unsigned long scanStart = millis();
    fileCount = 0;
    scanFoundCount = 0;
    lastScanUiMs = 0;
    if (showOnSplash) {
        updateSplashStatus("正在扫描: 已找到 0 首", "/");
    }
    listFiles(SD, "/", 4, showOnSplash);
    std::sort(audioFiles, audioFiles + fileCount);
    Serial.printf("Found %d MP3 files in %lu ms\n", fileCount, millis() - scanStart);
    if (fileCount > 0) {
        saveIndexCache();
    }
}

// ======================================================================
// Battery helper
// ======================================================================

static int readBatteryPercent() {
    int level = M5Cardputer.Power.getBatteryLevel();
    if (level >= 0 && level <= 100) {
        return level;
    }
    // Fallback: getBatteryVoltage() returns millivolts (e.g. 3000..4200 mV)
    int16_t mv = M5Cardputer.Power.getBatteryVoltage();
    if (mv >= 4200) return 100;
    if (mv <= 3000) return 1;
    return map(mv, 3000, 4200, 1, 100);
}

// ======================================================================
// UI drawing (Task_TFT, core 0)
// ======================================================================

void draw() {
    if (graphSpeed == 0) {
        if (rescanInProgress) {
            sprite.fillScreen(BLACK);
            cjkDrawString(Font16, sprite, "正在重新扫描SD卡...", 38, 42, GREEN);
            char msg[48];
            snprintf(msg, sizeof(msg), "已找到 %d 首", (int)scanFoundCount);
            int w = cjkTextWidth(Font16, msg);
            cjkDrawString(Font16, sprite, msg, (240 - w) / 2, 74, WHITE);
            sprite.pushSprite(0, 0);
            graphSpeed = 1;
            return;
        }

        bool isPaused = false;
        unsigned long elapsedSec = 0;
        getClockSnapshot(isPaused, elapsedSec);

        int activeTrack = playingIdx;
        int curVol = volume;

        gray = grays[15];
        light = grays[11];
        sprite.fillRect(0, 0, 240, 135, gray);
        sprite.fillRect(4, 8, 130, 122, BLACK);

        sprite.fillRect(129, 8, 5, 122, 0x0841);

        sliderPos = (fileCount > 1) ? map(cursorIdx, 0, fileCount - 1, 8, 110) : 8;
        sprite.fillRect(129, sliderPos, 5, 20, grays[2]);
        sprite.fillRect(131, sliderPos + 4, 1, 12, grays[16]);

        sprite.fillRect(4, 2, 50, 2, ORANGE);
        sprite.fillRect(84, 2, 50, 2, ORANGE);
        sprite.fillRect(190, 2, 45, 2, ORANGE);
        sprite.fillRect(190, 6, 45, 3, grays[4]);
        sprite.drawFastVLine(3, 9, 120, light);
        sprite.drawFastVLine(134, 9, 120, light);
        sprite.drawFastHLine(3, 129, 130, light);

        sprite.drawFastHLine(0, 0, 240, light);
        sprite.drawFastHLine(0, 134, 240, light);

        sprite.fillRect(139, 0, 3, 135, BLACK);
        sprite.fillRect(148, 14, 86, 42, BLACK);
        sprite.fillRect(148, 59, 86, 16, BLACK);

        sprite.fillTriangle(162, 18, 162, 26, 168, 22, GREEN);
        sprite.fillRect(162, 30, 6, 6, RED);

        sprite.drawFastVLine(143, 0, 135, light);
        sprite.drawFastVLine(238, 0, 135, light);
        sprite.drawFastVLine(138, 0, 135, light);
        sprite.drawFastVLine(148, 14, 42, light);
        sprite.drawFastHLine(148, 14, 86, light);

        // buttons
        for (int i = 0; i < 4; i++)
            sprite.fillRoundRect(148 + (i * 22), 94, 18, 18, 3, grays[4]);

        // shuffle icon
        sprite.fillRect(220, 104, 8, 2, grays[13]);
        sprite.fillRect(220, 108, 8, 2, grays[13]);
        sprite.fillTriangle(228, 102, 228, 106, 231, 105, grays[13]);
        sprite.fillTriangle(220, 106, 220, 110, 217, 109, grays[13]);

        // play/pause icon
        if (!isPaused) {
            sprite.fillRect(152, 104, 3, 6, grays[13]);
            sprite.fillRect(157, 104, 3, 6, grays[13]);
        } else {
            sprite.fillTriangle(156, 102, 156, 110, 160, 106, grays[13]);
        }

        // volume bar
        sprite.fillRoundRect(172, 82, 60, 3, 2, YELLOW);
        sprite.fillRoundRect(155 + ((curVol / 5) * 17), 80, 10, 8, 2, grays[2]);
        sprite.fillRoundRect(157 + ((curVol / 5) * 17), 82, 6, 4, 2, grays[10]);

        // brightness
        sprite.fillRoundRect(172, 124, 30, 3, 2, MAGENTA);
        sprite.fillRoundRect(172 + (bri * 5), 122, 10, 8, 2, grays[2]);
        sprite.fillRoundRect(174 + (bri * 5), 124, 6, 4, 2, grays[10]);

        // battery icon
        sprite.drawRect(206, 119, 28, 12, GREEN);
        sprite.fillRect(234, 122, 3, 6, GREEN);

        // spectrum graph
        for (int i = 0; i < 14; i++) {
            if (!isPaused) g[i] = random(1, 5);
            for (int j = 0; j < g[i]; j++)
                sprite.fillRect(172 + (i * 4), 50 - j * 3, 3, 2, grays[4]);
        }

        sprite.setTextFont(0);
        sprite.setTextDatum(0);

        // playlist (12px CJK font)
        if (xSemaphoreTake(listMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            int start = 0;
            if (cursorIdx >= 5) start = cursorIdx - 5;
            char dispBuf[128];
            for (int row = 0; row < 10; row++) {
                int i = start + row;
                if (i >= fileCount) break;
                String leaf = leafName(audioFiles[i]);
                cjkFitText(Font12, leaf.c_str(), 120, dispBuf, sizeof(dispBuf));
                uint16_t color = GREEN;
                if (i == cursorIdx) color = WHITE;
                else if (i == activeTrack) color = YELLOW;
                cjkDrawString(Font12, sprite, dispBuf, 8, 10 + (row * 12), color);
            }
            xSemaphoreGive(listMutex);
        }

        sprite.setTextColor(grays[1], gray);
        sprite.drawString("WINAMP", 150, 4);
        sprite.setTextColor(grays[2], gray);
        sprite.drawString("LIST", 58, 0);
        sprite.setTextColor(grays[4], gray);
        sprite.drawString("VOL", 150, 80);
        sprite.drawString("LIG", 150, 122);

        if (!isPaused) {
            sprite.setTextColor(grays[8], BLACK);
            sprite.drawString("P", 152, 18);
            sprite.drawString("L", 152, 27);
            sprite.drawString("A", 152, 36);
            sprite.drawString("Y", 152, 45);
        } else {
            sprite.setTextColor(grays[8], BLACK);
            sprite.drawString("S", 152, 18);
            sprite.drawString("T", 152, 27);
            sprite.drawString("O", 152, 36);
            sprite.drawString("P", 152, 45);
        }

        // Always show elapsed time (frozen when paused)
        String ts = formatTime(elapsedSec);
        cjkDrawString(Font16, sprite, ts.c_str(), 186, 18, isPaused ? grays[4] : GREEN);

        // battery percentage
        int percent = readBatteryPercent();
        sprite.setTextColor(WHITE, gray);
        sprite.setTextDatum(3);
        sprite.drawString(String(percent) + "%", 220, 121);
        sprite.setTextDatum(0);

        sprite.setTextColor(BLACK, grays[4]);
        sprite.drawString("B", 220, 96);
        sprite.drawString("N", 198, 96);
        sprite.drawString("P", 176, 96);
        sprite.drawString("A", 154, 96);

        sprite.setTextColor(BLACK, grays[5]);
        sprite.drawString(">>", 202, 103);
        sprite.drawString("<<", 180, 103);

        // marquee with Chinese track title (16px font)
        spr.fillSprite(BLACK);
        {
            String t;
            int mx = 86;
            if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(20)) == pdTRUE) {
                t = marqueeTitle;
                mx = marqueeX;
                if (t.length()) {
                    int tw = cjkTextWidth(Font16, t.c_str());
                    marqueeX -= 2;
                    if (marqueeX < -tw) marqueeX = 86;
                }
                xSemaphoreGive(stateMutex);
            }
            if (t.length()) {
                cjkDrawString(Font16, spr, t.c_str(), mx, 0, GREEN);
            }
        }
        spr.pushSprite(&sprite, 148, 59);

        sprite.pushSprite(0, 0);
    }
    graphSpeed++;
    if (graphSpeed == 4) graphSpeed = 0;
}

// ======================================================================
// Track control helper (called from Task_TFT)
// ======================================================================

static void requestTrack(int targetIdx, bool syncCursor) {
    if (fileCount <= 0) return;
    if (targetIdx < 0) targetIdx = fileCount - 1;
    if (targetIdx >= fileCount) targetIdx = 0;

    if (syncCursor) cursorIdx = targetIdx;

    if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        playingIdx = targetIdx;
        paused = false;
        resetClockLocked();
        marqueeX = 86;
        switchTrack = true;
        xSemaphoreGive(stateMutex);
    }
    savePrefLast(targetIdx);
}

// ======================================================================
// Tasks
// ======================================================================

void Task_TFT(void *pvParameters) {
    while (1) {
        M5Cardputer.update();

        if (!rescanInProgress && M5Cardputer.Keyboard.isChange() && M5Cardputer.Keyboard.isPressed()) {
            if (M5Cardputer.Keyboard.isKeyPressed('r')) {
                rescanRequested = true;
            }

            if (M5Cardputer.Keyboard.isKeyPressed('a')) {
                if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    if (!paused) {
                        if (playResumeMs > 0) {
                            pausedElapsedMs += (millis() - playResumeMs);
                        }
                        paused = true;
                        pauseActionPending = true;
                    } else {
                        playResumeMs = millis();
                        paused = false;
                    }
                    xSemaphoreGive(stateMutex);
                }
            }

            if (M5Cardputer.Keyboard.isKeyPressed('v')) {
                int nextVol = volume + 5;
                if (nextVol > 20) nextVol = 5;
                volume = nextVol;
                volChanged = true;
                savePrefVol(volume);
            }

            if (M5Cardputer.Keyboard.isKeyPressed('l')) {
                bri = (bri + 1) % 5;
                M5Cardputer.Display.setBrightness(brightness[bri]);
                savePrefBri(bri);
            }

            if (M5Cardputer.Keyboard.isKeyPressed('n')) {
                requestTrack(playingIdx + 1, true);
            }

            if (M5Cardputer.Keyboard.isKeyPressed('p')) {
                requestTrack(playingIdx - 1, true);
            }

            if (M5Cardputer.Keyboard.isKeyPressed(';')) {
                if (fileCount > 0) {
                    cursorIdx--;
                    if (cursorIdx < 0) cursorIdx = fileCount - 1;
                }
            }

            if (M5Cardputer.Keyboard.isKeyPressed('.')) {
                if (fileCount > 0) {
                    cursorIdx++;
                    if (cursorIdx >= fileCount) cursorIdx = 0;
                }
            }

            if (M5Cardputer.Keyboard.isKeyPressed(KEY_ENTER)) {
                requestTrack(cursorIdx, false);
            }

            if (M5Cardputer.Keyboard.isKeyPressed('b')) {
                int rnd = (fileCount > 1) ? (int)random(0, fileCount) : 0;
                if (fileCount > 1 && rnd == playingIdx) {
                    rnd = (rnd + 1) % fileCount;
                }
                requestTrack(rnd, true);
            }
        }
        draw();
        vTaskDelay(40 / portTICK_PERIOD_MS);
    }
}

void Task_Audio(void *pvParameters) {
    int consecutiveFailures = 0;
    bool trackProducedAudio = false;
    bool hasAutoRescanned = false;

    while (1) {
        if (rescanRequested) {
            rescanRequested = false;
            rescanInProgress = true;

            if (audioMp3 && audioMp3->isRunning()) audioMp3->stop();
            if (audioId3) { delete audioId3; audioId3 = nullptr; }
            if (audioFile) { delete audioFile; audioFile = nullptr; }
            if (audioMp3) { delete audioMp3; audioMp3 = nullptr; }
            if (audioOut) audioOut->stop();

            if (xSemaphoreTake(listMutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
                scanAndSaveIndex(false);
                xSemaphoreGive(listMutex);
            }

            consecutiveFailures = 0;
            trackProducedAudio = false;
            if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
                playingIdx = 0;
                cursorIdx = 0;
                resetClockLocked();
                paused = (fileCount == 0);
                switchTrack = (fileCount > 0);
                xSemaphoreGive(stateMutex);
            }
            if (fileCount > 0) {
                savePrefLast(0);
            } else {
                publishMarqueeText("没有找到MP3");
            }
            rescanInProgress = false;
            continue;
        }

        if (volChanged) {
            uint8_t m5Volume = map(volume, 0, 21, 0, 255);
            M5Cardputer.Speaker.setVolume(m5Volume);
            volChanged = false;
        }

        if (pauseActionPending) {
            if (audioOut) audioOut->stop();
            pauseActionPending = false;
        }

        if (switchTrack) {
            int idxToPlay = 0;
            if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                idxToPlay = playingIdx;
                switchTrack = false;
                xSemaphoreGive(stateMutex);
            }

            if (audioMp3 && audioMp3->isRunning()) {
                audioMp3->stop();
            }
            if (audioId3) {
                delete audioId3;
                audioId3 = nullptr;
            }
            if (audioFile) {
                delete audioFile;
                audioFile = nullptr;
            }
            if (audioMp3) {
                delete audioMp3;
                audioMp3 = nullptr;
            }

            trackProducedAudio = false;
            if (idxToPlay >= 0 && idxToPlay < fileCount) {
                // If cached path disappeared (SD modified externally), auto-rebuild cache once
                if (!SD.exists(audioFiles[idxToPlay].c_str()) && !hasAutoRescanned) {
                    Serial.printf("Cached file missing: %s -> auto rescan\n", audioFiles[idxToPlay].c_str());
                    hasAutoRescanned = true;
                    rescanRequested = true;
                    continue;
                }
                publishMeta(idxToPlay);  // parse tags (SD access: audio task only)
                audioFile = new AudioFileSourceSD(audioFiles[idxToPlay].c_str());
                audioId3 = new AudioFileSourceID3(audioFile);
                audioMp3 = new AudioGeneratorMP3();
                if (!audioMp3->begin(audioId3, audioOut)) {
                    Serial.printf("Failed to open/decode: %s\n", audioFiles[idxToPlay].c_str());
                    consecutiveFailures++;
                    if (consecutiveFailures >= fileCount) {
                        if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                            paused = true;
                            xSemaphoreGive(stateMutex);
                        }
                        publishMarqueeText("无可播放的MP3文件");
                    } else {
                        int nextIdx = (idxToPlay + 1) % fileCount;
                        if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                            playingIdx = nextIdx;
                            cursorIdx = nextIdx;
                            resetClockLocked();
                            switchTrack = true;
                            xSemaphoreGive(stateMutex);
                        }
                    }
                }
            }
            continue;
        }

        if (!paused && audioMp3) {
            if (audioMp3->isRunning()) {
                if (audioMp3->loop()) {
                    trackProducedAudio = true;
                    consecutiveFailures = 0;
                    // No fixed 10ms sleep while actively decoding; flush() yields when queue is full.
                    taskYIELD();
                    continue;
                }
            }

            // Reached end of file or decoder stopped
            if (!trackProducedAudio) {
                consecutiveFailures++;
            } else {
                consecutiveFailures = 0;
            }

            if (consecutiveFailures >= fileCount) {
                if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    paused = true;
                    xSemaphoreGive(stateMutex);
                }
                publishMarqueeText("无可播放的MP3文件");
                vTaskDelay(20 / portTICK_PERIOD_MS);
            } else {
                int nextIdx = 0;
                if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    nextIdx = (playingIdx + 1) % fileCount;
                    playingIdx = nextIdx;
                    cursorIdx = nextIdx;
                    resetClockLocked();
                    switchTrack = true;
                    xSemaphoreGive(stateMutex);
                }
                if (trackProducedAudio) {
                    savePrefLast(nextIdx);
                }
            }
            continue;
        }

        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

// ======================================================================
// Setup
// ======================================================================

void setup() {
    Serial.begin(115200);
    Serial.println("Chinese MP3 Player for Cardputer ADV");
    delay(300);

    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);
    M5Cardputer.Display.setRotation(1);

    stateMutex = xSemaphoreCreateMutex();
    prefsMutex = xSemaphoreCreateMutex();
    listMutex = xSemaphoreCreateMutex();

    // grayscale palette
    int co = 214;
    for (int i = 0; i < 18; i++) {
        grays[i] = M5Cardputer.Display.color565(co, co, co + 40);
        co = co - 13;
    }

    prefs.begin("cnmp3", false);
    volume = prefs.getUChar("vol", 10);
    bri = prefs.getUChar("bri", 0);
    if (bri > 4) bri = 0;
    if (volume < 5 || volume > 20) volume = 10;
    int savedLast = prefs.getUShort("last", 0);

    M5Cardputer.Display.setBrightness(brightness[bri]);
    showSplash();

    sprite.createSprite(240, 135);
    spr.createSprite(86, 16);

    // SD card (try 20MHz SPI first for fast scanning, fallback to 4MHz; max_files=16)
    SPI.begin(SD_SCK, SD_MISO, SD_MOSI);
    bool sdOk = SD.begin(SD_CS, SPI, 20000000, "/sd", 16);
    if (!sdOk) {
        Serial.println("SD 20MHz mount failed, retrying at 4MHz...");
        sdOk = SD.begin(SD_CS, SPI, 4000000, "/sd", 16);
    }
    if (!sdOk) {
        Serial.println("ERROR: SD mount failed!");
        showError("SD卡错误", "请检查SD卡后重启");
        while (1) delay(1000);
    }

    // Hold 'R' during boot to force a fresh full scan
    M5Cardputer.update();
    bool forceRescan = M5Cardputer.Keyboard.isKeyPressed('r');
    if (forceRescan || !loadIndexCache(savedLast)) {
        scanAndSaveIndex(true);
    }

    if (fileCount == 0) {
        Serial.println("No MP3 files found!");
        showError("没有找到MP3", "请把MP3文件放入SD卡");
        while (1) delay(1000);
    }
    if (savedLast >= fileCount) savedLast = 0;
    playingIdx = savedLast;
    cursorIdx = savedLast;
    resetClockLocked();

    // audio output
    M5Cardputer.Speaker.begin();
    uint8_t m5Volume = map(volume, 0, 21, 0, 255);
    M5Cardputer.Speaker.setVolume(m5Volume);
    audioOut = new AudioOutputM5CardputerSpeaker(&M5Cardputer.Speaker, 0);

    // start first track
    switchTrack = true;

    xTaskCreatePinnedToCore(Task_TFT, "Task_TFT", 20480, NULL, 2, NULL, 0);                 // core 0
    xTaskCreatePinnedToCore(Task_Audio, "Task_Audio", 20480, NULL, 3, &handleAudioTask, 1); // core 1

    Serial.println("Setup complete!");
}

void loop() {
    vTaskDelay(portMAX_DELAY);
}
