/* DWELL test: the stretcher on its own (no SDL). Feeds it known sounds, listens to the
 * output through the same callback the sound card uses, and checks the results. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <time.h>
#include "../dsp.h"
#include "../log.h"
#include "../engine.h"

#define SR 48000
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("  %s ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); if (!ok_) fails++; } while (0)

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* play for `secs` of sound-card time (at 4x speed), keep what came out */
static long listen(float *L, float *R, long max, double secs)
{
    long n = 0, want = (long)(secs * SR);
    while (n < want && n + 512 <= max) {
        engine_process(L + n, R + n, 512);
        n += 512;
        usleep(2600);
    }
    return n;
}

static double rms(const float *x, long a, long b) { double s = 0; for (long i = a; i < b; i++) s += (double)x[i] * x[i]; return sqrt(s / (double)(b - a)); }

/* the frequency with the most power in x[a..b), by a plain DFT around a guess */
static double peak_hz(const float *x, long a, long b, double lo, double hi)
{
    double best = 0, bf = 0;
    for (double f = lo; f <= hi; f += 1.0) {
        double re = 0, im = 0;
        for (long i = a; i < b; i += 2) { double ph = 6.2831853 * f * i / SR; re += x[i] * cos(ph); im += x[i] * sin(ph); }
        double p = re * re + im * im;
        if (p > best) { best = p; bf = f; }
    }
    return bf;
}

