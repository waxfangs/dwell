/* DWELL - the stretcher (see dsp.h) */
#include "dsp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include "log.h"

#define RING (1 << 19)                   /* frames; room for several of the longest hops */
#define MASK (RING - 1)
#define PHASES 8192                      /* random phases come from a table */
#define TWO_PI 6.28318530717958647692f

static int out_rate = 48000;
static pthread_t worker;
static volatile int quit, started;

/* the sound */
static int16_t *src[2];
static long nsrc;
static double src_rate_ratio = 1.0;      /* file rate / output rate: read position speed */
static volatile int loaded;
static uint8_t overview[DW_OV];

/* live: what comes in from the adapter, kept as a rolling stretch of sound */
#define LIVE_N (1 << 20)                 /* frames: about 22 s at 48 kHz */
#define LIVE_MASK (LIVE_N - 1)
#define LIVE_SHOWN (48000L * 10)         /* the last 10 s are drawn */
static int16_t *live_buf;
static volatile int live;
static volatile unsigned lw;             /* frames written, free-running */
static volatile float in_peak;
static float in_avg[2];

/* controls: written by the main thread, read by the worker (plain words, so no lock) */
static volatile DwParams P = { 15, 12, 0, 0, -6, 0, 0, 1 };
static volatile int want_play;
static volatile double seek_to = -1.0;
static volatile int duck;
static volatile int gain_reset;          /* a new sound: start from silence */
static volatile int fast_out;            /* switching sounds: fade out quickly */
static volatile float gain_now;          /* how far faded in, for the worker */
#define FADE_S 1.2f                      /* play and stop fade in and out this slowly */
static float dry_in[4096];               /* live: the input, kept to mix under the cloud */

/* the output ring */
static float ring_l[RING], ring_r[RING];
static volatile unsigned rw, rr;         /* frames written / read, free-running */
static volatile unsigned gaps;
static volatile float peak_out;
static volatile float bands_v[DW_BANDS];

/* state of the stretcher (worker thread only, apart from the shown copies) */
static double pos;                       /* read position, input frames */
static volatile double pos_shown;
static volatile float stretch_shown = 1.f;
static volatile int ended_flag;
static volatile int playing_flag;
static float drift_walk, drift_v;
static unsigned rng = 2463534242u;

static float cos_t[PHASES], sin_t[PHASES];

/* the window in use */
static int cur_win = -1;
static int N, H;
static float *fre, *fim;                 /* the FFT buffer */
static float *mag, *mag2;                /* N/2+1 */
static float *wa, *ws;                   /* analysis (Hann) and synthesis (sine) windows */
static float *tw_c, *tw_s;               /* twiddles, N/2 */
static unsigned *bitrev;
static float *tail[2];                   /* the second half of the last frame */
static int tail_ok;
static float *hop_out[2];                /* H finished frames per channel */
static float *tilt;                      /* TONE: a gain per bin */
static int tilt_for = 9999;              /* the tone the table was made for */

