/* DWELL test: a whole session through the real screens and buttons (no SDL needed).
 * A pretend sound card pulls the sound; the pictures go to the folder given. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <sys/stat.h>
#include "../ui.h"
#include "../dsp.h"
#include "../draw.h"
#include "../engine.h"
#include "../log.h"

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("  %s ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); if (!ok_) fails++; } while (0)

static uint32_t fb[SCR_W * SCR_H];
static double T;
static const char *outdir;
static UiEnv env = { 78, 0, "BRICK", 1 };

static void shot(const char *name)
{
    ui_draw(fb, T, &env);
    char p[300]; snprintf(p, sizeof(p), "%s/%s.ppm", outdir, name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", SCR_W, SCR_H);
    for (int i = 0; i < SCR_W * SCR_H; i++) { fputc((fb[i] >> 16) & 255, f); fputc((fb[i] >> 8) & 255, f); fputc(fb[i] & 255, f); }
    fclose(f);
}

static void run(double secs)    /* the sound card and the clock, 4x faster than real */
{
    static float l[512], r[512];
    for (double s = 0; s < secs; s += 512.0 / 48000) {
        memset(l, 0, sizeof(l)); memset(r, 0, sizeof(r));   /* nothing comes in (it is handed back as output) */
        engine_process(l, r, 512);
        T += 512.0 / 48000;
        ui_tick(T);
        usleep(2600);
    }
}
static void tap(int b) { ui_press(b, T); run(0.05); ui_release(b, T); run(0.05); }