int main(void)
{
    nlog_open("/tmp/dwell-test-log.txt");
    dw_init(SR);
    long n = SR * 4;
    int16_t *l = malloc(n * 2), *r = malloc(n * 2);
    for (long i = 0; i < n; i++) {
        l[i] = (int16_t)(0.5 * 32767 * sin(6.2831853 * 440.0 * i / SR));
        r[i] = (int16_t)(0.5 * 32767 * sin(6.2831853 * 660.0 * i / SR));
    }
    CHECK(dw_load(l, r, n, SR), "load a 4 second sound");
    DwParams p = { 15, 12, 0, 0, 0, 0, 0, 1 };      /* window 2^15, stretch 8x, no level change */
    static float OL[SR * 8], OR[SR * 8];

    printf("steady sines, stretch x8\n");
    dw_set(&p); dw_play(1);
    long got = listen(OL, OR, SR * 8, 6.0);
    DwView v; dw_view(&v);
    long a = SR * 2, b = got;
    double rl = rms(OL, a, b), rr_ = rms(OR, a, b);
    CHECK(fabs(rl - 0.354) < 0.09, "left level %.3f (a 0.5 sine is 0.354)", rl);
    CHECK(fabs(rr_ - 0.354) < 0.09, "right level %.3f", rr_);
    double fl = peak_hz(OL, a, a + SR, 380, 500), fr = peak_hz(OR, a, a + SR, 600, 720);
    CHECK(fabs(fl - 440) < 4, "left pitch stays %.0f Hz", fl);
    CHECK(fabs(fr - 660) < 4, "right pitch stays %.0f Hz", fr);
    double maxstep = 0; for (long i = a + 1; i < b; i++) maxstep = fmax(maxstep, fabs(OL[i] - OL[i - 1]));
    CHECK(maxstep < 0.12, "no clicks (biggest step between samples %.3f)", maxstep);
    CHECK(v.gaps == 0, "no gaps in the sound (%u)", v.gaps);
    CHECK(v.pos > 0.2 && v.pos < 0.9, "the read position crept to %.2f after 6 s (8x: about 0.19 of the sound... wraps)", v.pos);

    printf("pitch +12 and level\n");
    p.pitch = 12; p.level_db = -6; dw_set(&p);
    long g2 = listen(OL, OR, SR * 8, 5.0);
    double f2 = peak_hz(OL, g2 - SR, g2, 800, 960);
    CHECK(fabs(f2 - 880) < 6, "an octave up is %.0f Hz", f2);
    double r2 = rms(OL, g2 - 3 * SR, g2);   /* random phases wobble the level: measure a while */
    CHECK(fabs(r2 - 0.177) < 0.045, "6 dB down is %.3f (0.177)", r2);

    printf("window size change while playing\n");
    p.pitch = 0; p.level_db = 0; p.win = 13; dw_set(&p);
    long g3 = listen(OL, OR, SR * 8, 4.0);
    maxstep = 0; for (long i = SR; i < g3; i++) maxstep = fmax(maxstep, fabs(OL[i] - OL[i - 1]));
    CHECK(maxstep < 0.2, "no clicks across the change (step %.3f)", maxstep);
    p.win = 17; dw_set(&p);
    long g4 = listen(OL, OR, SR * 8, 6.0);
    CHECK(rms(OL, g4 - 3 * SR, g4) > 0.12, "the biggest window plays (level %.3f)", rms(OL, g4 - 3 * SR, g4));
    dw_view(&v); CHECK(v.gaps == 0, "still no gaps after window 2^17 (%u)", v.gaps);

    printf("freeze, drift, spread\n");
    p.win = 15; p.freeze = 1; dw_set(&p);
    DwView v1; dw_view(&v1); listen(OL, OR, SR * 8, 3.0); DwView v2; dw_view(&v2);
    CHECK(fabs(v1.pos - v2.pos) < 1e-9, "frozen: the read position stays put (%.4f)", v2.pos);
    p.freeze = 0; p.drift = 100; p.spread = 50; dw_set(&p);
    long g5 = listen(OL, OR, SR * 8, 6.0);
    CHECK(rms(OL, g5 - SR, g5) > 0.05 && rms(OL, g5 - SR, g5) < 0.8, "drift and spread still make a sensible level (%.3f)", rms(OL, g5 - SR, g5));
    dw_view(&v); CHECK(v.gaps == 0, "no gaps with everything on (%u)", v.gaps);

    printf("recording what is heard\n");
    if (system("rm -rf /tmp/dwell-rec && mkdir -p /tmp/dwell-rec")) return 2;
    p.drift = 0; p.spread = 0; dw_set(&p);
    CHECK(dw_rec_start("/tmp/dwell-rec", "test sound.wav"), "start a recording");
    listen(OL, OR, SR * 8, 4.0);
    dw_rec_stop();
    FILE *f = fopen("/tmp/dwell-rec/test-sound-001.wav", "rb");
    long sz = 0; if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
    CHECK(sz > 44 + SR * 4 * 4 / 2, "the file is there (%ld bytes)", sz);

    printf("not looping: it ends\n");
    p.loop = 0; p.stretch_i = 0; p.freeze = 0; dw_set(&p); dw_seek(0.5); dw_play(1);
    listen(OL, OR, SR * 8, 6.0); dw_view(&v);
    CHECK(v.ended && !v.playing, "ended and stopped at the end of the sound");

    printf("live input\n");
    CHECK(dw_live(), "start listening");
    p = (DwParams){ 15, 12, 0, 0, 0, 0, 0, 1 };
    dw_set(&p); dw_play(1);
    {
        long m = 0, want = SR * 3;
        while (m < want) {        /* a 330 Hz note on the left side only, as a mono adapter might send */
            for (int i = 0; i < 512; i++) { OL[m + i] = (float)(0.5 * sin(6.2831853 * 330.0 * (m + i) / SR)); OR[m + i] = 0.f; }
            engine_process(OL + m, OR + m, 512);
            m += 512; usleep(2600);
        }
        double fl3 = peak_hz(OL, want - SR, want, 280, 380), fr3 = peak_hz(OR, want - SR, want, 280, 380);
        CHECK(fabs(fl3 - 330) < 4 && fabs(fr3 - 330) < 4, "the note comes out on both sides (%.0f / %.0f Hz)", fl3, fr3);
        double lv = rms(OL, want - 2 * SR, want);   /* random phases wobble the level */
        CHECK(lv > 0.2 && lv < 0.5, "about the level it came in (%.3f; a 0.5 sine is 0.354)", lv);
        p.freeze = 1; dw_set(&p);
        m = 0;
        while (m < want) {        /* silence comes in, frozen: the note stays */
            for (int i = 0; i < 512; i++) OL[m + i] = OR[m + i] = 0.f;
            engine_process(OL + m, OR + m, 512);
            m += 512; usleep(2600);
        }
        CHECK(rms(OL, want - SR, want) > 0.2, "frozen: the note holds after the playing stopped (%.3f)", rms(OL, want - SR, want));
        p.freeze = 0; dw_set(&p);
        m = 0;
        while (m < want) {
            for (int i = 0; i < 512; i++) OL[m + i] = OR[m + i] = 0.f;
            engine_process(OL + m, OR + m, 512);
            m += 512; usleep(2600);
        }
        CHECK(rms(OL, want - SR, want) < 0.01, "unfrozen: back to now, which is silent (%.4f)", rms(OL, want - SR, want));
        double ms = 0; for (long i = 1; i < want; i++) ms = fmax(ms, fabs(OL[i] - OL[i - 1]));
        CHECK(ms < 0.2, "no clicks letting go (step %.3f)", ms);
        dw_view(&v); CHECK(v.gaps == 0 && v.live, "no gaps live (%u)", v.gaps);
    }
    {   /* how quickly it follows, at the smallest window */
        p.win = 12; dw_set(&p);
        long m = 0, want = SR * 2, on_at = SR, heard = -1;
        while (m < want) {
            for (int i = 0; i < 512; i++) { OL[m + i] = m + i >= on_at ? (float)(0.5 * sin(6.2831853 * 440.0 * (m + i) / SR)) : 0.f; OR[m + i] = OL[m + i]; }
            engine_process(OL + m, OR + m, 512);
            for (int i = 0; i < 512 && heard < 0; i++) if (fabsf(OL[m + i]) > 0.1f) heard = m + i;
            m += 512; usleep(2600);
        }
        CHECK(heard > on_at && heard - on_at < SR / 5, "window 4096 answers in %.0f ms", (heard - on_at) * 1000.0 / SR);
    }
    {   /* DRY: your playing, heard as it is, even with DWELL stopped */
        p.dry = 100; p.win = 15; dw_set(&p); dw_play(0);
        long m = 0, want = SR * 3;
        while (m < want) {
            for (int i = 0; i < 512; i++) { OL[m + i] = (float)(0.3 * sin(6.2831853 * 500.0 * (m + i) / SR)); OR[m + i] = 0.f; }
            engine_process(OL + m, OR + m, 512);
            m += 512; usleep(2600);
        }
        double d1 = rms(OL, want - SR / 2, want), d2 = rms(OR, want - SR / 2, want);
        CHECK(fabs(d1 - 0.212) < 0.02 && fabs(d2 - 0.212) < 0.02, "DRY 100%%: the synth comes through on both sides (%.3f / %.3f; 0.212)", d1, d2);
        p.dry = 0; dw_set(&p); dw_play(1);
    }
    printf("TONE\n");
    {
        long tn0 = SR * 3;
        int16_t *nz = malloc(tn0 * 2);
        unsigned s = 1;
        for (long i = 0; i < tn0; i++) { s = s * 1664525u + 1013904223u; nz[i] = (int16_t)(((int)(s >> 16) - 32768) / 4); }
        CHECK(dw_load(nz, NULL, tn0, SR), "load some noise");
        double cen[2];
        for (int t = 0; t < 2; t++) {
            p = (DwParams){ 13, 8, 0, 0, -6, 0, 0, 1, t ? 100 : -100, 0 };
            dw_set(&p); dw_play(1);
            long g = listen(OL, OR, SR * 8, 3.0);
            /* how bright: the share of the sound's change from sample to sample (high) against its level */
            double hi = 0, all = 0;
            for (long i = g - SR; i < g; i++) { double dd = OL[i] - OL[i - 1]; hi += dd * dd; all += (double)OL[i] * OL[i]; }
            cen[t] = hi / (all + 1e-12);
        }
        CHECK(cen[1] > cen[0] * 4, "bright is brighter than dark (%.3f against %.3f)", cen[1], cen[0]);
        p.tone = 0; dw_set(&p);
    }
    p.win = 15; dw_set(&p);
    long tn = SR * 4;
    int16_t *l2 = malloc(tn * 2);
    for (long i = 0; i < tn; i++) l2[i] = (int16_t)(0.5 * 32767 * sin(6.2831853 * 440.0 * i / SR));
    CHECK(dw_load(l2, NULL, tn, SR), "and back to a sound after live");
    dw_view(&v); CHECK(!v.live, "not live any more");

    printf("speed\n");
    p.loop = 1; p.win = 17; p.stretch_i = 12; dw_set(&p); dw_seek(0); dw_play(1);
    double t0 = now_s();
    long got2 = listen(OL, OR, SR * 8, 7.0);
    printf("  %.1f s of window-2^17 sound made in %.1f s on this PC\n", (double)got2 / SR, now_s() - t0);
    dw_quit();
    printf("%s\n", fails ? "SOME FAILED" : "ALL OK");
    return fails != 0;
}