/* ---------- FFT (radix 2, in place) ---------- */
static void fft(float *re, float *im, int inverse)
{
    for (int i = 0; i < N; i++) {
        unsigned j = bitrev[i];
        if ((unsigned)i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    float sgn = inverse ? 1.f : -1.f;
    for (int len = 2; len <= N; len <<= 1) {
        int half = len >> 1, step = N / len;
        for (int i = 0; i < N; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = tw_c[k * step], wi = sgn * tw_s[k * step];
                int a = i + k, b = a + half;
                float xr = re[b] * wr - im[b] * wi, xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr; im[a] += xi;
            }
        }
    }
}

static void free_window(void)
{
    free(fre); free(fim); free(mag); free(mag2); free(wa); free(ws); free(tw_c); free(tw_s); free(bitrev);
    free(tail[0]); free(tail[1]); free(hop_out[0]); free(hop_out[1]); free(tilt);
    tilt = NULL; tilt_for = 9999;
    fre = fim = mag = mag2 = wa = ws = tw_c = tw_s = NULL; bitrev = NULL;
    tail[0] = tail[1] = hop_out[0] = hop_out[1] = NULL;
    cur_win = -1;
}

static int make_window(int lg)
{
    free_window();
    N = 1 << lg; H = N / 2;
    fre = malloc(sizeof(float) * N); fim = malloc(sizeof(float) * N);
    mag = malloc(sizeof(float) * (H + 1)); mag2 = malloc(sizeof(float) * (H + 1));
    wa = malloc(sizeof(float) * N); ws = malloc(sizeof(float) * N);
    tw_c = malloc(sizeof(float) * H); tw_s = malloc(sizeof(float) * H);
    bitrev = malloc(sizeof(unsigned) * N);
    tilt = malloc(sizeof(float) * (H + 1));
    for (int c = 0; c < 2; c++) { tail[c] = calloc(H, sizeof(float)); hop_out[c] = malloc(sizeof(float) * H); }
    if (!fre || !fim || !mag || !mag2 || !wa || !ws || !tw_c || !tw_s || !bitrev || !tilt || !tail[0] || !tail[1] || !hop_out[0] || !hop_out[1]) {
        free_window();
        return 0;
    }
    for (int i = 0; i < N; i++) {
        wa[i] = 0.5f - 0.5f * cosf(TWO_PI * (float)i / (float)N);      /* Hann */
        ws[i] = sinf(3.14159265f * ((float)i + 0.5f) / (float)N);      /* sine: ws[i]^2 + ws[i+H]^2 = 1 */
    }
    for (int k = 0; k < H; k++) { tw_c[k] = cosf(TWO_PI * (float)k / (float)N); tw_s[k] = sinf(TWO_PI * (float)k / (float)N); }
    for (int i = 0; i < N; i++) {
        unsigned r = 0;
        for (int b = 0; b < lg; b++) if (i & (1 << b)) r |= 1u << (lg - 1 - b);
        bitrev[i] = r;
    }
    cur_win = lg;
    tail_ok = 0;
    return 1;
}

/* peaks are rounded off gently; below 0.6 nothing changes */
static inline float softclip(float x)
{
    float a = fabsf(x);
    if (a <= 0.6f) return x;
    float y = 0.6f + 0.4f * tanhf((a - 0.6f) / 0.4f);
    return x < 0.f ? -y : y;
}

static inline unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static inline float rndf(void) { return (float)(rnd() >> 8) / 16777216.f; }   /* 0..1 */

float dw_stretch_value(int i)
{
    if (i < 0) i = 0;
    if (i > DW_STRETCH_MAX) i = DW_STRETCH_MAX;
    return exp2f((float)i / 4.f);
}

/* One channel of one frame: read, window, keep the magnitudes, deal new phases,
 * and fold the result onto the tail. Writes H finished frames to hop_out[c]. */
static void do_frame(int c, double at, int loop, int pitch_st, int spread, int tone, int shown)
{
    const int16_t *s = src[c] ? src[c] : src[0];
    long start = (long)floor(at) - H;
    long lnow = (long)__atomic_load_n(&lw, __ATOMIC_ACQUIRE);
    for (int i = 0; i < N; i++) {
        long idx = start + i;
        float v;
        if (live) v = (idx < 0 || idx >= lnow || idx < lnow - LIVE_N) ? 0.f : (float)live_buf[idx & LIVE_MASK];
        else if (loop) { idx %= nsrc; if (idx < 0) idx += nsrc; v = (float)s[idx]; }
        else v = (idx < 0 || idx >= nsrc) ? 0.f : (float)s[idx];
        fre[i] = v * (1.f / 32768.f) * wa[i];
        fim[i] = 0.f;
    }
    fft(fre, fim, 0);
    double e0 = 0;
    for (int k = 0; k <= H; k++) { mag[k] = sqrtf(fre[k] * fre[k] + fim[k] * fim[k]); e0 += (double)mag[k] * mag[k]; }

    float *m = mag;
    if (pitch_st != 0) {
        float ratio = exp2f((float)pitch_st / 12.f);
        for (int k = 0; k <= H; k++) {
            float f = (float)k / ratio;
            int i0 = (int)f;
            if (i0 >= H) { mag2[k] = 0.f; continue; }
            float fr = f - (float)i0;
            mag2[k] = mag[i0] * (1.f - fr) + mag[i0 + 1] * fr;
        }
        m = mag2;
    }
    if (spread > 0) {
        int rad = (int)((float)spread / 100.f * (float)N / 64.f);
        if (rad > 0) {
            float *dst = (m == mag) ? mag2 : mag;
            double run = 0; long cnt = 0;
            /* a moving average over 2*rad+1 bins, kept as a running sum */
            for (int k = 0; k <= rad && k <= H; k++) { run += m[k]; cnt++; }
            for (int k = 0; k <= H; k++) {
                dst[k] = (float)(run / (double)cnt);
                int add = k + rad + 1, sub = k - rad;
                if (add <= H) { run += m[add]; cnt++; }
                if (sub >= 0) { run -= m[sub]; cnt--; }
            }
            m = dst;
        }
    }
    if (tone != 0) {   /* tilt the spectrum about 800 Hz: darker or brighter, same loudness */
        if (tilt_for != tone) {
            float ex = (float)tone / 100.f * 0.75f;
            for (int k = 0; k <= H; k++) {
                float f = ((float)k + 0.5f) * (float)out_rate / (float)N;
                float g = powf(f / 800.f, ex);
                tilt[k] = g < 0.06f ? 0.06f : g > 16.f ? 16.f : g;
            }
            tilt_for = tone;
        }
        float *dst = (m == mag) ? mag2 : mag;
        if (m != dst) for (int k = 0; k <= H; k++) dst[k] = m[k] * tilt[k];
        m = dst;
    }
    if (pitch_st != 0 || spread > 0 || tone != 0) {
        double e1 = 0;
        for (int k = 0; k <= H; k++) e1 += (double)m[k] * m[k];
        if (e1 > 1e-20) { float g = (float)sqrt(e0 / e1); for (int k = 0; k <= H; k++) m[k] *= g; }
    }

    if (shown && c == 0) {      /* the spectrum on screen: DW_BANDS slices, evenly spread in pitch */
        float lo = 3.f, hi = (float)H;
        for (int b = 0; b < DW_BANDS; b++) {
            int k0 = (int)(lo * powf(hi / lo, (float)b / DW_BANDS)), k1 = (int)(lo * powf(hi / lo, (float)(b + 1) / DW_BANDS));
            if (k1 <= k0) k1 = k0 + 1;
            if (k1 > H) k1 = H;
            float acc = 0.f;
            for (int k = k0; k < k1; k++) acc += m[k] * m[k];
            float rms = sqrtf(acc / (float)(k1 - k0)) / ((float)N * 0.25f);   /* 0 dB: a full-scale sine */
            float db = rms > 1e-9f ? 20.f * log10f(rms) : -120.f;
            float v = (db + 72.f) / 62.f;
            bands_v[b] = v < 0.f ? 0.f : v > 1.f ? 1.f : v;
        }
    }

    /* new phases */
    fre[0] = m[0]; fim[0] = 0.f;
    fre[H] = m[H]; fim[H] = 0.f;
    for (int k = 1; k < H; k++) {
        unsigned ph = rnd() & (PHASES - 1);
        float re = m[k] * cos_t[ph], im = m[k] * sin_t[ph];
        fre[k] = re; fim[k] = im;
        fre[N - k] = re; fim[N - k] = -im;
    }
    fft(fre, fim, 1);
    /* the energy is kept (Parseval); the Hann window kept 3/8 of the power */
    const float g = (1.f / (float)N) * 1.63299316f;
    float *t = tail[c], *o = hop_out[c];
    for (int i = 0; i < H; i++) o[i] = t[i] + fre[i] * g * ws[i];
    for (int i = 0; i < H; i++) t[i] = fre[H + i] * g * ws[H + i];
}

/* ---------- recording ---------- */
static FILE *recf;
static long rec_frames;
static char rec_path[256];
static char rec_label[96];
#define REC_FADE (out_rate / 2)        /* recordings fade in and out over half a second */
static pthread_mutex_t rec_mx = PTHREAD_MUTEX_INITIALIZER;

static void put32(FILE *f, uint32_t v) { fputc(v & 255, f); fputc((v >> 8) & 255, f); fputc((v >> 16) & 255, f); fputc((v >> 24) & 255, f); }
static void put16(FILE *f, uint16_t v) { fputc(v & 255, f); fputc((v >> 8) & 255, f); }
static void wav_header(FILE *f, long frames)
{
    uint32_t bytes = (uint32_t)(frames * 4);
    fwrite("RIFF", 1, 4, f); put32(f, 36 + bytes); fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 2); put32(f, (uint32_t)out_rate); put32(f, (uint32_t)out_rate * 4); put16(f, 4); put16(f, 16);
    fwrite("data", 1, 4, f); put32(f, bytes);
}

