#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "swipe.h"
#include "swipe_words.h"

#define N 32                    // points a stroke and a word's ideal path are reduced to
#define END_REACH 34            // pixels a stroke may start or end away from its letter
#ifndef W_SHAPE                 // weights, tuned with tools/test_swipe.c
#define W_SHAPE 10
#define W_ALIGN 14
#define W_ENDS  3
#define W_RANK  14
#endif

typedef struct { int x, y; } pt;        // 1/16 pixel

static swipe_pt s_key[26];
static uint16_t s_dist[26][26];         // between key centres, 1/16 pixel

static uint32_t isqrt(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    for (; b; b >>= 2) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
    }
    return r;
}

static int dist(int dx, int dy) { return (int)isqrt((uint32_t)(dx * dx + dy * dy)); }

// Within about 4% of dist(), without the square root.
static inline int near_dist(int dx, int dy)
{
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    int a = dx > dy ? dx : dy, b = dx > dy ? dy : dx;
    int d = (a * 123 + b * 51) >> 7;
    return d > a ? d : a;
}

void swipe_keys(const swipe_pt c[26])
{
    memcpy(s_key, c, sizeof(s_key));
    for (int i = 0; i < 26; i++)
        for (int j = 0; j < 26; j++) s_dist[i][j] = (uint16_t)dist((c[i].x - c[j].x) * 16, (c[i].y - c[j].y) * 16);
}

// N points at equal distances along a path; seg[i] is the length from p[i] to p[i+1].
static void resample(const pt *p, const int *seg, int n, int total, pt *out)
{
    int i = 0, done = 0;                // length before segment i
    for (int k = 0; k < N; k++) {
        int want = total * k / (N - 1);
        while (i < n - 2 && done + seg[i] < want) done += seg[i++];
        int part = want - done, len = seg[i] ? seg[i] : 1;
        if (part > len) part = len;
        out[k].x = p[i].x + (p[i + 1].x - p[i].x) * part / len;
        out[k].y = p[i].y + (p[i + 1].y - p[i].y) * part / len;
    }
}

typedef struct { int score; const char *w; int len; } cand;

int swipe_match(const swipe_pt *stroke, int n, char best[SWIPE_BEST][SWIPE_WORD])
{
    static pt raw[SWIPE_POINTS];
    static int seg[SWIPE_POINTS];
    if (n > SWIPE_POINTS) n = SWIPE_POINTS;
    if (n < 2) return 0;
    int total = 0;
    for (int i = 0; i < n; i++) {
        raw[i] = (pt){ stroke[i].x * 16, stroke[i].y * 16 };
        if (i) total += seg[i - 1] = dist(raw[i].x - raw[i - 1].x, raw[i].y - raw[i - 1].y);
    }
    if (total < 16 * 16) return 0;
    pt s[N];
    resample(raw, seg, n, total, s);

    int from[26], to[26];               // distance of the two ends from each letter
    for (int i = 0; i < 26; i++) {
        from[i] = dist(raw[0].x - s_key[i].x * 16, raw[0].y - s_key[i].y * 16);
        to[i] = dist(raw[n - 1].x - s_key[i].x * 16, raw[n - 1].y - s_key[i].y * 16);
    }
    cand top[SWIPE_BEST];
    int nt = 0;
    for (int first = 0; first < 26; first++) {
        if (from[first] > END_REACH * 16) continue;
        for (const char *p = swipe_words[first]; *p; ) {
            int rank = *p++ - '0', len = 0, nk = 0, want = 0, ws[SWIPE_WORD];
            const char *w = p;
            pt path[SWIPE_WORD];
            int prev = -1;
            for (; *p && (*p < '0' || *p > '9'); p++, len++) {
                int c = (*p | 32) - 'a';
                if (*p == '\'' || c == prev || nk >= SWIPE_WORD) continue;      // a double letter is one place
                path[nk] = (pt){ s_key[c].x * 16, s_key[c].y * 16 };
                if (nk) want += ws[nk - 1] = s_dist[prev][c];
                nk++;
                prev = c;
            }
            if (nk < 2 || len >= SWIPE_WORD || to[prev] > END_REACH * 16) continue;
            // Cut corners make a stroke shorter than the ideal path, wobbling a bit longer.
            if (total * 10 < want * 6 - 160 * 16 / 2 || total * 10 > want * 15 + 400 * 16 / 2) continue;
            int limit = nt == SWIPE_BEST ? top[nt - 1].score : 0x7fffffff;
            int score = rank * W_RANK * 16 + (from[first] + to[prev]) * W_ENDS;
            if (score >= limit) continue;

            pt t[N];
            resample(path, ws, nk, want, t);
            int sum = 0;
            for (int k = 0; k < N; k++) sum += near_dist(s[k].x - t[k].x, s[k].y - t[k].y);
            score += sum * W_SHAPE / N;
            if (score >= limit) continue;

            // How close the stroke passes by each letter, in order.
            int row[N], al = 0;
            for (int j = 0; j < nk; j++) {
                int lo = 0x3fffffff;
                for (int k = 0; k < N; k++) {
                    if (j && row[k] < lo) lo = row[k];          // best place for the letters before, up to here
                    row[k] = (j ? lo : 0) + near_dist(s[k].x - path[j].x, s[k].y - path[j].y);
                }
            }
            al = row[0];
            for (int k = 1; k < N; k++) if (row[k] < al) al = row[k];
            score += al * W_ALIGN / nk;
            if (score >= limit) continue;

            int at = nt < SWIPE_BEST ? nt++ : SWIPE_BEST - 1;
            while (at > 0 && top[at - 1].score > score) { top[at] = top[at - 1]; at--; }
            top[at] = (cand){ score, w, len };
        }
    }
    for (int i = 0; i < nt; i++) {
        memcpy(best[i], top[i].w, (size_t)top[i].len);
        best[i][top[i].len] = '\0';
    }
    return nt;
}
