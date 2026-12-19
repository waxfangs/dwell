/* DWELL - reading WAV files (see wav.h) */
#include "wav.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <dirent.h>

typedef struct { int fmt, ch, rate, bits, align; long data_at; long data_len; } Fmt;

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static int parse(FILE *f, Fmt *o)
{
    uint8_t h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return 0;
    memset(o, 0, sizeof(*o));
    int have_fmt = 0;
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, f) != 8) return 0;
        uint32_t len = rd32(c + 4);
        long here = ftell(f);
        if (!memcmp(c, "fmt ", 4) && len >= 16) {
            uint8_t b[40];
            size_t want = len < sizeof(b) ? len : sizeof(b);
            if (fread(b, 1, want, f) != want) return 0;
            o->fmt = rd16(b); o->ch = rd16(b + 2); o->rate = (int)rd32(b + 4); o->align = rd16(b + 12); o->bits = rd16(b + 14);
            if (o->fmt == 0xFFFE && want >= 26) o->fmt = rd16(b + 24);   /* extensible: the real format is in the sub-format */
            have_fmt = 1;
        } else if (!memcmp(c, "data", 4)) {
            if (!have_fmt) return 0;
            o->data_at = here; o->data_len = (long)len;
            fseek(f, 0, SEEK_END);
            long end = ftell(f);
            if (o->data_len > end - here || o->data_len == 0 || len == 0xFFFFFFFFu) o->data_len = end - here;   /* a header from a recording cut short */
            return o->ch >= 1 && o->align >= 1 && o->rate > 0 &&
                   ((o->fmt == 1 && (o->bits == 8 || o->bits == 16 || o->bits == 24 || o->bits == 32)) || (o->fmt == 3 && (o->bits == 32 || o->bits == 64)));
        }
        fseek(f, here + (long)len + (len & 1), SEEK_SET);
    }
}

int wav_info(const char *path, int *rate, long *frames, int *channels)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    Fmt m;
    int ok = parse(f, &m);
    fclose(f);
    if (!ok) return 0;
    *rate = m.rate; *channels = m.ch; *frames = m.data_len / m.align;
    return 1;
}

static int by_name(const void *a, const void *b) { return strcasecmp(((const WavInfo *)a)->name, ((const WavInfo *)b)->name); }

int wav_scan(const char *dir, const char *group, WavInfo *list, int n, int max)
{
    DIR *d = opendir(dir);
    if (!d) return n;
    int first = n;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        size_t L = strlen(e->d_name);
        if (e->d_name[0] == '.' || L < 5 || strcasecmp(e->d_name + L - 4, ".wav")) continue;
        WavInfo *w = &list[n];
        snprintf(w->path, sizeof(w->path), "%s/%s", dir, e->d_name);
        int rate, ch; long frames;
        if (!wav_info(w->path, &rate, &frames, &ch)) continue;
        snprintf(w->name, sizeof(w->name), "%.*s", (int)(L - 4 < sizeof(w->name) - 1 ? L - 4 : sizeof(w->name) - 1), e->d_name);
        snprintf(w->group, sizeof(w->group), "%s", group);
        w->rate = rate; w->seconds = (double)frames / rate;
        n++;
    }
    closedir(d);
    qsort(list + first, (size_t)(n - first), sizeof(WavInfo), by_name);
    return n;
}

int wav_load(const char *path, int out_rate, double max_seconds, int16_t **L, int16_t **R, long *frames_out, int *cut)
{
    *L = *R = NULL; *frames_out = 0; *cut = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    Fmt m;
    if (!parse(f, &m)) { fclose(f); return 0; }
    long frames = m.data_len / m.align;
    long maxf = (long)(max_seconds * m.rate);
    if (frames > maxf) { frames = maxf; *cut = 1; }
    if (frames < 64) { fclose(f); return 0; }
    int stereo = m.ch >= 2;
    int16_t *a = malloc((size_t)frames * 2), *b = stereo ? malloc((size_t)frames * 2) : NULL;
    uint8_t *blk = malloc((size_t)m.align * 4096);
    if (!a || (stereo && !b) || !blk) { free(a); free(b); free(blk); fclose(f); return 0; }
    fseek(f, m.data_at, SEEK_SET);
    int bytes = m.bits / 8;
    for (long done = 0; done < frames;) {
        long n = frames - done < 4096 ? frames - done : 4096;
        if (fread(blk, (size_t)m.align, (size_t)n, f) != (size_t)n) { frames = done; break; }
        for (long i = 0; i < n; i++) {
            for (int c = 0; c < (stereo ? 2 : 1); c++) {
                const uint8_t *p = blk + (size_t)i * m.align + c * bytes;
                float v;
                if (m.fmt == 3) { if (m.bits == 32) { float x; memcpy(&x, p, 4); v = x; } else { double x; memcpy(&x, p, 8); v = (float)x; } }
                else if (m.bits == 8) v = ((int)p[0] - 128) / 128.f;
                else if (m.bits == 16) v = (int16_t)rd16(p) / 32768.f;
                else if (m.bits == 24) v = (int)((p[0] << 8 | p[1] << 16 | (uint32_t)p[2] << 24)) / 2147483648.f;
                else v = (int32_t)rd32(p) / 2147483648.f;
                if (!(v == v)) v = 0.f;
                v = v > 1.f ? 1.f : v < -1.f ? -1.f : v;
                (c ? b : a)[done + i] = (int16_t)lrintf(v * 32767.f);
            }
        }
        done += n;
    }
    free(blk);
    fclose(f);
    if (frames < 64) { free(a); free(b); return 0; }

    if (m.rate != out_rate) {   /* to the output's rate, so the pitch is right (cubic) */
        double ratio = (double)m.rate / out_rate;
        long nf = (long)((double)frames / ratio);
        for (int c = 0; c < (stereo ? 2 : 1); c++) {
            int16_t *s = c ? b : a;
            int16_t *d = malloc((size_t)nf * 2);
            if (!d) { free(a); free(b); return 0; }
            for (long i = 0; i < nf; i++) {
                double x = (double)i * ratio;
                long i1 = (long)x;
                float t = (float)(x - (double)i1);
                float p0 = s[i1 > 0 ? i1 - 1 : 0], p1 = s[i1], p2 = s[i1 + 1 < frames ? i1 + 1 : frames - 1], p3 = s[i1 + 2 < frames ? i1 + 2 : frames - 1];
                float v = p1 + 0.5f * t * (p2 - p0 + t * (2.f * p0 - 5.f * p1 + 4.f * p2 - p3 + t * (3.f * (p1 - p2) + p3 - p0)));
                d[i] = (int16_t)(v > 32767.f ? 32767 : v < -32768.f ? -32768 : (int)v);
            }
            free(s);
            if (c) b = d; else a = d;
        }
        frames = nf;
    }
    *L = a; *R = b; *frames_out = frames;
    return 1;
}