int dw_rec_start(const char *dir, const char *name)
{
    pthread_mutex_lock(&rec_mx);
    if (recf) { pthread_mutex_unlock(&rec_mx); return 1; }
    char base[64];
    snprintf(base, sizeof(base), "%.40s", name);
    for (char *p = base; *p; p++) {
        if (*p == '.') { *p = 0; break; }
        if (*p == '/' || *p == ' ') *p = '-';
    }
    for (int n = 1; n < 1000; n++) {
        snprintf(rec_path, sizeof(rec_path), "%s/%s-%03d.wav", dir, base, n);
        FILE *t = fopen(rec_path, "rb");
        if (!t) break;
        fclose(t);
    }
    recf = fopen(rec_path, "w+b");
    if (recf) { rec_frames = 0; wav_header(recf, 0); snprintf(rec_label, sizeof(rec_label), "%.90s", strrchr(rec_path, '/') ? strrchr(rec_path, '/') + 1 : rec_path); }
    int ok = recf != NULL;
    pthread_mutex_unlock(&rec_mx);
    return ok;
}

void dw_rec_stop(void)
{
    pthread_mutex_lock(&rec_mx);
    if (recf) {
        /* fade out the last half second, in the file itself */
        long n = rec_frames < REC_FADE ? rec_frames : REC_FADE;
        static int16_t fb[2 * 48000];
        if (n > 24000 * 2) n = 24000 * 2;
        if (n > 0 && fseek(recf, 44 + (rec_frames - n) * 4, SEEK_SET) == 0 && fread(fb, 4, (size_t)n, recf) == (size_t)n) {
            for (long i = 0; i < n; i++) { float g = (float)(n - i) / (float)n; fb[2 * i] = (int16_t)(fb[2 * i] * g); fb[2 * i + 1] = (int16_t)(fb[2 * i + 1] * g); }
            fseek(recf, 44 + (rec_frames - n) * 4, SEEK_SET);
            fwrite(fb, 4, (size_t)n, recf);
        }
        fseek(recf, 0, SEEK_SET); wav_header(recf, rec_frames); fclose(recf); recf = NULL; nlog("recorded %s: %.1f s", rec_path, (double)rec_frames / out_rate); }
    pthread_mutex_unlock(&rec_mx);
}

