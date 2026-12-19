/* DWELL - the stretcher (Paulstretch).
 *
 * Every half window of output, a window of the sound is taken at the read
 * position, its spectrum is kept but every phase is thrown away and dealt out
 * again at random, and the result is faded in and out and laid on top of the
 * last one. The read position creeps forward by only a fraction of what was
 * played, so a second of sound lasts minutes. A worker thread does the sums a
 * little ahead of the sound; the audio thread only copies. */
#ifndef DWELL_DSP_H
#define DWELL_DSP_H
#include <stdint.h>

#define DW_WIN_MIN 12            /* window = 2^12 .. 2^17 samples */
#define DW_WIN_MAX 17
#define DW_STRETCH_MAX 44        /* stretch = 2^(i/4): 1x .. 2048x */
#define DW_BANDS 64              /* the spectrum shown on screen */
#define DW_OV 480                /* columns of the waveform overview */

typedef struct {
    int win;                     /* log2 of the window */
    int stretch_i;               /* 0..DW_STRETCH_MAX */
    int spread;                  /* 0..100 % */
    int pitch;                   /* semitones, -24..+24 */
    int level_db;                /* -40..0 */
    int drift;                   /* 0..100 % */
    int freeze, loop;
    int tone;                    /* -100 dark .. +100 bright */
    int dry;                     /* live: how much of the input is heard as it is, 0..100 % */
} DwParams;

typedef struct {
    int loaded;
    int live;                    /* listening to the input instead of a sound */
    float in_peak;               /* what is coming in, 0..1 */
    int playing, ended;
    int rec;                     /* recording what is heard */
    double pos;                  /* where the read position is, 0..1 of the sound */
    double seconds;              /* length of the sound */
    double out_seconds;          /* how long the rest lasts at this stretch (-1: forever) */
    float stretch;               /* the stretch in use now (drift moves it) */
    float peak;                  /* what was played, 0..1 */
    float bands[DW_BANDS];       /* spectrum of the output, 0..1 */
    unsigned gaps;               /* times the worker ran late */
    double rec_seconds;
    char rec_name[96];
} DwView;

float dw_stretch_value(int i);
int  dw_init(int rate);                          /* starts the worker */
void dw_quit(void);
/* Takes 16-bit samples (r may be NULL for mono); the stretcher owns them from now on. */
int  dw_load(int16_t *l, int16_t *r, long frames, int rate_of_file);
void dw_unload(void);
/* Live: listen to what comes in (engine_process's input) and dwell on the newest moment.
 * FREEZE holds the moment and stops taking in new sound. */
int  dw_live(void);
void dw_set(const DwParams *p);
void dw_play(int on);
void dw_seek(double frac);                       /* 0..1 */
void dw_view(DwView *v);
const uint8_t *dw_overview(void);                /* DW_OV peaks 0..255 */
/* Recording what is heard into a WAV; returns 0 on failure. name: the sound's name. */
int  dw_rec_start(const char *dir, const char *name);
void dw_rec_stop(void);

#endif