int main(int argc, char **argv)
{
    outdir = argc > 1 ? argv[1] : "shots";
    if (system("rm -rf /tmp/dwell-sim && mkdir -p /tmp/dwell-sim/sounds /tmp/dwell-sim/FERRIC/mixdowns /tmp/dwell-sim/DWELL")) return 2;
    if (system("cp test/demo/*.wav /tmp/dwell-sim/sounds/ && cp test/demo/bells.wav /tmp/dwell-sim/FERRIC/mixdowns/tape-one.wav")) return 2;
    char cwd[512]; if (!getcwd(cwd, sizeof(cwd))) return 2;
    char out[600]; snprintf(out, sizeof(out), "%s/%s", cwd, outdir); mkdir(out, 0755); outdir = out;
    if (chdir("/tmp/dwell-sim/DWELL")) return 2;
    if (system("mkdir -p stretched && ln -s ../sounds sounds")) return 2;
    nlog_open("dwell-log.txt");

    printf("a first run: the list\n");
    dw_init(48000);
    ui_init(5);
    CHECK(ui_file_count() == 3, "found %d sounds (two in SOUNDS, one FERRIC mixdown)", ui_file_count());
    shot("1-files");
    ui_splash(fb); { char p[300]; snprintf(p, sizeof(p), "%s/0-splash.ppm", outdir); FILE *f = fopen(p, "wb"); if (f) { fprintf(f, "P6\n%d %d\n255\n", SCR_W, SCR_H); for (int i = 0; i < SCR_W * SCR_H; i++) { fputc((fb[i] >> 16) & 255, f); fputc((fb[i] >> 8) & 255, f); fputc(fb[i] & 255, f); } fclose(f); } }

    printf("opening a sound\n");
    tap(B_DOWN); tap(B_DOWN); tap(B_UP);
    ui_press(B_A, T); run(0.02); ui_release(B_A, T);
    shot("2-loading");
    run(0.5);
    DwView v; dw_view(&v);
    CHECK(ui_screen() == 1 && v.loaded && v.playing, "the sound is loaded and playing");
    CHECK(fabs(v.seconds - 9.0) < 0.05, "a 44.1 kHz file of 9 s lasts %.2f s after the rate change", v.seconds);
    run(3.0);
    shot("3-play");
    dw_view(&v);
    CHECK(v.gaps == 0 && v.peak > 0.02, "sound is coming out, no gaps (peak %.2f, gaps %u)", v.peak, v.gaps);

    printf("changing things\n");
    for (int i = 0; i < 8; i++) tap(B_RIGHT);                   /* stretch up */
    tap(B_DOWN); tap(B_RIGHT);                                   /* window */
    tap(B_DOWN); for (int i = 0; i < 4; i++) tap(B_RIGHT);       /* spread */
    tap(B_DOWN); ui_press(B_Y, T); tap(B_RIGHT); ui_release(B_Y, T);   /* pitch: an octave */
    tap(B_DOWN); for (int i = 0; i < 4; i++) tap(B_RIGHT);       /* drift */
    run(2.0);
    shot("4-tweaked");
    tap(B_A); run(1.0); dw_view(&v);
    shot("5-frozen");
    CHECK(v.out_seconds < 0, "freeze says forever");
    tap(B_A);
    tap(B_R1); tap(B_R1); run(0.3);
    tap(B_START); run(3.0); dw_view(&v);
    CHECK(v.rec && v.rec_seconds > 1.0, "recording (%.1f s)", v.rec_seconds);
    shot("6-recording");
    tap(B_START); dw_view(&v);
    CHECK(!v.rec, "recording stopped");
    tap(B_R2); run(1.0);
    shot("7-dice");
    tap(B_L2);
    tap(B_B); run(0.3); dw_view(&v);
    CHECK(!v.playing, "B stops it");
    tap(B_B); run(0.5); dw_view(&v);
    CHECK(v.playing, "B starts it");

    printf("back to the list, and the new file is on it\n");
    tap(B_SELECT);
    CHECK(ui_screen() == 0, "SELECT goes to the list");
    tap(B_SELECT);
    CHECK(ui_file_count() == 4, "now %d sounds (the recording is STRETCHED)", ui_file_count());
    shot("8-files-with-recording");
    tap(B_DOWN); tap(B_DOWN); tap(B_DOWN);
    ui_press(B_A, T); run(0.02); ui_release(B_A, T); run(1.0); dw_view(&v);
    CHECK(v.loaded && v.seconds > 3.0, "the recording opens too (%.1f s)", v.seconds);

    printf("live: the synth through the adapter\n");
    dw_view(&v); unsigned gaps0 = v.gaps; printf("  (gaps so far %u)\n", gaps0);
    ui_input(1);
    tap(B_SELECT);
    for (int i = 0; i < 8; i++) tap(B_UP);
    tap(B_A); run(0.2); dw_view(&v);
    CHECK(ui_screen() == 1 && v.live && v.playing, "LIVE INPUT is the first row and opens");
    {   /* a synth note comes in, then stops */
        static float l[512], r[512];
        for (double s = 0; s < 3.0; s += 512.0 / 48000) {
            for (int i = 0; i < 512; i++) { double t = T + i / 48000.0; l[i] = (float)(0.4 * sin(6.2831853 * 220 * t) * (0.6 + 0.4 * sin(6.2831853 * 0.7 * t))); r[i] = 0.f; }
            engine_process(l, r, 512);
            T += 512.0 / 48000; ui_tick(T); usleep(2600);
        }
    }
    dw_view(&v);
    CHECK(v.peak > 0.05 && v.in_peak > 0.03, "what comes in comes out, dwelt on (in %.2f, out %.2f)", v.in_peak, v.peak);
    CHECK(v.gaps == gaps0, "no gaps live (%u)", v.gaps - gaps0);
    shot("9-live");
    tap(B_A); run(1.5); dw_view(&v);
    CHECK(v.peak > 0.05, "frozen: the moment keeps sounding after the playing stopped (out %.2f)", v.peak);
    shot("10-live-frozen");
    tap(B_A);
    run(8.0); dw_view(&v);
    CHECK(v.peak < 0.02, "unfrozen: back to now, which is quiet (out %.3f)", v.peak);
    ui_input(0); run(0.1);
    shot("11-live-no-adapter");
    tap(B_SELECT);
    shot("12-files-live-row");

    printf("the volume buttons\n");
    ui_volume(-1, 0, T);   /* the Brick's speaker: left to the firmware */
    ui_volume(1, 1, T); ui_volume(1, 1, T); run(0.3);
    shot("14-volume");
    run(2.0);
    printf("quitting: holding MENU\n");
    ui_press(B_MENU, T);
    int q = 0; for (int i = 0; i < 40 && !q; i++) { T += 0.05; q = ui_tick(T); }
    CHECK(q, "held MENU quits");
    ui_save();
    CHECK(access("state.txt", R_OK) == 0, "settings were kept");
    printf("starting again: back where it was left\n");
    dw_play(0); run(0.2);
    ui_init(9); run(0.5); dw_view(&v);
    CHECK(ui_screen() == 1 && v.live && v.playing, "opens LIVE straight away, as it was left");
    shot("13-resumed");
    dw_quit();
    printf("%s\n", fails ? "SOME FAILED" : "ALL OK");
    return fails != 0;
}