/* ---------- the worker ---------- */
static void produce(void)
{
    DwParams p = P;
    if (p.win < DW_WIN_MIN) p.win = DW_WIN_MIN;
    if (p.win > DW_WIN_MAX) p.win = DW_WIN_MAX;
    if (p.win != cur_win) {
        /* a new window size: let the old tail ring out on its own, then start fresh */
        if (cur_win > 0 && tail_ok) {
            unsigned space = RING - (rw - rr);
            if (space > (unsigned)H) {
                for (int i = 0; i < H; i++) {
                    float lv0 = powf(10.f, (float)p.level_db / 20.f); float a = softclip(tail[0][i]) * lv0, b = softclip(tail[1][i]) * lv0;
                    ring_l[(rw + i) & MASK] = a; ring_r[(rw + i) & MASK] = b;
                }
                __atomic_store_n(&rw, rw + (unsigned)H, __ATOMIC_RELEASE);
            }
        }
        if (!make_window(p.win)) { nlog("not enough memory for a window of %d", 1 << p.win); P.win = 12; return; }
    }
    double sk = seek_to;
    if (sk >= 0.0) { if (!live) pos = sk * (double)nsrc; seek_to = -1.0; }

    /* where the read position is, and how fast it creeps */
    float base = dw_stretch_value(p.stretch_i);
    float dr = (float)p.drift / 100.f;
    drift_v += (rndf() - 0.5f) * 0.5f * dr;                 /* a slow random walk, pulled back to the middle */
    drift_walk += drift_v * 0.2f - drift_walk * 0.05f;
    drift_v *= 0.8f;
    if (drift_walk > 1.f) drift_walk = 1.f;
    if (drift_walk < -1.f) drift_walk = -1.f;
    float stretch = base * exp2f(drift_walk * dr * 2.f);   /* up to two octaves either way */
    if (stretch < 1.f) stretch = 1.f;
    stretch_shown = stretch;

    /* live: dwell on the newest moment (drift reaches back up to 3 s); frozen: stay where it is */
    double lnow = (double)__atomic_load_n(&lw, __ATOMIC_ACQUIRE);
    if (live) {
        double newest = lnow - (double)H;
        if (!p.freeze) pos = newest - (double)(drift_walk + 1.f) * 0.5 * dr * 3.0 * out_rate;
        double oldest = lnow - (double)LIVE_N + (double)N;
        if (pos > newest) pos = newest;
        if (pos < oldest) pos = oldest;
    }

    int shown = 1;
    for (int c = 0; c < 2; c++) do_frame(c, pos, p.loop, p.pitch, p.spread, p.tone, shown);
    tail_ok = 1;

    /* tame the peaks, then the level, then out */
    float lv = powf(10.f, (float)p.level_db / 20.f);
    float pk = 0.f;
    for (int i = 0; i < H; i++) {
        float a = softclip(hop_out[0][i]) * lv, b = softclip(hop_out[1][i]) * lv;
        ring_l[(rw + i) & MASK] = a; ring_r[(rw + i) & MASK] = b;
        if (fabsf(a) > pk) pk = fabsf(a);
        if (fabsf(b) > pk) pk = fabsf(b);
    }
    pthread_mutex_lock(&rec_mx);
    if (recf) {
        static int16_t buf[2 * 65536];
        for (int i = 0; i < H; i++) {
            float a = ring_l[(rw + i) & MASK], b = ring_r[(rw + i) & MASK];
            if (rec_frames + i < REC_FADE) { float g = (float)(rec_frames + i) / (float)REC_FADE; a *= g; b *= g; }
            buf[2 * i] = (int16_t)(fmaxf(-1.f, fminf(1.f, a)) * 32767.f);
            buf[2 * i + 1] = (int16_t)(fmaxf(-1.f, fminf(1.f, b)) * 32767.f);
        }
        if (fwrite(buf, 4, (size_t)H, recf) == (size_t)H) rec_frames += H;
        else { fclose(recf); recf = NULL; nlog("recording stopped: could not write"); }
    }
    pthread_mutex_unlock(&rec_mx);
    __atomic_store_n(&rw, rw + (unsigned)H, __ATOMIC_RELEASE);
    (void)pk;

    if (live) {   /* the picture: the last 10 s coming in, and where it is listening */
        double a0 = lnow - (double)LIVE_SHOWN;
        for (int c = 0; c < DW_OV; c++) {
            long a = (long)(a0 + (double)c * LIVE_SHOWN / DW_OV), b = (long)(a0 + (double)(c + 1) * LIVE_SHOWN / DW_OV);
            int m = 0;
            for (long i = a; i < b; i += 61) if (i >= 0 && i < (long)lnow && i >= (long)lnow - LIVE_N) { int v = abs((int)live_buf[i & LIVE_MASK]); if (v > m) m = v; }
            overview[c] = (uint8_t)(m >> 7);
        }
        double f = (pos - a0) / (double)LIVE_SHOWN;
        pos_shown = f < 0 ? 0 : f > 1 ? 1 : f;
        return;
    }

    /* creep forward: the file's own rate against the output rate, the stretch, and a little wander */
    if (!p.freeze) pos += (double)H * src_rate_ratio / (double)stretch;
    if (dr > 0.f) pos += (double)(rndf() - 0.5f) * dr * (double)H * src_rate_ratio / (double)stretch * 2.0;
    if (p.loop) { pos = fmod(pos, (double)nsrc); if (pos < 0) pos += (double)nsrc; }
    else if (pos < 0) pos = 0;
    else if (pos >= (double)nsrc + (double)H) { ended_flag = 1; want_play = 0; }
    pos_shown = pos / (double)nsrc;
}

