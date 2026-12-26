/*
 * cjk_text.h - Arduino-independent text pipeline for Chinese display.
 *
 *   font lookup (1bpp bitmap fonts from make_font.py)
 *   UTF-8 decoding / encoding with codepoint-safe truncation
 *   GBK -> Unicode (the encoding most Chinese ID3 tags use)
 *
 * Deliberately free of Arduino types so the same code is compiled by the
 * firmware (src/main.cpp) and by the host test (hosttest/test_all.cpp).
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "font_cjk16.h"
#include "font_cjk12.h"
#include "gbk2uni.h"

// ======================================================================
// Fonts
// ======================================================================

struct CjkFont {
    const uint16_t *cps;  // sorted codepoints, binary search
    const uint8_t *data;  // per glyph: [0]=advance px, [1]=0, [2..]=1bpp rows
    int count;
    int entrySize;
    int cellW;
    int cellH;
};

static const CjkFont Font16 = {FONT16_CP, FONT16_DATA, FONT16_COUNT, FONT16_ENTRY_SIZE,
                              FONT16_CELL_W, FONT16_CELL_H};
static const CjkFont Font12 = {FONT12_CP, FONT12_DATA, FONT12_COUNT, FONT12_ENTRY_SIZE,
                              FONT12_CELL_W, FONT12_CELL_H};

// ======================================================================
// UTF-8
// ======================================================================

// Decode one codepoint at *p (advances it). Returns 0 at the NUL terminator.
static inline uint32_t utf8Next(const char *&p) {
    uint8_t c = (uint8_t)*p;
    if (!c) return 0;
    if (c < 0x80) {
        p++;
        return c;
    }
    int len;
    uint32_t cp;
    if ((c & 0xE0) == 0xC0) {
        len = 2;
        cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        len = 3;
        cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        len = 4;
        cp = c & 0x07;
    } else {
        p++;
        return 0xFFFD;
    }
    for (int i = 1; i < len; i++) {
        uint8_t cc = (uint8_t)p[i];
        if ((cc & 0xC0) != 0x80) {
            p++;
            return 0xFFFD;
        }
        cp = (cp << 6) | (cc & 0x3F);
    }
    p += len;
    return cp;
}

// Write cp at out[len] keeping out NUL-terminated inside cap. A codepoint is
// never split: returns len unchanged when the whole character does not fit.
static inline size_t utf8PutCp(char *out, size_t cap, size_t len, uint32_t cp) {
    char t[4];
    int n;
    if (cp < 0x80) {
        t[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        t[0] = (char)(0xC0 | (cp >> 6));
        t[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        t[0] = (char)(0xE0 | (cp >> 12));
        t[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        t[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        t[0] = (char)(0xF0 | (cp >> 18));
        t[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        t[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        t[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (len + (size_t)n + 1 > cap) return len;
    memcpy(out + len, t, (size_t)n);
    len += (size_t)n;
    out[len] = 0;
    return len;
}

// Copy src into dst (cap bytes, always NUL-terminated). Cuts only on a
// codepoint boundary, stepping back over continuation bytes.
static inline void copyUtf8(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    size_t n = strlen(src);
    size_t c = (n < cap) ? n : cap - 1;
    while (c > 0 && c < n && ((uint8_t)src[c] & 0xC0) == 0x80) c--;
    memcpy(dst, src, c);
    dst[c] = 0;
}

static inline void utf8Append(char *dst, size_t cap, const char *src) {
    size_t len = strlen(dst);
    if (len + 1 >= cap) return;
    copyUtf8(dst + len, cap - len, src);
}

enum U8Kind { U8_NO = 0, U8_YES = 1, U8_TRUNC = 2 };

// Classify a byte string.
//   U8_YES    : entirely valid UTF-8 (ASCII included)
//   U8_TRUNC  : valid UTF-8 with multibyte chars, but the last 1-3 bytes are an
//               incomplete sequence (e.g. a tag cut off mid-character)
//   U8_NO     : not UTF-8 (for Chinese tags in practice: GBK)
// When not U8_YES, *validLen receives the length of the valid prefix.
static inline U8Kind utf8Check(const uint8_t *p, size_t n, size_t *validLen) {
    size_t i = 0;
    bool multi = false;
    while (i < n) {
        uint8_t c = p[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        int len;
        if (c >= 0xC2 && c <= 0xDF) len = 2;
        else if (c >= 0xE0 && c <= 0xEF) len = 3;
        else if (c >= 0xF0 && c <= 0xF4) len = 4;
        else {
            if (validLen) *validLen = i;
            return U8_NO;
        }
        size_t rem = n - i;
        if (rem < (size_t)len) {
            // cut inside a sequence: only call it "truncated UTF-8" if what is
            // left is a consistent partial sequence after real UTF-8 text
            bool partial = true;
            for (size_t k = 1; k < rem; k++) {
                uint8_t cc = p[i + k];
                if ((cc & 0xC0) != 0x80) {
                    partial = false;
                    break;
                }
                if (k == 1) {
                    if ((c == 0xE0 && cc < 0xA0) || (c == 0xED && cc >= 0xA0) ||
                        (c == 0xF0 && cc < 0x90) || (c == 0xF4 && cc >= 0x90)) {
                        partial = false;
                        break;
                    }
                }
            }
            if (validLen) *validLen = i;
            return (partial && multi) ? U8_TRUNC : U8_NO;
        }
        for (int k = 1; k < len; k++) {
            uint8_t cc = p[i + k];
            if ((cc & 0xC0) != 0x80) {
                if (validLen) *validLen = i;
                return U8_NO;
            }
            if (k == 1) {
                if ((c == 0xE0 && cc < 0xA0) || (c == 0xED && cc >= 0xA0) ||
                    (c == 0xF0 && cc < 0x90) || (c == 0xF4 && cc >= 0x90)) {
                    if (validLen) *validLen = i;
                    return U8_NO;
                }
            }
        }
        i += (size_t)len;
        multi = true;
    }
    if (validLen) *validLen = n;
    return U8_YES;
}

// Remove control characters (line breaks some taggers embed etc.) in place.
// UTF-8 continuation bytes are >= 0x80 and therefore untouched.
static inline void stripControls(char *s) {
    size_t r = 0, w = 0;
    while (s[r]) {
        uint8_t c = (uint8_t)s[r];
        if (c >= 0x20 && c != 0x7F) s[w++] = s[r];
        r++;
    }
    s[w] = 0;
}

static inline void trimUtf8(char *s) {
    size_t n = strlen(s), a = 0;
    while (a < n && (s[a] == ' ' || s[a] == '\t')) a++;
    while (n > a && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (a) memmove(s, s + a, n - a);
    s[n - a] = 0;
}

// ======================================================================
// Font lookup / measuring / drawing
// ======================================================================

static inline int fontFind(const CjkFont &f, uint32_t cp) {
    if (cp > 0xFFFF) return -1;
    int lo = 0, hi = f.count - 1;
    uint16_t key = (uint16_t)cp;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint16_t c = f.cps[mid];
        if (c == key) return mid;
        if (c < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

static inline int cjkAdvance(const CjkFont &f, uint32_t cp) {
    int i = fontFind(f, cp);
    return (i < 0) ? f.cellW : f.data[i * f.entrySize];
}

static inline int cjkTextWidth(const CjkFont &f, const char *s) {
    int w = 0;
    const char *p = s;
    uint32_t cp;
    while ((cp = utf8Next(p)) != 0) w += cjkAdvance(f, cp);
    return w;
}

// Copy s into out cut to maxW pixels at a codepoint boundary, ending in "..."
// when something was cut.
static inline void cjkFitText(const CjkFont &f, const char *s, int maxW, char *out, size_t cap) {
    if (cap == 0) return;
    int w = 0;
    size_t fit = 0;
    bool cut = false;
    const char *p = s;
    while (*p) {
        const char *q = p;
        uint32_t cp = utf8Next(q);
        int a = cjkAdvance(f, cp);
        if (w + a > maxW) {
            cut = true;
            break;
        }
        w += a;
        fit = (size_t)(q - s);
        p = q;
    }
    if (cut) {
        const int dots = cjkAdvance(f, '.') * 3;
        while (fit > 0 && w + dots > maxW) {
            size_t j = fit;
            do {
                j--;
            } while (j > 0 && ((uint8_t)s[j] & 0xC0) == 0x80);  // back to the lead byte
            const char *q = s + j;
            w -= cjkAdvance(f, utf8Next(q));
            fit = j;
        }
        if (cap < 4) {
            copyUtf8(out, cap, "...");
            return;
        }
        if (fit + 4 > cap) {
            fit = cap - 4;
            while (fit > 0 && ((uint8_t)s[fit] & 0xC0) == 0x80) fit--;
        }
        memcpy(out, s, fit);
        memcpy(out + fit, "...", 3);
        out[fit + 3] = 0;
        return;
    }
    copyUtf8(out, cap, s);
}

// dst needs fillRect(x, y, w, h, color) and drawRect(x, y, w, h, color),
// i.e. M5Canvas / M5GFX. Characters missing from the font draw a hollow box.
template <typename T>
static inline void cjkDrawString(const CjkFont &f, T &dst, const char *s, int x, int y,
                                 uint16_t color) {
    const char *p = s;
    uint32_t cp;
    int stride = (f.cellW + 7) / 8;
    while ((cp = utf8Next(p)) != 0) {
        int i = fontFind(f, cp);
        int adv = f.cellW;
        if (i >= 0) {
            const uint8_t *e = f.data + i * f.entrySize;
            adv = e[0];
            const uint8_t *bits = e + 2;
            for (int row = 0; row < f.cellH; row++) {
                const uint8_t *line = bits + row * stride;
                int run = -1;
                for (int col = 0; col <= f.cellW; col++) {
                    bool on = col < f.cellW && (line[col >> 3] & (0x80 >> (col & 7)));
                    if (on) {
                        if (run < 0) run = col;
                    } else if (run >= 0) {
                        dst.fillRect(x + run, y + row, col - run, 1, color);
                        run = -1;
                    }
                }
            }
        } else if (cp != ' ') {
            dst.drawRect(x, y, f.cellW - 2, f.cellH - 2, color);
        }
        x += adv;
    }
}

// ======================================================================
// GBK -> Unicode
// ======================================================================

// GBK2UNI[i] = (gbk_code << 16) | unicode, sorted by gbk_code.
// Returns 0 for codes that are not GBK.
static inline uint16_t gbkLookup(uint16_t gbk) {
    int lo = 0, hi = GBK2UNI_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint32_t v = GBK2UNI[mid];
        uint16_t g = (uint16_t)(v >> 16);  // compare the key half only
        if (g == gbk) return (uint16_t)v;
        if (g < gbk) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}

// Decode GBK bytes to UTF-8 in out. Bytes that do not form a GBK character are
// dropped (never emitted as garbage).
static inline size_t gbkToUtf8(const uint8_t *p, size_t n, char *out, size_t cap) {
    if (cap == 0) return 0;
    size_t len = 0;
    for (size_t i = 0; i < n;) {
        uint8_t c = p[i];
        uint32_t cp;
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if (c == 0x80) {
            cp = 0x20AC;  // euro sign, the one single-byte GBK extension
            i += 1;
        } else if (i + 1 < n) {
            cp = gbkLookup((uint16_t)((c << 8) | p[i + 1]));
            if (!cp) {
                i += 1;
                continue;
            }
            i += 2;
        } else {
            break;
        }
        len = utf8PutCp(out, cap, len, cp);
    }
    out[len] = 0;
    return len;
}

// Decode "bytes of unknown single-byte encoding" as UTF-8 when they are valid
// UTF-8, otherwise as GBK. ID3 enc=0 nominally means Latin-1, but in the wild
// it carries both UTF-8 and GBK.
static inline size_t autoToUtf8(const uint8_t *p, size_t n, char *out, size_t cap) {
    if (cap == 0) return 0;
    out[0] = 0;
    while (n && (p[n - 1] == 0 || p[n - 1] == ' ')) n--;  // fixed-width padding
    if (!n) return 0;
    size_t vl = 0;
    U8Kind k = utf8Check(p, n, &vl);
    if (k == U8_TRUNC) n = vl;  // drop the partial character at the end
    if (k == U8_NO) return gbkToUtf8(p, n, out, cap);
    size_t c = (n < cap) ? n : cap - 1;
    while (c > 0 && c < n && ((uint8_t)p[c] & 0xC0) == 0x80) c--;
    memcpy(out, p, c);
    out[c] = 0;
    return c;
}

// Decode the body of an ID3 text frame (everything after the encoding byte).
// Only the first value of a NUL-separated list is returned.
static inline size_t decodeId3Text(uint8_t enc, const uint8_t *d, size_t n, char *out, size_t cap) {
    if (cap == 0) return 0;
    out[0] = 0;
    if (enc == 0 || enc == 3) {
        size_t first = 0;
        while (first < n && d[first] != 0) first++;
        return autoToUtf8(d, first, out, cap);
    }
    if (enc == 1 || enc == 2) {
        bool be = (enc == 2);
        size_t off = 0;
        if (enc == 1) {
            if (n >= 2 && d[0] == 0xFE && d[1] == 0xFF) {
                be = true;
                off = 2;
            } else if (n >= 2 && d[0] == 0xFF && d[1] == 0xFE) {
                be = false;
                off = 2;
            } else if (n >= 2 && d[1] == 0) {
                be = false;  // no BOM: "x 00" is UTF-16LE text
            } else if (n >= 2 && d[0] == 0) {
                be = true;
            } else {
                return autoToUtf8(d, n, out, cap);  // mislabelled single-byte text
            }
        }
        size_t len = 0;
        uint32_t hi = 0;  // pending high surrogate
        for (size_t i = off; i + 1 < n; i += 2) {
            uint16_t u = be ? (uint16_t)((d[i] << 8) | d[i + 1]) : (uint16_t)((d[i + 1] << 8) | d[i]);
            if (u == 0) break;  // NUL terminator / value separator
            uint32_t cp;
            if (u >= 0xD800 && u <= 0xDBFF) {
                hi = u;
                continue;
            } else if (u >= 0xDC00 && u <= 0xDFFF) {
                cp = hi ? 0x10000 + ((hi - 0xD800) << 10) + (u - 0xDC00) : 0xFFFD;
                hi = 0;
            } else {
                cp = u;
            }
            len = utf8PutCp(out, cap, len, cp);
        }
        out[len] = 0;
        return len;
    }
    return 0;  // unknown encoding byte
}
