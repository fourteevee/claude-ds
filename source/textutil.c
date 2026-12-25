#include <stdlib.h>
#include <string.h>

#include "textutil.h"

static const char *map_cp(unsigned cp)
{
    switch (cp) {
        case 0x2018: case 0x2019: case 0x201B: case 0x2032: return "'";
        case 0x201C: case 0x201D: case 0x201E: case 0x2033: return "\"";
        case 0x2013: case 0x2014: case 0x2015: case 0x2212: return "-";
        case 0x2026: return "...";
        case 0x2022: case 0x25CF: case 0x25E6: case 0x2023: case 0x00B7: return "*";
        case 0x2192: case 0x279C: return "->";
        case 0x2190: return "<-";
        case 0x00A0: case 0x2009: case 0x200A: case 0x202F: return " ";
        case 0x200B: case 0xFEFF: return "";
        case 0x00D7: return "x";
        case 0x00B0: return " deg";
        case 0x2122: return "(TM)";
        case 0x00A9: return "(c)";
        case 0x00AE: return "(R)";
        case 0x2713: case 0x2714: return "v";
        case 0x00BD: return "1/2";
        case 0x00E9: case 0x00E8: case 0x00EA: case 0x00EB: return "e";
        case 0x00C9: case 0x00C8: case 0x00CA: return "E";
        case 0x00E1: case 0x00E0: case 0x00E2: case 0x00E4: case 0x00E3: case 0x00E5: return "a";
        case 0x00C1: case 0x00C0: case 0x00C2: case 0x00C4: return "A";
        case 0x00ED: case 0x00EC: case 0x00EE: case 0x00EF: return "i";
        case 0x00F3: case 0x00F2: case 0x00F4: case 0x00F6: case 0x00F5: return "o";
        case 0x00D6: case 0x00D3: return "O";
        case 0x00FA: case 0x00F9: case 0x00FB: case 0x00FC: return "u";
        case 0x00DC: return "U";
        case 0x00F1: return "n";
        case 0x00D1: return "N";
        case 0x00E7: return "c";
        case 0x00DF: return "ss";
        case 0x00BF: return "?";
        case 0x00A1: return "!";
        case 0x20AC: return "EUR";
        case 0x00A3: return "GBP";
        case 0x00A5: return "JPY";
    }
    if (cp >= 0x1F000) return "";     // emoji
    if (cp >= 0x2600 && cp < 0x27C0) return "";   // dingbats / symbols
    return "?";
}

char *text_to_ascii(const char *s)
{
    size_t n = strlen(s);
    char *out = malloc(n * 3 + 1);
    if (!out) return NULL;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)s;
    int line_start = 1;
    while (*p) {
        unsigned cp;
        int len;
        if (*p < 0x80) { cp = *p; len = 1; }
        else if ((*p & 0xE0) == 0xC0 && p[1]) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); len = 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); len = 3; }
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); len = 4; }
        else { cp = '?'; len = 1; }
        p += len;

        if (cp < 0x80) {
            // markdown cleanup: "**", "__", "`" and leading "#"
            if ((cp == '*' && *p == '*') || (cp == '_' && *p == '_')) { p++; continue; }
            if (cp == '`') continue;
            if (cp == '#' && line_start) { while (*p == '#') p++; if (*p == ' ') p++; continue; }
            if (cp == '\t') cp = ' ';
            if (cp == '\r') continue;
            if (cp < 32 && cp != '\n') continue;
            out[o++] = (char)cp;
            line_start = (cp == '\n');
        } else {
            const char *m = map_cp(cp);
            size_t ml = strlen(m);
            memcpy(out + o, m, ml);
            o += ml;
            line_start = 0;
        }
    }
    out[o] = '\0';
    return out;
}

void text_one_line(const char *s, char *out, size_t n)
{
    char *a = text_to_ascii(s);
    size_t o = 0;
    const char *p = a ? a : "";
    for (; *p && o + 1 < n; p++) {
        char c = *p > 32 && *p < 127 ? *p : ' ';
        if (c != ' ' || (o && out[o - 1] != ' ')) out[o++] = c;
    }
    if (*p && n > 4) { o = n - 4; memcpy(out + o, "...", 3); o += 3; }
    while (o && out[o - 1] == ' ') o--;
    if (n) out[o] = '\0';
    free(a);
}

void text_wrap(const char *text, int width, void (*emit)(const char *line, void *ctx), void *ctx)
{
    char line[256];
    if (width > (int)sizeof(line) - 1) width = sizeof(line) - 1;
    const char *p = text;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t seg = nl ? (size_t)(nl - p) : strlen(p);
        // wrap one paragraph [p, p+seg)
        if (seg == 0) emit("", ctx);
        size_t pos = 0;
        while (pos < seg) {
            size_t remain = seg - pos;
            size_t take = remain;
            if (remain > (size_t)width) {
                take = (size_t)width;
                size_t sp = take;
                while (sp > 0 && p[pos + sp] != ' ') sp--;
                if (sp > 0) take = sp;
            }
            memcpy(line, p + pos, take);
            line[take] = '\0';
            emit(line, ctx);
            pos += take;
            while (pos < seg && p[pos] == ' ') pos++;
        }
        if (!nl) break;
        p = nl + 1;
    }
}

int text_utf8_seq(const unsigned char *p, size_t n)
{
    if (n == 0) return 0;
    unsigned char c = p[0];
    if (c < 0x80) return 1;
    int len;
    unsigned min;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; min = 0x80; }
    else if ((c & 0xF0) == 0xE0) { len = 3; min = 0x800; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; min = 0x10000; }
    else return 0;
    if ((size_t)len > n) return 0;
    unsigned cp = c & (0xFF >> (len + 1));
    for (int i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;   // overlong, out of range, surrogate
    return len;
}

void text_utf8_clean(char *s)
{
    unsigned char *p = (unsigned char *)s;
    size_t n = strlen(s);
    for (size_t i = 0; i < n;) {
        int l = text_utf8_seq(p + i, n - i);
        if (l == 0) { p[i] = '?'; l = 1; }
        i += (size_t)l;
    }
}

size_t text_utf8_complete_len(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    // Look back over at most 3 bytes for the lead byte of the last sequence.
    for (size_t back = 1; back <= 3 && back <= n; back++) {
        unsigned char c = p[n - back];
        if (c < 0x80) return n;                         // ASCII: nothing pending
        if ((c & 0xC0) == 0x80) continue;               // continuation byte: keep looking
        size_t need = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        return need > back ? n - back : n;              // cut off before an unfinished sequence
    }
    return n;
}