static void *worker_main(void *arg)
{
    (void)arg;
    while (!quit) {
        if (!loaded || (!want_play && gain_now <= 0.f)) { usleep(8000); continue; }
        unsigned fill = rw - rr;
        int hop = cur_win > 0 ? H : (1 << (P.win - 1));
        if (fill <= (unsigned)hop && RING - fill > (unsigned)(1 << (DW_WIN_MAX - 1)) * 2) {
            if (!ended_flag) produce();
        } else usleep(3000);
    }
    return NULL;
}

/* ---------- the audio thread ---------- */
void engine_duck(int on) { duck = on; }

void engine_process(float *l, float *r, int frames)
{
    static float gain;
    if (gain_reset) { gain = 0.f; gain_reset = 0; }
    if (live) {
        /* what comes in: the adapter is usually mono, on one side or both, so use the side
         * that has sound (or both, mixed); while frozen, nothing new is kept */
        float pl = 0.f, pr = 0.f;
        for (int i = 0; i < frames; i++) { float a = fabsf(l[i]), b = fabsf(r[i]); if (a > pl) pl = a; if (b > pr) pr = b; }
        in_avg[0] = pl > in_avg[0] ? pl : in_avg[0] * 0.97f;
        in_avg[1] = pr > in_avg[1] ? pr : in_avg[1] * 0.97f;
        float wl = 0.5f, wr = 0.5f;
        if (in_avg[1] < in_avg[0] * 0.05f) { wl = 1.f; wr = 0.f; }
        else if (in_avg[0] < in_avg[1] * 0.05f) { wl = 0.f; wr = 1.f; }
        float ip = in_peak * 0.85f, pk = wl * pl + wr * pr;
        in_peak = pk > ip ? pk : ip;
        if (!P.freeze) {
            unsigned w = lw;
            for (int i = 0; i < frames; i++) {
                float v = l[i] * wl + r[i] * wr;
                v = v > 1.f ? 1.f : v < -1.f ? -1.f : v;
                live_buf[(w + (unsigned)i) & LIVE_MASK] = (int16_t)(v * 32767.f);
            }
            __atomic_store_n(&lw, w + (unsigned)frames, __ATOMIC_RELEASE);
        }
        for (int i = 0; i < frames && i < 4096; i++) dry_in[i] = l[i] * wl + r[i] * wr;
    }
    int target = want_play && !duck && loaded;
    int quick = duck || fast_out || !loaded;
    const float step = 1.f / (FADE_S * (float)out_rate);
    DwParams pp = P;
    float dry = live ? (float)pp.dry / 100.f * powf(10.f, (float)pp.level_db / 20.f) : 0.f;
    if (duck || fast_out) dry = 0.f;
    unsigned avail = __atomic_load_n(&rw, __ATOMIC_ACQUIRE) - rr;
    float pk = 0.f;
    for (int i = 0; i < frames; i++) {
        /* play fades in slowly; stop fades out slowly; switching sounds is quick */
        if (target) { gain += step; if (gain > 1.f) gain = 1.f; }
        else if (quick) gain *= 0.996f;
        else gain -= step;
        if (!target && gain < 1e-4f) gain = 0.f;
        float g = gain * gain * (3.f - 2.f * gain);   /* an S curve: no corner at either end */
        float a = 0.f, b = 0.f;
        if (avail) { a = ring_l[rr & MASK]; b = ring_r[rr & MASK]; rr++; avail--; }
        else if (target) { if (gain > 0.5f) gaps++; }
        l[i] = a * g; r[i] = b * g;
        if (dry > 0.f && i < 4096) { l[i] = softclip(l[i] + dry_in[i] * dry); r[i] = softclip(r[i] + dry_in[i] * dry); }
        float m = fabsf(l[i]) > fabsf(r[i]) ? fabsf(l[i]) : fabsf(r[i]);
        if (m > pk) pk = m;
    }
    peak_out = peak_out * 0.85f > pk ? peak_out * 0.85f : pk;
    gain_now = gain;
}

