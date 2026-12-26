/*
 * id3.h - Arduino-independent tag reader: ID3v2.2/2.3/2.4, ID3v1, APEv2.
 *
 * Reads through the TagReader interface so the firmware wraps an SD File and
 * the host test wraps a memory buffer with the very same code.
 */
#pragma once

#include "cjk_text.h"

struct TagReader {
    virtual ~TagReader() {}
    virtual int read(uint8_t *buf, size_t n) = 0;  // bytes actually read
    virtual bool seek(size_t pos) = 0;
    virtual size_t size() = 0;
};

struct TrackMeta {
    char title[128];
    char artist[128];
    void clear() {
        title[0] = 0;
        artist[0] = 0;
    }
};

static inline size_t beSyncsafe(const uint8_t *p) {
    return ((size_t)(p[0] & 0x7F) << 21) | ((size_t)(p[1] & 0x7F) << 14) |
           ((size_t)(p[2] & 0x7F) << 7) | (p[3] & 0x7F);
}

static inline size_t be32(const uint8_t *p) {
    return ((size_t)p[0] << 24) | ((size_t)p[1] << 16) | ((size_t)p[2] << 8) | p[3];
}

static inline uint32_t le32(const uint8_t *p) {
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

// Undo ID3 "unsynchronisation": every 00 that directly follows FF is padding.
static inline size_t deUnsync(uint8_t *d, size_t n) {
    size_t w = 0;
    for (size_t r = 0; r < n; r++) {
        d[w++] = d[r];
        if (d[r] == 0xFF && r + 1 < n && d[r + 1] == 0x00) r++;
    }
    return w;
}

// Decode a text frame payload (after the encoding byte) into dst.
static inline void decodeTextFrame(uint8_t enc, const uint8_t *body, size_t n, char *dst,
                                   size_t cap) {
    if (cap == 0) return;
    dst[0] = 0;
    if (n == 0) return;
    decodeId3Text(enc, body, n, dst, cap);
    stripControls(dst);
    trimUtf8(dst);
}

static inline bool asciiEqIgnoreCase(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return false;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static inline bool parseId3v2(TagReader &r, TrackMeta &meta) {
    if (!r.seek(0)) return false;
    uint8_t hdr[10];
    if (r.read(hdr, 10) != 10 || memcmp(hdr, "ID3", 3) || hdr[3] < 2 || hdr[3] > 4) return false;
    const int ver = hdr[3];                 // 2, 3 or 4
    const bool tagUnsync = (hdr[5] & 0x80) != 0;
    const size_t tagEnd = 10 + beSyncsafe(hdr + 6);
    size_t pos = 10;

    if (hdr[5] & 0x40) {  // extended header
        uint8_t eh[4];
        if (r.read(eh, 4) != 4) return false;
        // v2.4: syncsafe size that counts the size field itself; v2.3: plain
        // big-endian size that does not.
        size_t skip = (ver == 4) ? beSyncsafe(eh) : be32(eh) + 4;
        pos += skip;
        if (!r.seek(pos)) return false;
    }

    const int idLen = (ver == 2) ? 3 : 4;
    const int fhLen = (ver == 2) ? 6 : 10;
    const char *titleId = (ver == 2) ? "TT2" : "TIT2";
    const char *artistId = (ver == 2) ? "TP1" : "TPE1";
    bool any = false;
    uint8_t fh[10];

    while (pos + (size_t)fhLen <= tagEnd) {
        if (r.read(fh, (size_t)fhLen) != fhLen) break;
        pos += (size_t)fhLen;
        if (fh[0] == 0) break;  // padding
        size_t fsz = (ver == 2) ? ((size_t)fh[3] << 16 | fh[4] << 8 | fh[5])
                                : (ver == 4 ? beSyncsafe(fh + 4) : be32(fh + 4));
        if (fsz == 0 || pos + fsz > tagEnd) break;  // corrupt size
        const uint8_t flags = (ver == 2) ? 0 : fh[9];

        const bool wantTitle = !meta.title[0] && !memcmp(fh, titleId, (size_t)idLen);
        const bool wantArtist = !meta.artist[0] && !memcmp(fh, artistId, (size_t)idLen);

        size_t dataPos = pos, dataLen = fsz;
        bool usable = true;
        if (ver == 3) {
            if (flags & 0xC0) usable = false;           // compressed / encrypted
            else if (flags & 0x20) {
                if (dataLen < 1) usable = false;
                else { dataPos += 1; dataLen -= 1; }    // grouping byte
            }
        } else if (ver == 4) {
            if (flags & 0x0C) usable = false;           // compressed / encrypted
            else {
                if (flags & 0x40) {
                    if (dataLen < 1) usable = false;
                    else { dataPos += 1; dataLen -= 1; }  // grouping
                }
                if (usable && (flags & 0x02)) {
                    if (dataLen < 4) usable = false;
                    else { dataPos += 4; dataLen -= 4; }  // data length indicator
                }
            }
        }

        if (usable && (wantTitle || wantArtist) && dataLen >= 1 && dataLen <= 4096 &&
            r.seek(dataPos)) {
            uint8_t buf[512];
            size_t n = (dataLen < sizeof(buf)) ? dataLen : sizeof(buf);
            if (r.read(buf, n) == (int)n) {
                if (tagUnsync || (ver == 4 && (flags & 0x01))) n = deUnsync(buf, n);
                if (n >= 1) {
                    char *dst = wantTitle ? meta.title : meta.artist;
                    decodeTextFrame(buf[0], buf + 1, n - 1, dst, sizeof(meta.title));
                    if (dst[0]) any = true;
                }
            }
        }

        pos += fsz;
        if (!r.seek(pos)) break;
    }
    return any;
}

static inline bool parseId3v1(TagReader &r, TrackMeta &meta) {
    size_t sz = r.size();
    if (sz < 128 || !r.seek(sz - 128)) return false;
    uint8_t b[128];
    if (r.read(b, 128) != 128 || memcmp(b, "TAG", 3)) return false;
    autoToUtf8(b + 3, 30, meta.title, sizeof(meta.title));
    autoToUtf8(b + 33, 30, meta.artist, sizeof(meta.artist));
    stripControls(meta.title);
    stripControls(meta.artist);
    trimUtf8(meta.title);
    trimUtf8(meta.artist);
    return meta.title[0] != 0;
}

// APEv2 (foobar2000 & friends): footer at the end, items before it, values UTF-8.
static inline bool parseApeTag(TagReader &r, TrackMeta &meta) {
    size_t sz = r.size();
    uint8_t foot[32];
    size_t footPos = 0;
    bool found = false;
    for (int back = 0; back < 2 && !found; back++) {  // possibly in front of an ID3v1 tag
        if (sz < 32 + (size_t)(128 * back)) break;
        footPos = sz - 32 - (size_t)(128 * back);
        if (!r.seek(footPos) || r.read(foot, 32) != 32) break;
        if (!memcmp(foot, "APETAGEX", 8)) found = true;
    }
    if (!found) return false;
    uint32_t tagSize = le32(foot + 12), items = le32(foot + 16);
    if (tagSize < 32 || tagSize > footPos + 32 || items > 4096) return false;
    size_t pos = footPos + 32 - tagSize;
    if (!r.seek(pos)) return false;

    bool any = false;
    for (uint32_t i = 0; i < items; i++) {
        uint8_t ih[8];
        if (r.read(ih, 8) != 8) break;
        pos += 8;
        uint32_t vlen = le32(ih), flags = le32(ih + 4);
        char key[64];
        size_t kl = 0;
        for (;;) {
            char c;
            if (r.read((uint8_t *)&c, 1) != 1) return any;
            pos++;
            if (!c) break;
            if (kl < sizeof(key) - 1) key[kl++] = c;
        }
        key[kl] = 0;

        const bool isTitle = !meta.title[0] && asciiEqIgnoreCase(key, "Title");
        const bool isArtist = !meta.artist[0] && asciiEqIgnoreCase(key, "Artist");
        if ((isTitle || isArtist) && vlen > 0 && vlen <= 4096 && !(flags & 0x06)) {
            uint8_t buf[1024];
            size_t n = (vlen < sizeof(buf)) ? vlen : sizeof(buf);
            if (r.read(buf, n) != (int)n) break;
            size_t first = 0;
            while (first < n && buf[first] != 0) first++;  // strings are NUL separated
            char *dst = isTitle ? meta.title : meta.artist;
            autoToUtf8(buf, first, dst, sizeof(meta.title));
            stripControls(dst);
            trimUtf8(dst);
            if (dst[0]) any = true;
        }
        if (!r.seek(pos + vlen)) break;
        pos += vlen;
    }
    return any;
}

// Fill title/artist, trying ID3v2, then APEv2, then ID3v1 for whatever is still
// missing (modern UTF-8 tags before legacy 30-byte ID3v1). Returns true when a title was found.
static inline bool readTags(TagReader &r, TrackMeta &meta) {
    meta.clear();
    TrackMeta t;
    for (int pass = 0; pass < 3; pass++) {
        t.clear();
        bool ok = false;
        if (pass == 0) ok = parseId3v2(r, t);
        else if (pass == 1) ok = parseApeTag(r, t);
        else ok = parseId3v1(r, t);
        if (ok) {
            if (!meta.title[0] && t.title[0]) copyUtf8(meta.title, sizeof(meta.title), t.title);
            if (!meta.artist[0] && t.artist[0]) copyUtf8(meta.artist, sizeof(meta.artist), t.artist);
        }
        if (meta.title[0] && meta.artist[0]) break;
    }
    return meta.title[0] != 0;
}
