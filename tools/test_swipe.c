// Swipe matcher: imitates hand-drawn strokes (aim errors, cut corners, uneven speed, stylus noise)
// for every word, weighted towards common ones, and counts how often the word is found.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../source/swipe.h"
#include "../source/swipe_words.h"
static double gauss(void) { double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = rand() / (double)RAND_MAX; return sqrt(-2 * log(u)) * cos(6.2831853 * v); }
static swipe_pt K[26];
static int stroke(const char *w, double aim, double round, swipe_pt *out)
{
    double kx[32], ky[32], px[2000], py[2000]; int nk = 0, prev = -1, m = 0;
    for (; *w; w++) { if (*w == '\'') continue; int c = (*w | 32) - 'a'; if (c == prev) continue; prev = c; kx[nk] = K[c].x + gauss() * aim; ky[nk++] = K[c].y + gauss() * aim; }
    if (nk < 2) return 0;
    for (int i = 0; i + 1 < nk; i++) {      // slower near the letters
        double d = hypot(kx[i + 1] - kx[i], ky[i + 1] - ky[i]); int st = (int)(d / 6) + 3;
        for (int k = 0; k < st && m < 1990; k++) { double t = (double)k / st; t = t - sin(6.2831853 * t) / 6.2831853 * .6; px[m] = kx[i] + (kx[i + 1] - kx[i]) * t; py[m++] = ky[i] + (ky[i + 1] - ky[i]) * t; }
    }
    px[m] = kx[nk - 1]; py[m++] = ky[nk - 1];
    for (int r = 0; r < (int)round; r++) for (int i = 1; i + 1 < m; i++) { px[i] = (px[i - 1] + px[i] * 2 + px[i + 1]) / 4; py[i] = (py[i - 1] + py[i] * 2 + py[i + 1]) / 4; }
    int n = 0;
    for (int i = 0; i < m && n < SWIPE_POINTS; i++) { out[n].x = (int16_t)lround(px[i] + gauss() * .7); out[n++].y = (int16_t)lround(py[i] + gauss() * .7); }
    return n;
}
int main(void)
{
    static const char *rows[3] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };      // as laid out by ui.c
    for (int r = 0; r < 3; r++) for (int i = 0; rows[r][i]; i++) K[rows[r][i] - 'a'] = (swipe_pt){ (int16_t)((r == 2 ? 43 : 2) + i * 21 + 10), (int16_t)(77 + (r + 1) * 23 + 11) };
    swipe_keys(K);
    static const double W[7] = { 40, 14, 4, 1.4, .5, .2, .08 };     // rough share of each rank class in real text, per word
    int bad = 0;
    for (int lv = 0; lv < 3; lv++) {
        double aim = (double[]){ 2.5, 5, 7.5 }[lv], sum = 0, one = 0, four = 0, u1 = 0, u4 = 0; int un = 0;
        srand(5);
        clock_t t0 = clock();
        for (int c = 0; c < 26; c++) for (const char *p = swipe_words[c]; *p; ) {
            int rank = *p++ - '0', l = 0; char w[32]; while (*p && (*p < '0' || *p > '9')) w[l++] = *p++; w[l] = 0;
            int reps = rank < 3 ? 10 : 1;
            for (int k = 0; k < reps; k++) {
                swipe_pt s[SWIPE_POINTS]; int n = stroke(w, aim, (double[]){ 1, 4, 8 }[lv], s); if (n < 2) continue;
                char b[SWIPE_BEST][SWIPE_WORD]; int m = swipe_match(s, n, b), at = -1;
                for (int i = 0; i < m; i++) if (!strcmp(b[i], w)) at = i;
                double g = W[rank] / reps; sum += g; one += g * (at == 0); four += g * (at >= 0); un++; u1 += at == 0; u4 += at >= 0;
                if (getenv("SHOW") && lv == 1 && rank < 2 && at && !k) printf("  %s -> %s %s %s\n", w, m ? b[0] : "-", m > 1 ? b[1] : "", m > 2 ? b[2] : "");
            }
        }
        double r1 = 100 * one / sum, r4 = 100 * four / sum;
        printf("%s strokes: right word first %.1f%%, among the four %.1f%% (every word alike: %.1f%%, %.1f%%), %.0f us each on this PC\n",
               (const char *[]){ "careful", "normal", "sloppy" }[lv], r1, r4, 100 * u1 / un, 100 * u4 / un, (clock() - t0) * 1e6 / CLOCKS_PER_SEC / un);
        if (r4 < (double[]){ 97, 93, 80 }[lv]) bad++;
    }
    // nonsense must not crash
    for (int i = 0; i < 20000; i++) { swipe_pt s[300]; int n = rand() % 257; for (int k = 0; k < n; k++) s[k] = (swipe_pt){ (int16_t)(rand() % 256), (int16_t)(rand() % 192) }; char b[SWIPE_BEST][SWIPE_WORD]; swipe_match(s, n, b); }
    printf("swipe: %d failures\n", bad);
    return bad != 0;
}