/* ---------- control ---------- */
int dw_init(int rate)
{
    out_rate = rate > 0 ? rate : 48000;
    for (int i = 0; i < PHASES; i++) { cos_t[i] = cosf(TWO_PI * (float)i / PHASES); sin_t[i] = sinf(TWO_PI * (float)i / PHASES); }
    rng ^= (unsigned)time(NULL) * 2654435761u; if (!rng) rng = 1;
    quit = 0;
    if (pthread_create(&worker, NULL, worker_main, NULL) != 0) return 0;
    started = 1;
    return 1;
}

void dw_quit(void)
{
    dw_rec_stop();
    want_play = 0;
    quit = 1;
    if (started) { pthread_join(worker, NULL); started = 0; }
    free_window();
    free(src[0]); if (src[1] != src[0]) free(src[1]);
    src[0] = src[1] = NULL;
    live = 0;
    free(live_buf); live_buf = NULL;
}

void dw_unload(void)
{
    dw_rec_stop();
    want_play = 0;
    fast_out = 1;
    usleep(60000);                      /* a quick fade, while the worker still feeds it */
    loaded = 0;
    live = 0;
    usleep(40000);                      /* let the worker finish its frame */
    gain_reset = 1;
    fast_out = 0;
    free(src[0]); if (src[1] != src[0]) free(src[1]);
    src[0] = src[1] = NULL; nsrc = 0;
    rr = rw = 0;
}

