// Host test for src/cjk_text.h + src/id3.h: the exact code the firmware runs,
// compiled on a PC. Build & run through hosttest/run_tests.py.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "cjk_text.h"
#include "id3.h"
#include "expect_gbk.h"  // generated from Python's gbk codec by run_tests.py

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...)                                          \
    do {                                                          \
        if (cond) {                                               \
            g_pass++;                                             \
        } else {                                                  \
            g_fail++;                                             \
            std::printf("  FAIL %s:%d  ", __FILE__, __LINE__);    \
            std::printf(__VA_ARGS__);                             \
            std::printf("\n");                                    \
        }                                                         \
    } while (0)
#define SECTION(name) std::printf("\n== %s\n", name)

static std::string hex(const uint8_t *p, size_t n) {
    static const char *d = "0123456789ABCDEF";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

// ------------------------------------------------------------------ T1
// The function that shipped in the first firmware, verbatim.
static inline uint16_t gbkLookupOld(uint16_t gbk) {
    int lo = 0, hi = GBK2UNI_COUNT - 1;
    uint32_t key = ((uint32_t)gbk) << 16;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint32_t v = GBK2UNI[mid];
        if (v == key) return (uint16_t)(v & 0xFFFF);
        if (v < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}

static void t1_old_vs_new() {
    SECTION("T1  the shipped bug: gbkLookup compared the whole (gbk<<16|uni) word against (gbk<<16)");
    int oldHits = 0;
    for (int i = 0; i < GBK2UNI_COUNT; i++) oldHits += (gbkLookupOld((uint16_t)(GBK2UNI[i] >> 16)) != 0);
    std::printf("  old gbkLookup: non-zero results over all %d GBK codes = %d\n", GBK2UNI_COUNT, oldHits);
    CHECK(oldHits == 0, "old implementation was expected to fail for every code");
    int newMiss = 0;
    for (int i = 0; i < GBK2UNI_COUNT; i++) newMiss += (gbkLookup((uint16_t)(GBK2UNI[i] >> 16)) != (uint16_t)GBK2UNI[i]);
    std::printf("  new gbkLookup: misses over all %d GBK codes = %d\n", GBK2UNI_COUNT, newMiss);
    CHECK(newMiss == 0, "new implementation must return every stored codepoint");
}

// ------------------------------------------------------------------ T2/T3
static void t2_gbk_words() {
    SECTION("T2  GBK bytes -> UTF-8 for real words (through gbkToUtf8)");
    for (int i = 0; i < GBK_SAMPLES_COUNT; i++) {
        const GbkSample &s = GBK_SAMPLES[i];
        char out[128];
        gbkToUtf8(s.gbk, s.len, out, sizeof(out));
        bool ok = !strcmp(out, s.utf8);
        CHECK(ok, "sample %d: got %s want %s", i, hex((const uint8_t *)out, strlen(out)).c_str(),
              hex((const uint8_t *)s.utf8, strlen(s.utf8)).c_str());
    }
    std::printf("  %d words checked\n", GBK_SAMPLES_COUNT);
}

static void t3_gbk_table() {
    SECTION("T3  every GBK code against Python's gbk codec (independent reference)");
    int bad = 0;
    for (int i = 0; i < GBK_PAIRS_COUNT; i++) {
        uint16_t got = gbkLookup((uint16_t)GBK_PAIRS[i][0]);
        if (got != (uint16_t)GBK_PAIRS[i][1]) {
            if (bad < 5) std::printf("  gbk %04X -> %04X, codec says %04X\n", GBK_PAIRS[i][0], got, GBK_PAIRS[i][1]);
            bad++;
        }
    }
    std::printf("  %d codes checked, %d wrong\n", GBK_PAIRS_COUNT, bad);
    CHECK(bad == 0, "table disagrees with the codec");
    const uint16_t badCodes[] = {0x0080, 0x00A1, 0x4040, 0x7F7F, 0x8080, 0xA1FF, 0xFF00, 0xFFFF};
    for (size_t i = 0; i < sizeof(badCodes) / sizeof(badCodes[0]); i++)
        CHECK(gbkLookup(badCodes[i]) == 0, "code %04X is not valid GBK", badCodes[i]);
}

// ------------------------------------------------------------------ T4/T5
static const uint8_t UTF8_QT[] = {0xE6, 0x99, 0xB4, 0xE5, 0xA4, 0xA9};        // 晴天
static const uint8_t GBK_QT[] = {0xC7, 0xE7, 0xCC, 0xEC};
static const uint8_t UTF8_MIX[] = {'A', 'B', 0xE6, 0x99, 0xB4, 0xE5, 0xA4, 0xA9};

static void t4_utf8_check() {
    SECTION("T4  utf8Check: UTF-8 vs GBK detection");
    size_t vl = 0;
    CHECK(utf8Check((const uint8_t *)"Hello 123", 9, &vl) == U8_YES, "ASCII");
    CHECK(utf8Check(UTF8_QT, sizeof(UTF8_QT), &vl) == U8_YES, "UTF-8 CJK");
    CHECK(utf8Check(GBK_QT, sizeof(GBK_QT), &vl) == U8_NO, "GBK CJK must not be taken for UTF-8");
    CHECK(utf8Check(UTF8_MIX, sizeof(UTF8_MIX), &vl) == U8_YES, "ASCII+CJK");
    CHECK(utf8Check(UTF8_MIX, sizeof(UTF8_MIX) - 1, &vl) == U8_TRUNC && vl == 5, "cut inside last char -> TRUNC at %u", (unsigned)vl);
    CHECK(utf8Check((const uint8_t *)"ab\xC3", 3, &vl) == U8_NO, "ASCII + partial tail without any multibyte char is ambiguous -> NO");
    const uint8_t bad[] = {0x80, 0x41};
    CHECK(utf8Check(bad, 2, &vl) == U8_NO && vl == 0, "stray continuation byte");
    const uint8_t over[] = {0xC0, 0x80};
    CHECK(utf8Check(over, 2, &vl) == U8_NO, "C0 lead is never valid");
}

static void t5_auto() {
    SECTION("T5  autoToUtf8 (ID3 enc=0 path) + buffer safety");
    char out[64];
    autoToUtf8(GBK_QT, sizeof(GBK_QT), out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "GBK -> UTF-8, got %s", hex((const uint8_t *)out, strlen(out)).c_str());
    autoToUtf8(UTF8_QT, sizeof(UTF8_QT), out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "UTF-8 stays UTF-8");
    // ID3v1-style fixed width padding
    uint8_t padded[30];
    memcpy(padded, GBK_QT, 4);
    memset(padded + 4, 0, 26);
    autoToUtf8(padded, 30, out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "GBK + NUL padding");
    // small cap: must stay valid UTF-8, NUL-terminated, never overflow
    struct {
        uint32_t a;
        char buf[7];
        uint32_t b;
    } guard;
    for (size_t cap = 0; cap <= 7; cap++) {
        guard.a = 0xAAAAAAAA;
        guard.b = 0xBBBBBBBB;
        memset(guard.buf, 0xCC, sizeof(guard.buf));
        size_t n = autoToUtf8(UTF8_QT, sizeof(UTF8_QT), guard.buf, cap);
        CHECK(guard.a == 0xAAAAAAAA && guard.b == 0xBBBBBBBB, "canary smashed at cap %u", (unsigned)cap);
        if (cap) CHECK(n < cap, "len %u must leave room for NUL (cap %u)", (unsigned)n, (unsigned)cap);
        else CHECK(n == 0, "cap 0 must return len 0, got %u", (unsigned)n);
        if (cap) CHECK(guard.buf[n] == 0, "not NUL-terminated at cap %u", (unsigned)cap);
        CHECK(utf8Check((const uint8_t *)guard.buf, n, 0) == U8_YES, "split codepoint at cap %u", (unsigned)cap);
    }
    autoToUtf8(UTF8_MIX, sizeof(UTF8_MIX) - 1, out, sizeof(out));  // truncated UTF-8 tag
    CHECK(!strcmp(out, "AB\xE6\x99\xB4"), "truncated UTF-8 keeps the whole chars only");
    uint8_t gbkTailBad[] = {0xC7, 0xE7, 0xCC};  // GBK cut in the middle of the 2nd char
    autoToUtf8(gbkTailBad, 3, out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4"), "GBK cut mid-character drops only the partial byte");
}

// ------------------------------------------------------------------ T6
static void t6_decode() {
    SECTION("T6  decodeId3Text for every encoding byte");
    char out[128];
    uint8_t gbkBody[8];
    gbkBody[0] = 0;  // enc
    memcpy(gbkBody + 1, GBK_QT, 4);
    decodeId3Text(gbkBody[0], gbkBody + 1, 4, out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "enc=0 GBK");

    decodeId3Text(0, UTF8_QT, sizeof(UTF8_QT), out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "enc=0 mislabelled UTF-8");

    decodeId3Text(3, UTF8_QT, sizeof(UTF8_QT), out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "enc=3 UTF-8");

    const uint8_t le[] = {0xFF, 0xFE, 0x74, 0x66, 0x29, 0x59};  // U+6674 晴, U+5929 天
    decodeId3Text(1, le, sizeof(le), out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "enc=1 UTF-16LE + BOM, got %s", hex((const uint8_t *)out, strlen(out)).c_str());
    const uint8_t be[] = {0xFE, 0xFF, 0x66, 0x74, 0x59, 0x29};
    decodeId3Text(1, be, sizeof(be), out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "enc=1 UTF-16BE + BOM");
    const uint8_t leNoBom[] = {'A', 0, 'B', 0, 0x74, 0x66, 0x29, 0x59, 0, 0};
    decodeId3Text(1, leNoBom, sizeof(leNoBom), out, sizeof(out));
    CHECK(!strcmp(out, "AB\xE6\x99\xB4\xE5\xA4\xA9"), "enc=1 UTF-16LE without BOM");
    decodeId3Text(2, be + 2, sizeof(be) - 2, out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "enc=2 UTF-16BE");
    const uint8_t mis[] = {0xC7, 0xE7, 0xCC, 0xEC, 0, 0};
    decodeId3Text(1, mis, sizeof(mis), out, sizeof(out));
    CHECK(!strcmp(out, "\xE6\x99\xB4\xE5\xA4\xA9"), "enc=1 label on GBK bytes falls back to auto detection");
    // multi-value: only the first string
    const uint8_t multi[] = {'H', 'i', 0, 't', 'h', 'e', 'r', 'e', 0};
    decodeId3Text(0, multi, sizeof(multi), out, sizeof(out));
    CHECK(!strcmp(out, "Hi"), "enc=0 NUL separated values -> first only");
    const uint8_t multi16[] = {'A', 0, 'B', 0, 0, 0, 'C', 0, 0, 0};
    decodeId3Text(1, multi16, sizeof(multi16), out, sizeof(out));
    CHECK(!strcmp(out, "AB"), "enc=1 NUL separated values -> first only");
    // surrogate pair (U+1F3B5 musical note) and a lone low surrogate
    const uint8_t emoji[] = {0xFF, 0xFE, 0x3C, 0xD8, 0xB5, 0xDF, 0x00, 0xDC};
    decodeId3Text(1, emoji, sizeof(emoji), out, sizeof(out));
    CHECK(!strcmp(out, "\xF0\x9F\x8E\xB5\xEF\xBF\xBD"), "surrogate pair + lone low surrogate -> U+1F3B5 + U+FFFD, got %s",
          hex((const uint8_t *)out, strlen(out)).c_str());
    decodeId3Text(9, UTF8_QT, sizeof(UTF8_QT), out, sizeof(out));
    CHECK(out[0] == 0, "unknown encoding byte -> empty, not garbage");

    // frame wrapper strips control characters and trims: UTF-16LE " A\nB "
    uint8_t body[] = {1, 0xFF, 0xFE, 0x20, 0, 0x41, 0, 0x0A, 0, 0x42, 0, 0x20, 0};
    char dst[16];
    decodeTextFrame(body[0], body + 1, sizeof(body) - 1, dst, sizeof(dst));
    CHECK(!strcmp(dst, "AB"), "control chars stripped + trimmed, got %s", hex((const uint8_t *)dst, strlen(dst)).c_str());
}

// ------------------------------------------------------------------ file builders
typedef std::vector<uint8_t> B;

static B bytes(const char *s) {
    B v;
    while (*s) v.push_back((uint8_t)*s++);
    return v;
}
static B operator+(B a, const B &b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
static B fixed(const B &v, size_t n) {
    B r = v;
    r.resize(n, 0);
    return r;
}
static B le32b(uint32_t x) {
    B v;
    for (int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i)));
    return v;
}
static B be32b(uint32_t x) {
    B v;
    for (int i = 3; i >= 0; i--) v.push_back((uint8_t)(x >> (8 * i)));
    return v;
}
static B syncsafe(uint32_t x) {
    B v;
    v.push_back((x >> 21) & 0x7F);
    v.push_back((x >> 14) & 0x7F);
    v.push_back((x >> 7) & 0x7F);
    v.push_back(x & 0x7F);
    return v;
}
// UTF-8 literal -> UTF-16 bytes (with surrogate pairs), optionally with BOM
static B utf16(const char *utf8, bool be, bool bom) {
    B v;
    if (bom) {
        v.push_back(be ? 0xFE : 0xFF);
        v.push_back(be ? 0xFF : 0xFE);
    }
    const char *p = utf8;
    uint32_t cp;
    while ((cp = utf8Next(p)) != 0) {
        uint16_t units[2];
        int n = 0;
        if (cp >= 0x10000) {
            uint32_t x = cp - 0x10000;
            units[n++] = (uint16_t)(0xD800 + (x >> 10));
            units[n++] = (uint16_t)(0xDC00 + (x & 0x3FF));
        } else {
            units[n++] = (uint16_t)cp;
        }
        for (int i = 0; i < n; i++) {
            v.push_back(be ? (uint8_t)(units[i] >> 8) : (uint8_t)units[i]);
            v.push_back(be ? (uint8_t)units[i] : (uint8_t)(units[i] >> 8));
        }
    }
    return v;
}
static B text(uint8_t enc, const B &b) {
    B v;
    v.push_back(enc);
    return v + b;
}
static B frame(int ver, const char *id, const B &payload, uint8_t flags = 0) {
    B f;
    if (ver == 2) {
        for (int i = 0; i < 3; i++) f.push_back((uint8_t)id[i]);
        f.push_back((uint8_t)(payload.size() >> 16));
        f.push_back((uint8_t)(payload.size() >> 8));
        f.push_back((uint8_t)payload.size());
    } else {
        for (int i = 0; i < 4; i++) f.push_back((uint8_t)id[i]);
        f = f + (ver == 4 ? syncsafe((uint32_t)payload.size()) : be32b((uint32_t)payload.size()));
        f.push_back(0);
        f.push_back(flags);
    }
    return f + payload;
}
static B id3v2(int ver, const B &frames, uint8_t flags = 0, const B &ext = B()) {
    B v = {'I', 'D', '3', (uint8_t)ver, 0, flags};
    return v + syncsafe((uint32_t)(frames.size() + ext.size())) + ext + frames;
}
static const B &audio() {
    static B a;
    if (a.empty())
        for (int i = 0; i < 200; i++) a = a + B{0xFF, 0xFB, 0x90, 0x64};
    return a;
}
static B id3v1(const B &title, const B &artist) {
    return bytes("TAG") + fixed(title, 30) + fixed(artist, 30) + fixed(B(), 30) + fixed(bytes("2020"), 4) +
           fixed(B(), 30) + B{0x11};
}
static B apeItem(const char *key, const B &value, uint32_t flags = 0) {
    return le32b((uint32_t)value.size()) + le32b(flags) + bytes(key) + B{0} + value;
}
static B ape(const B &items, int count) {
    B foot = bytes("APETAGEX") + le32b(2000) + le32b((uint32_t)(items.size() + 32)) + le32b((uint32_t)count) +
             le32b(0) + fixed(B(), 8);
    return items + foot;
}

struct MemReader : TagReader {
    B data;
    size_t p;
    explicit MemReader(const B &d) : data(d), p(0) {}
    virtual int read(uint8_t *buf, size_t n) override {
        if (p >= data.size()) return 0;
        size_t c = std::min(n, data.size() - p);
        memcpy(buf, &data[p], c);
        p += c;
        return (int)c;
    }
    virtual bool seek(size_t pos) override {
        if (pos > data.size()) return false;
        p = pos;
        return true;
    }
    virtual size_t size() override { return data.size(); }
};

static const char *QT = "\xE6\x99\xB4\xE5\xA4\xA9";  // 晴天
static const char *ZJL = "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6";  // 周杰伦

static void expectTags(const char *what, const B &file, const char *title, const char *artist) {
    MemReader r(file);
    TrackMeta m;
    readTags(r, m);
    bool ok = !strcmp(m.title, title) && !strcmp(m.artist, artist);
    CHECK(ok, "%s: title=%s artist=%s", what, hex((const uint8_t *)m.title, strlen(m.title)).c_str(),
          hex((const uint8_t *)m.artist, strlen(m.artist)).c_str());
}

// ------------------------------------------------------------------ T7
static void t7_tags() {
    SECTION("T7  tag readers on synthetic MP3 files");
    B gbkTitle(GBK_QT, GBK_QT + 4), gbkArtist(GBK_SAMPLES[0].gbk, GBK_SAMPLES[0].gbk + GBK_SAMPLES[0].len);

    {  // a. ID3v2.3, GBK text, other frames interleaved
        B fr = frame(3, "TALB", text(0, bytes("Album"))) + frame(3, "TIT2", text(0, gbkTitle)) +
              frame(3, "TYER", text(0, bytes("2003"))) + frame(3, "TPE1", text(0, gbkArtist));
        expectTags("v2.3 GBK", id3v2(3, fr) + audio(), QT, ZJL);
    }
    {  // b. ID3v2.3 with extended header
        B ext = be32b(6) + B{0, 0} + be32b(0);
        B fr = frame(3, "TIT2", text(0, gbkTitle)) + frame(3, "TPE1", text(0, gbkArtist));
        expectTags("v2.3 + extended header", id3v2(3, fr, 0x40, ext) + audio(), QT, ZJL);
    }
    {  // c. ID3v2.4: syncsafe sizes, UTF-16LE, data length indicator flag
        B fr = frame(4, "TIT2", syncsafe(7) + text(1, utf16(QT, false, true)), 0x02) +
              frame(4, "TPE1", text(1, utf16(ZJL, false, true)));
        expectTags("v2.4 UTF-16LE + DLI flag", id3v2(4, fr) + audio(), QT, ZJL);
    }
    {  // d. ID3v2.4 grouping flag; ID3v2.4 UTF-8 (enc=3)
        B fr = frame(4, "TIT2", B{0x33} + text(0, gbkTitle), 0x40) + frame(4, "TPE1", text(3, bytes(ZJL)));
        expectTags("v2.4 grouping flag + enc=3", id3v2(4, fr) + audio(), QT, ZJL);
    }
    {  // e. ID3v2.2 (TT2/TP1, 3-byte frame sizes), UTF-16BE
        B fr = frame(2, "TT2", text(1, utf16(QT, true, true))) + frame(2, "TP1", text(0, gbkArtist));
        expectTags("v2.2", id3v2(2, fr) + audio(), QT, ZJL);
    }
    {  // f. padding after the frames
        B fr = frame(3, "TIT2", text(0, gbkTitle)) + fixed(B(), 64);
        expectTags("v2.3 + padding", id3v2(3, fr) + audio(), QT, "");
    }
    {  // g. unsynchronisation (v2.3: whole tag). UTF-16BE BOM + "A" + 0x00FF + "B"
        //    Every FF followed by 00 (including BOM FE FF -> 00 41) gets a 00 inserted after FF.
        B t = B{1, 0xFE, 0xFF, 0x00, 0x00, 0x41, 0x00, 0xFF, 0x00, 0x00, 0x42};
        B fr = frame(3, "TIT2", t);
        char want[] = "A\xC3\xBF" "B";
        expectTags("v2.3 unsynchronised", id3v2(3, fr, 0x80) + audio(), want, "");
    }
    {  // h. v2 holds only TALB -> ID3v1 fills title/artist
        B fr = frame(3, "TALB", text(0, bytes("Album")));
        expectTags("v2.3 (no title) + ID3v1 GBK", id3v2(3, fr) + audio() + id3v1(gbkTitle, gbkArtist), QT, ZJL);
    }
    {  // i. ID3v1 only: GBK, and UTF-8
        expectTags("ID3v1 GBK", audio() + id3v1(gbkTitle, gbkArtist), QT, ZJL);
        expectTags("ID3v1 UTF-8", audio() + id3v1(bytes(QT), bytes(ZJL)), QT, ZJL);
        MemReader r(audio() + id3v1(fixed(bytes(" "), 30), fixed(bytes(" "), 30)));
        TrackMeta m;
        CHECK(readTags(r, m) == false && m.title[0] == 0, "ID3v1 full of spaces -> no title");
    }
    {  // j. v2 title + v1 artist are merged
        B fr = frame(3, "TIT2", text(0, gbkTitle));
        expectTags("v2 title + v1 artist", id3v2(3, fr) + audio() + id3v1(bytes("unused"), gbkArtist), QT, ZJL);
    }
    {  // k. APEv2 only, with a binary cover art item to skip
        B items = apeItem("Cover Art (Front)", bytes("jpgdata"), 0x02) + apeItem("Title", bytes(ZJL)) +
                  apeItem("Artist", B(GBK_QT, GBK_QT + 4));
        expectTags("APEv2 (UTF-8 title, GBK artist)", audio() + ape(items, 3), ZJL, QT);
    }
    {  // k2. APEv2 sitting in front of an ID3v1 tag
        B items = apeItem("Title", bytes(ZJL)) + apeItem("Artist", bytes(QT));
        expectTags("APEv2 + ID3v1 behind it", audio() + ape(items, 2) + id3v1(bytes("x"), bytes("y")), ZJL, QT);
    }
    {  // l. corrupt sizes
        B fr = frame(3, "TIT2", text(0, gbkTitle));
        B bad = fr;
        bad[10] = 0x7F;  // frame size far beyond the tag
        expectTags("v2.3 corrupt frame size", id3v2(3, bad) + audio() + id3v1(gbkTitle, gbkArtist), QT, ZJL);
        expectTags("v2 tag claiming a huge size", B{'I', 'D', '3', 3, 0, 0, 0x7F, 0x7F, 0x7F, 0x7F} + audio(), "", "");
        expectTags("empty file", B(), "", "");
        expectTags("4-byte file", B{1, 2, 3, 4}, "", "");
        expectTags("10-byte ID3 header only", B{'I', 'D', '3', 3, 0, 0, 0, 0, 0, 5}, "", "");
        expectTags("ID3v2.1 header (unsupported)", B{'I', 'D', '3', 1, 0, 0, 0, 0, 0, 10, 0} + audio(), "", "");
    }
    {  // m. long titles: cut on a codepoint boundary, never split
        B longGbk;
        for (int i = 0; i < 40; i++) longGbk.insert(longGbk.end(), GBK_QT, GBK_QT + 4);  // 80 CJK chars
        B fr = frame(3, "TIT2", text(0, longGbk));
        MemReader r(id3v2(3, fr) + audio());
        TrackMeta m;
        CHECK(readTags(r, m), "long title parsed");
        CHECK(utf8Check((const uint8_t *)m.title, strlen(m.title), 0) == U8_YES, "long title is valid UTF-8");
        CHECK(strlen(m.title) <= sizeof(m.title) - 1 && strlen(m.title) % 3 == 0, "long title = whole chars only (%u bytes)", (unsigned)strlen(m.title));
    }
}

// ------------------------------------------------------------------ T8/T9
struct Canvas {
    int w, h;
    std::vector<uint8_t> px;
    int drawRectCalls, fillRectCalls;
    Canvas(int W, int H) : w(W), h(H), px((size_t)(W * H), 0), drawRectCalls(0), fillRectCalls(0) {}
    void put(int x, int y) {
        if (x >= 0 && y >= 0 && x < w && y < h) px[(size_t)y * w + x] = 255;
    }
    void fillRect(int x, int y, int rw, int rh, uint16_t) {
        fillRectCalls++;
        for (int j = 0; j < rh; j++)
            for (int i = 0; i < rw; i++) put(x + i, y + j);
    }
    void drawRect(int x, int y, int rw, int rh, uint16_t) {
        drawRectCalls++;
        for (int i = 0; i < rw; i++) put(x + i, y), put(x + i, y + rh - 1);
        for (int j = 0; j < rh; j++) put(x, y + j), put(x + rw - 1, y + j);
    }
    size_t ink() const {
        size_t n = 0;
        for (size_t i = 0; i < px.size(); i++) n += (px[i] != 0);
        return n;
    }
    bool writePgm(const char *path) const {
        FILE *f = fopen(path, "wb");
        if (!f) return false;
        std::fprintf(f, "P5\n%d %d\n255\n", w, h);
        bool ok = fwrite(&px[0], 1, px.size(), f) == px.size();
        fclose(f);
        return ok;
    }
};

static void t8_font() {
    SECTION("T8  font lookup, measuring, fitting, drawing");
    CHECK(fontFind(Font16, 'A') >= 0 && fontFind(Font16, 0x4E2D) >= 0 && fontFind(Font16, 0x5468) >= 0, "basic glyphs present");
    CHECK(fontFind(Font16, 0x9FFF) < 0, "U+9FFF is outside GB2312 -> missing");
    CHECK(fontFind(Font16, 0xAC00) < 0, "Hangul is outside GB2312 -> missing");
    for (int cp = 0x21; cp < 0x7F; cp++) CHECK(fontFind(Font16, cp) >= 0 && fontFind(Font12, cp) >= 0, "ASCII %02X", cp);

    int w = cjkTextWidth(Font16, "\xE4\xB8\xAD\xE6\x96\x87" "AB");  // 中文AB
    CHECK(w == cjkAdvance(Font16, 0x4E2D) + cjkAdvance(Font16, 0x6587) + cjkAdvance(Font16, 'A') + cjkAdvance(Font16, 'B'), "width 中文AB = %d", w);
    CHECK(cjkTextWidth(Font16, "") == 0 && cjkTextWidth(Font12, "") == 0, "empty string width 0");

    char out[64];
    cjkFitText(Font12, "01", 120, out, sizeof(out));
    CHECK(!strcmp(out, "01"), "short text untouched");
    cjkFitText(Font12, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9", 120, out, sizeof(out));  // 周杰伦 - 晴天
    CHECK(!strcmp(out, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9"), "fits -> untouched, got %s", hex((const uint8_t *)out, strlen(out)).c_str());
    const char *longName = "\xE5\xA4\x9C\xE7\xA9\xBA\xE4\xB8\xAD\xE6\x9C\x80\xE4\xBA\xAE\xE7\x9A\x84\xE6\x98\x9F - \xE9\x80\x83\xE8\xB7\x91\xE8\xAE\xA1\xE5\x88\x92 (2011 live)";  // 夜空中最亮的星 - 逃跑计划 (2011 live)
    cjkFitText(Font12, longName, 120, out, sizeof(out));
    size_t ol = strlen(out);
    CHECK(ol >= 3 && !strcmp(out + ol - 3, "..."), "long text ends with ...");
    CHECK(cjkTextWidth(Font12, out) <= 120, "fitted width %d <= 120", cjkTextWidth(Font12, out));
    CHECK(utf8Check((const uint8_t *)out, ol, 0) == U8_YES, "fitted text is valid UTF-8 (no split codepoint)");
    CHECK(strncmp(out, longName, ol - 3) == 0, "fitted text is a prefix of the original");
    cjkFitText(Font12, longName, 120, out, 8);  // tiny cap
    CHECK(strlen(out) < 8 && utf8Check((const uint8_t *)out, strlen(out), 0) == U8_YES, "tiny cap: %s", hex((const uint8_t *)out, strlen(out)).c_str());
    cjkFitText(Font12, longName, 5, out, sizeof(out));  // nothing fits
    CHECK(!strcmp(out, "..."), "maxW smaller than one char -> ...");

    // every CJK glyph has ink (spaces and rare missing TTF symbols excluded)
    int empty = 0, emptyCjk = 0;
    for (int i = 0; i < FONT16_COUNT; i++) {
        const uint8_t *bits = FONT16_DATA + i * FONT16_ENTRY_SIZE + 2;
        int ink = 0;
        for (int k = 0; k < 32; k++) ink += __builtin_popcount(bits[k]);
        uint16_t cp = FONT16_CP[i];
        if (ink == 0 && cp != ' ' && cp != 0x3000) {
            empty++;
            if (cp >= 0x4E00 && cp <= 0x9FFF) emptyCjk++;
        }
    }
    std::printf("  FONT16 glyphs with no ink (besides spaces): %d of %d (CJK empty: %d)\n", empty, FONT16_COUNT, emptyCjk);
    CHECK(emptyCjk == 0, "CJK glyphs must not be empty");

    Canvas c(240, 16);
    cjkDrawString(Font16, c, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9", 0, 0, 1);
    CHECK(c.drawRectCalls == 0, "common Chinese text must not hit the missing-glyph fallback");
    CHECK(c.ink() > 150, "ink %u", (unsigned)c.ink());
    Canvas d(60, 16);
    cjkDrawString(Font16, d, "\xED\x95\x9C", 0, 0, 1);  // U+D55C (Hangul): not in font
    CHECK(d.drawRectCalls == 1, "missing glyph draws exactly one hollow box, got %d", d.drawRectCalls);
    Canvas e(10, 16);
    cjkDrawString(Font16, e, "", 0, 0, 1);
    CHECK(e.ink() == 0, "empty string draws nothing");
    cjkDrawString(Font16, e, " ", 0, 0, 1);
    CHECK(e.ink() == 0, "space draws nothing");
}

// every literal main.cpp puts on screen (plus sample list / marquee lines)
static void t9_screen(const char *outPath) {
    SECTION("T9  render a 240x135 screen mock with the on-device strings");
    Canvas s(240, 135);
    const char *splash[] = {"\xE4\xB8\xAD\xE6\x96\x87MP3\xE6\x92\xAD\xE6\x94\xBE\xE5\x99\xA8",  // 中文MP3播放器
                            "Chinese MP3 Player", "\xE6\xAD\xA3\xE5\x9C\xA8\xE6\x89\xAB\xE6\x8F\x8FSD\xE5\x8D\xA1..."};  // 正在扫描SD卡...
    cjkDrawString(Font16, s, splash[0], 34, 26, 1);
    cjkDrawString(Font16, s, splash[1], 40, 56, 1);
    cjkDrawString(Font16, s, splash[2], 52, 92, 1);
    for (int i = 0; i < 3; i++) CHECK(cjkTextWidth(Font16, splash[i]) <= 240, "splash line %d wider than the screen", i);

    Canvas list(130, 12 * 10);
    const char *rows[] = {
        "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9",                 // 周杰伦 - 晴天
        "\xE9\x99\x88\xE5\xA5\x95\xE8\xBF\x85 - \xE5\x8D\x81\xE5\xB9\xB4 (Live)",          // 陈奕迅 - 十年 (Live)
        "Beyond - \xE6\xB5\xB7\xE9\x98\x94\xE5\xA4\xA9\xE7\xA9\xBA",                       // Beyond - 海阔天空
        "01 - \xE7\xA8\xBB\xE9\xA6\x99",                                                   // 01 - 稻香
        "\xE5\xA4\x9C\xE7\xA9\xBA\xE4\xB8\xAD\xE6\x9C\x80\xE4\xBA\xAE\xE7\x9A\x84\xE6\x98\x9F - \xE9\x80\x83\xE8\xB7\x91\xE8\xAE\xA1\xE5\x88\x92"  // 夜空中最亮的星 - 逃跑计划
    };
    char buf[128];
    for (int i = 0; i < 5; i++) {
        cjkFitText(Font12, rows[i], 120, buf, sizeof(buf));
        Canvas one(130, 12);
        cjkDrawString(Font12, one, buf, 8, 0, 1);
        CHECK(one.drawRectCalls == 0, "list row %d hit the missing-glyph fallback", i);
        for (int y = 0; y < 12; y++)
            for (int x = 0; x < 130; x++)
                if (one.px[(size_t)y * 130 + x]) s.put(x, 10 + i * 12 + y);
    }

    Canvas mq(86, 16);
    cjkDrawString(Font16, mq, "\xE9\x80\x83\xE8\xB7\x91\xE8\xAE\xA1\xE5\x88\x92 - \xE5\xA4\x9C\xE7\xA9\xBA\xE4\xB8\xAD\xE6\x9C\x80\xE4\xBA\xAE\xE7\x9A\x84\xE6\x98\x9F", 0, 0, 1);  // 逃跑计划 - 夜空中最亮的星
    CHECK(mq.drawRectCalls == 0, "marquee hit the missing-glyph fallback");
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 86; x++)
            if (mq.px[(size_t)y * 86 + x]) s.put(148 + x, 59 + y);

    // error screens
    Canvas err(240, 50);
    cjkDrawString(Font16, err, "SD\xE5\x8D\xA1\xE9\x94\x99\xE8\xAF\xAF", 40, 4, 1);               // SD卡错误
    cjkDrawString(Font16, err, "\xE8\xAF\xB7\xE6\xA3\x80\xE6\x9F\xA5 SD\xE5\x8D\xA1\xE5\x90\x8E\xE9\x87\x8D\xE5\x90\xAF", 30, 28, 1);  // 请检查SD卡后重启
    CHECK(err.drawRectCalls == 0, "error screen hit the missing-glyph fallback");
    CHECK(cjkTextWidth(Font16, "\xE6\xB2\xA1\xE6\x9C\x89\xE6\x89\xBE\xE5\x88\xB0MP3") <= 240 &&
          cjkTextWidth(Font16, "\xE8\xAF\xB7\xE6\x8A\x8AMP3\xE6\x96\x87\xE4\xBB\xB6\xE6\x94\xBE\xE5\x85\xA5SD\xE5\x8D\xA1") <= 240, "error screens fit the width");

    CHECK(s.writePgm(outPath), "could not write %s", outPath);
    std::printf("  screen mock ink: %u px -> %s\n", (unsigned)s.ink(), outPath);
}

// ------------------------------------------------------------------ T10 end to end
static void t10_end_to_end() {
    SECTION("T10 end to end: GBK-tagged file on the SD card -> what the screen shows");
    // a file called "02.mp3" whose Chinese lives only in a GBK ID3v2.3 tag
    B gbkTitle(GBK_QT, GBK_QT + 4), gbkArtist(GBK_SAMPLES[0].gbk, GBK_SAMPLES[0].gbk + GBK_SAMPLES[0].len);
    B fr = frame(3, "TPE1", text(0, gbkArtist)) + frame(3, "TIT2", text(0, gbkTitle));
    B file = id3v2(3, fr) + audio();

    MemReader r(file);
    TrackMeta m;
    bool ok = readTags(r, m);
    CHECK(ok, "tags read");
    char list[128], marquee[160];
    cjkFitText(Font12, m.title, 120, list, sizeof(list));
    CHECK(!strcmp(list, QT), "list row = title, got %s", hex((const uint8_t *)list, strlen(list)).c_str());
    copyUtf8(marquee, sizeof(marquee), m.artist);
    utf8Append(marquee, sizeof(marquee), " - ");
    utf8Append(marquee, sizeof(marquee), m.title);
    CHECK(!strcmp(marquee, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9"), "marquee = artist - title, got %s",
          hex((const uint8_t *)marquee, strlen(marquee)).c_str());
    Canvas c(200, 16);
    cjkDrawString(Font16, c, marquee, 0, 0, 1);
    CHECK(c.drawRectCalls == 0 && c.ink() > 150, "marquee renders CJK ink=%u", (unsigned)c.ink());
    CHECK(utf8Check((const uint8_t *)marquee, strlen(marquee), 0) == U8_YES, "marquee is valid UTF-8");
}

// ------------------------------------------------------------------ T11 fuzz
static void t11_fuzz() {
    SECTION("T11 fuzz: garbage must not hang or crash the tag readers");
    uint32_t seed = 12345;
    int found = 0;
    for (int iter = 0; iter < 30000; iter++) {
        seed = seed * 1664525u + 1013904223u;
        size_t n = (seed >> 8) % 700;
        B buf(n);
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1664525u + 1013904223u;
            buf[i] = (uint8_t)(seed >> 16);
        }
        switch (iter % 5) {
            case 0:
                if (n >= 10) { buf[0] = 'I'; buf[1] = 'D'; buf[2] = '3'; buf[3] = (uint8_t)(2 + (seed % 3)); }
                break;
            case 1:
                if (n >= 128) { buf[n - 128] = 'T'; buf[n - 127] = 'A'; buf[n - 126] = 'G'; }
                break;
            case 2:
                if (n >= 32) { const char *k = "APETAGEX"; for (int i = 0; i < 8; i++) buf[n - 32 + i] = (uint8_t)k[i]; }
                break;
            default:
                break;
        }
        MemReader r(buf);
        TrackMeta m;
        found += readTags(r, m);
        CHECK(utf8Check((const uint8_t *)m.title, strlen(m.title), 0) == U8_YES, "fuzz iter %d produced invalid UTF-8 title %s", iter,
              hex((const uint8_t *)m.title, strlen(m.title)).c_str());
        CHECK(utf8Check((const uint8_t *)m.artist, strlen(m.artist), 0) == U8_YES, "fuzz iter %d produced invalid UTF-8 artist", iter);
        // reader must never read past what it owns
        CHECK(r.p <= r.data.size(), "fuzz iter %d: reader position out of range", iter);
    }
    std::printf("  30000 random buffers, %d happened to yield a title\n", found);
}

int main(int argc, char **argv) {
    const char *out = (argc > 1) ? argv[1] : "out_screen.pgm";
    t1_old_vs_new();
    t2_gbk_words();
    t3_gbk_table();
    t4_utf8_check();
    t5_auto();
    t6_decode();
    t7_tags();
    t8_font();
    t9_screen(out);
    t10_end_to_end();
    t11_fuzz();
    std::printf("\nRESULT: %d passed, %d failed -> %s\n", g_pass, g_fail, g_fail ? "PROBLEMS FOUND" : "ALL CHECKS PASSED");
    return g_fail ? 1 : 0;
}
