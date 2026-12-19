/* DWELL - reading WAV files (8/16/24/32-bit, float, any rate, mono or more) */
#ifndef DWELL_WAV_H
#define DWELL_WAV_H
#include <stdint.h>

typedef struct {
    char path[256];
    char name[48];          /* shown on the list */
    char group[10];         /* SOUNDS, FERRIC or STRETCHED */
    double seconds;
    int rate;
} WavInfo;

/* What is in a WAV: 1 if it can be read. */
int wav_info(const char *path, int *rate, long *frames, int *channels);
/* Adds the .wav files in dir to the list; returns the new count. */
int wav_scan(const char *dir, const char *group, WavInfo *list, int n, int max);
/* Reads the first two channels as 16-bit at out_rate. r is NULL for a mono file.
 * Longer than max_seconds is cut. Returns 0 on failure; *cut says it was cut. */
int wav_load(const char *path, int out_rate, double max_seconds, int16_t **l, int16_t **r, long *frames, int *cut);

#endif