int dw_load(int16_t *l, int16_t *r, long frames, int file_rate)
{
    dw_unload();
    if (!l || frames < 64) { free(l); free(r); return 0; }
    src[0] = l; src[1] = r ? r : l; nsrc = frames;
    src_rate_ratio = (double)(file_rate > 0 ? file_rate : out_rate) / (double)out_rate;
    pos = 0; pos_shown = 0; ended_flag = 0; seek_to = -1.0;
    drift_walk = drift_v = 0.f;
    if (cur_win > 0) { memset(tail[0], 0, sizeof(float) * H); memset(tail[1], 0, sizeof(float) * H); tail_ok = 0; }
    /* the overview: the loudest sample in each column */
    for (int c = 0; c < DW_OV; c++) {
        long a = (long)((double)c * frames / DW_OV), b = (long)((double)(c + 1) * frames / DW_OV);
        if (b <= a) b = a + 1;
        long step = (b - a) > 256 ? (b - a) / 256 : 1;
        int m = 0;
        for (long i = a; i < b && i < frames; i += step) { int v = abs((int)l[i]); if (v > m) m = v; }
        overview[c] = (uint8_t)(m >> 7);
    }
    loaded = 1;
    return 1;
}

int dw_live(void)
{
    dw_unload();
    if (!live_buf) live_buf = calloc(LIVE_N, sizeof(int16_t));
    if (!live_buf) return 0;
    memset(live_buf, 0, sizeof(int16_t) * LIVE_N);
    lw = 0; in_peak = 0.f; in_avg[0] = in_avg[1] = 0.f;
    nsrc = LIVE_N; src_rate_ratio = 1.0;
    pos = 0; pos_shown = 1; ended_flag = 0; seek_to = -1.0;
    drift_walk = drift_v = 0.f;
    if (cur_win > 0) { memset(tail[0], 0, sizeof(float) * H); memset(tail[1], 0, sizeof(float) * H); tail_ok = 0; }
    memset(overview, 0, sizeof(overview));
    live = 1;
    loaded = 1;
    return 1;
}

void dw_set(const DwParams *p) { P = *p; }
void dw_play(int on)
{
    if (on && ended_flag) { ended_flag = 0; seek_to = 0.0; }
    want_play = on;
}
void dw_seek(double f) { if (f < 0) f = 0; if (f > 1) f = 1; seek_to = f; pos_shown = f; if (ended_flag) ended_flag = 0; }
const uint8_t *dw_overview(void) { return overview; }

void dw_view(DwView *v)
{
    memset(v, 0, sizeof(*v));
    v->loaded = loaded;
    v->playing = want_play;
    v->ended = ended_flag;
    v->pos = pos_shown;
    v->live = live;
    v->in_peak = in_peak;
    v->seconds = !loaded ? 0 : live ? (double)LIVE_SHOWN / out_rate : (double)nsrc / (src_rate_ratio * out_rate);
    v->stretch = stretch_shown;
    v->peak = peak_out;
    for (int b = 0; b < DW_BANDS; b++) v->bands[b] = bands_v[b];
    v->gaps = gaps;
    DwParams p = P;
    if (p.freeze || live) v->out_seconds = -1;
    else v->out_seconds = (1.0 - pos_shown) * v->seconds * (double)stretch_shown;
    pthread_mutex_lock(&rec_mx);
    v->rec = recf != NULL;
    v->rec_seconds = (double)rec_frames / out_rate;
    snprintf(v->rec_name, sizeof(v->rec_name), "%s", rec_label);
    pthread_mutex_unlock(&rec_mx);
}
