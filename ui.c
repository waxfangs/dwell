/* DWELL - the screens and what the buttons do (see ui.h) */
#include "ui.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include "draw.h"
#include "dsp.h"
#include "wav.h"
#include "log.h"

#define MAX_FILES 300
#define MAX_SECONDS 600.0          /* ten minutes is the most that is loaded */

enum { SC_FILES, SC_PLAY };
/* live, the first row is DRY instead of STRETCH (live is always now: nothing to stretch) */
enum { R_STRETCH, R_WINDOW, R_SPREAD, R_PITCH, R_TONE, R_DRIFT, R_LEVEL, R_COUNT };
static const char *ROW_NAME[R_COUNT] = { "STRETCH", "WINDOW", "SPREAD", "PITCH", "TONE", "DRIFT", "VOLUME" };
static const char *ROW_HELP[R_COUNT] = {
    "HOW MUCH LONGER IT LASTS. X2000: A SECOND BECOMES HALF AN HOUR.",
    "BIG: SMOOTH AND DREAMY. SMALL: GRAINY, AND QUICKER TO CHANGE.",
    "SMEARS PITCHES TOGETHER: SHIMMER, THEN WIND AND AIR.",
    "UP OR DOWN IN SEMITONES. 12 IS AN OCTAVE.",
    "LEFT: DARKER AND SOFTER. RIGHT: BRIGHTER AND AIRIER.",
    "LETS THE STRETCH AND THE PLACE WANDER BY THEMSELVES.",
    "HOW LOUD IT IS. WITH THE ADAPTER, THE VOLUME BUTTONS TURN THIS.",
};
static const char *HELP_DRY = "HOW MUCH OF YOUR PLAYING YOU HEAR AS IT IS, UNDER THE CLOUD.";
static const char *HELP_LIVE_WINDOW = "BIG: SMOOTH, FOLLOWS YOU SLOWLY. SMALL: GRAINY, FOLLOWS QUICKLY.";
static const char *HELP_LIVE_DRIFT = "LETS IT REACH BACK INTO THE LAST FEW SECONDS BY ITSELF.";

static WavInfo files[MAX_FILES];
static int nfiles, fsel, ftop;           /* fsel/ftop count rows of the list: row 0 is LIVE, then the files */
#define LIVE_PATH "LIVE"
static int in_ok = -1;                   /* is the input open (from main), -1: not told */
static int screen = SC_FILES;
static int row;
static DwParams P = { 15, 12, 20, 0, -6, 0, 0, 1, 0, 60 };
static DwParams P_undo;
static int have_undo;
static char cur_name[64];
static char cur_path[256];
static int cut_note;
static unsigned rng = 1;

static int held[B_COUNT];
static double held_t[B_COUNT], rep_next[B_COUNT];
static int swallow[B_COUNT];
static double menu_t;
static int want_quit;
static int pending_load = -1;           /* a file to open, or PENDING_LIVE */
#define PENDING_LIVE 100000
static double load_after;
static const char *toast_txt;
static char toast_buf[96];
static double toast_t;

static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static int clampi(int v, int a, int b) { return v < a ? a : v > b ? b : v; }
static unsigned rn(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }
static float rf(void) { return (float)(rn() & 0xffff) / 65535.f; }

static void say(double now, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vsnprintf(toast_buf, sizeof(toast_buf), fmt, ap); va_end(ap);
    toast_txt = toast_buf; toast_t = now;
}

/* ---------- settings kept between runs ---------- */
static void load_state(void)
{
    FILE *f = fopen("state.txt", "r");
    if (!f) return;
    char k[32], v[256];
    while (fscanf(f, "%31s %255[^\n]", k, v) == 2) {
        if (!strcmp(k, "win")) P.win = clampi(atoi(v), DW_WIN_MIN, DW_WIN_MAX);
        else if (!strcmp(k, "stretch")) P.stretch_i = clampi(atoi(v), 0, DW_STRETCH_MAX);
        else if (!strcmp(k, "spread")) P.spread = clampi(atoi(v), 0, 100);
        else if (!strcmp(k, "pitch")) P.pitch = clampi(atoi(v), -24, 24);
        else if (!strcmp(k, "drift")) P.drift = clampi(atoi(v), 0, 100);
        else if (!strcmp(k, "level")) P.level_db = clampi(atoi(v), -40, 6);
        else if (!strcmp(k, "loop")) P.loop = atoi(v) != 0;
        else if (!strcmp(k, "tone")) P.tone = clampi(atoi(v), -100, 100);
        else if (!strcmp(k, "dry")) P.dry = clampi(atoi(v), 0, 100);
        else if (!strcmp(k, "file")) snprintf(cur_path, sizeof(cur_path), "%s", v);
    }
    fclose(f);
}

void ui_save(void)
{
    FILE *f = fopen("state.txt.tmp", "w");
    if (!f) return;
    fprintf(f, "win %d\nstretch %d\nspread %d\npitch %d\ndrift %d\nlevel %d\nloop %d\ntone %d\ndry %d\nfile %s\n",
            P.win, P.stretch_i, P.spread, P.pitch, P.drift, P.level_db, P.loop, P.tone, P.dry, cur_path);
    if (fclose(f) == 0) rename("state.txt.tmp", "state.txt");
}

static void scan(void)
{
    nfiles = 0;
    nfiles = wav_scan("sounds", "SOUNDS", files, nfiles, MAX_FILES);
    nfiles = wav_scan("../FERRIC/mixdowns", "FERRIC", files, nfiles, MAX_FILES);
    nfiles = wav_scan("stretched", "STRETCHED", files, nfiles, MAX_FILES);
    if (!strcmp(cur_path, LIVE_PATH)) fsel = 0;
    for (int i = 0; i < nfiles; i++) if (!strcmp(files[i].path, cur_path)) { fsel = i + 1; break; }
    if (fsel > nfiles) fsel = 0;
    nlog("found %d sounds", nfiles);
}

void ui_init(unsigned seed)
{
    rng = seed | 1u;
    load_state();
    scan();
    P.freeze = 0;
    dw_set(&P);
    /* back where you left off: open the last sound (or LIVE) straight away */
    if (!strcmp(cur_path, LIVE_PATH)) { pending_load = PENDING_LIVE; load_after = 0; }
    else if (cur_path[0] && fsel > 0) { pending_load = fsel - 1; load_after = 0; }
}

int ui_screen(void) { return screen; }
int ui_file_count(void) { return nfiles; }

static double vol_shown;   /* when the volume buttons were last used */
void ui_volume(int dir, int adapter, double now)
{
    if (!adapter) return;            /* the Brick's speaker: the firmware's own volume does it */
    P.level_db = clampi(P.level_db + dir * 2, -40, 6);
    dw_set(&P);
    vol_shown = now;
    ui_save();
}
void ui_input(int ok) { in_ok = ok; }

static int is_live(void) { DwView v; dw_view(&v); return v.live; }

/* ---------- doing things ---------- */
static void push(void) { dw_set(&P); }

static void load_file(int i, double now)
{
    if (i < 0 || i >= nfiles) return;
    int16_t *l, *r; long n; int cut;
    nlog("loading %s", files[i].path);
    if (!wav_load(files[i].path, 48000, MAX_SECONDS, &l, &r, &n, &cut)) { say(now, "COULD NOT READ THAT FILE"); return; }
    if (!dw_load(l, r, n, 48000)) { say(now, "THAT SOUND IS TOO SHORT"); return; }
    snprintf(cur_name, sizeof(cur_name), "%s", files[i].name);
    snprintf(cur_path, sizeof(cur_path), "%s", files[i].path);
    cut_note = cut;
    screen = SC_PLAY;
    if (cut) say(now, "LONGER THAN 10 MINUTES: THE FIRST 10 ARE LOADED");
    dw_play(1);
    ui_save();
}

static void open_live(double now)
{
    if (!dw_live()) { say(now, "NOT ENOUGH MEMORY"); return; }
    snprintf(cur_name, sizeof(cur_name), "LIVE");
    snprintf(cur_path, sizeof(cur_path), "%s", LIVE_PATH);
    cut_note = 0;
    if (P.freeze) { P.freeze = 0; push(); }
    screen = SC_PLAY;
    if (in_ok == 0) say(now, "NO INPUT YET: PLUG IN THE USB ADAPTER");
    else say(now, "LISTENING. A HOLDS THE MOMENT");
    dw_play(1);
    ui_save();
}

static void change(int dir, int big)
{
    int s = big ? 5 : 1;
    switch (row) {
    case R_STRETCH:
        if (is_live()) { P.dry = clampi(P.dry + dir * 10 * (big ? 2 : 1), 0, 100); break; }
        P.stretch_i = clampi(P.stretch_i + dir * (big ? 4 : 1), 0, DW_STRETCH_MAX); break;
    case R_WINDOW: P.win = clampi(P.win + dir, DW_WIN_MIN, DW_WIN_MAX); break;
    case R_SPREAD: P.spread = clampi(P.spread + dir * 5 * (big ? 2 : 1), 0, 100); break;
    case R_PITCH: P.pitch = clampi(P.pitch + dir * (big ? 12 : 1), -24, 24); break;
    case R_DRIFT: P.drift = clampi(P.drift + dir * 5 * (big ? 2 : 1), 0, 100); break;
    case R_TONE: P.tone = clampi(P.tone + dir * 10 * (big ? 2 : 1), -100, 100); break;
    case R_LEVEL: P.level_db = clampi(P.level_db + dir * s, -40, 6); break;
    }
    push();
}

static void dice(double now)
{
    P_undo = P; have_undo = 1;
    P.stretch_i = 8 + (int)(rn() % 28);                 /* x4 .. x500 */
    P.win = 13 + (int)(rn() % 5);                        /* 2^13 .. 2^17 */
    P.spread = (int)(rn() % 4) * 10;
    P.pitch = (rn() % 3 == 0) ? (int)(rn() % 13) - 6 : 0;
    P.drift = (int)(rn() % 4) * 10;
    P.tone = (rn() % 2) ? 0 : (int)(rn() % 9) * 10 - 40;
    push();
    if (is_live()) { say(now, "ROLLED: WINDOW %d, SPREAD %d%%, DRIFT %d%%. L2 GOES BACK", 1 << P.win, P.spread, P.drift); return; }
    dw_seek(rf());
    say(now, "ROLLED: X%.0f, WINDOW %d, SPREAD %d%%. L2 GOES BACK", dw_stretch_value(P.stretch_i), 1 << P.win, P.spread);
}

static void scrub(int dir, int big)
{
    DwView v; dw_view(&v);
    dw_seek(clampf((float)v.pos + (float)dir * (big ? 0.10f : 0.02f), 0.f, 1.f));
}

static void stop_or_rec_toggle(double now)
{
    DwView v; dw_view(&v);
    if (v.rec) { dw_rec_stop(); say(now, "SAVED TO STRETCHED/%s", v.rec_name); scan(); return; }
    if (!v.loaded) return;
    if (dw_rec_start("stretched", v.live ? "live" : cur_name)) { if (!v.playing) dw_play(1); say(now, "RECORDING. START AGAIN TO STOP"); }
    else say(now, "COULD NOT MAKE THE FILE");
}

static void action(int b, double now)
{
    if (screen == SC_FILES) {
        switch (b) {
        case B_UP: if (fsel > 0) fsel--; break;
        case B_DOWN: if (fsel < nfiles) fsel++; break;
        case B_L1: fsel = clampi(fsel - 8, 0, nfiles); break;
        case B_R1: fsel = clampi(fsel + 8, 0, nfiles); break;
        case B_A: pending_load = fsel == 0 ? PENDING_LIVE : fsel - 1; load_after = now + 0.05; break;
        case B_RIGHT: case B_START: { DwView v; dw_view(&v); if (v.loaded) screen = SC_PLAY; } break;
        case B_SELECT: scan(); say(now, "FOUND %d SOUNDS", nfiles); break;
        }
        return;
    }
    switch (b) {
    case B_UP: if (row > 0) row--; break;
    case B_DOWN: if (row + 1 < R_COUNT) row++; break;
    case B_LEFT: change(-1, held[B_Y]); break;
    case B_RIGHT: change(1, held[B_Y]); break;
    case B_B: { DwView v; dw_view(&v); dw_play(!v.playing); } break;
    case B_A:
        P.freeze = !P.freeze; push();
        if (is_live()) say(now, P.freeze ? "HOLDING THIS MOMENT. A TO LISTEN AGAIN" : "LISTENING");
        else say(now, P.freeze ? "HOLDING THIS MOMENT. A TO MOVE ON" : "MOVING ON");
        break;
    case B_X: if (is_live()) break; P.loop = !P.loop; push(); say(now, P.loop ? "LOOPING" : "PLAYS ONCE, THEN STOPS"); break;
    case B_L1: if (!is_live()) scrub(-1, held[B_Y]); break;
    case B_R1: if (!is_live()) scrub(1, held[B_Y]); break;
    case B_R2: dice(now); break;
    case B_L2: if (have_undo) { DwParams t = P; P = P_undo; P_undo = t; push(); say(now, "BACK"); } break;
    case B_START: stop_or_rec_toggle(now); break;
    case B_SELECT: screen = SC_FILES; break;
    }
}

void ui_press(int b, double now)
{
    if (b < 0 || b >= B_COUNT || held[b]) return;
    held[b] = 1; held_t[b] = now; rep_next[b] = now + 0.4; swallow[b] = 0;
    if (b == B_MENU) { menu_t = now; return; }
    action(b, now);
}

void ui_release(int b, double now)
{
    (void)now;
    if (b < 0 || b >= B_COUNT) return;
    held[b] = 0;
    if (b == B_MENU) menu_t = 0;
}

int ui_tick(double now)
{
    if (pending_load >= 0 && now >= load_after) { int i = pending_load; pending_load = -1; if (i == PENDING_LIVE) open_live(now); else load_file(i, now); }
    static const int REP[6] = { B_UP, B_DOWN, B_LEFT, B_RIGHT, B_L1, B_R1 };
    for (int k = 0; k < 6; k++) {
        int b = REP[k];
        if (held[b] && now >= rep_next[b]) {
            action(b, now);
            rep_next[b] = now + (b == B_L1 || b == B_R1 ? 0.25 : 0.07);
        }
    }
    if (menu_t > 0 && now - menu_t > 1.2) want_quit = 1;   /* hold MENU to leave */
    return want_quit;
}

/* ---------- looks: a graphic score. Paper, ink and pencil; red only for "now" and REC ---------- */
static inline Col hx(unsigned v) { return col((float)(v >> 16 & 255), (float)(v >> 8 & 255), (float)(v & 255)); }
static Col PAPER, INK, PENCIL, RULE, RED, SLIP;
static uint32_t paper_fb[SCR_W * SCR_H];
static int paper_ready;

static void colours(void)
{
    PAPER = hx(0xebe4d4);
    INK = hx(0x1c1a17);
    PENCIL = hx(0x6b655a);      /* dark enough to read at a glance */
    RULE = hx(0xc4bba6);
    RED = hx(0xb8321c);
    SLIP = hx(0xf6f2e8);
}

/* the paper, with its grain, is made once and copied in each frame */
static void paper(uint32_t *fb)
{
    if (!paper_ready) {
        dr_target(paper_fb);
        dr_blend(0, 0, SCR_W, SCR_H, PAPER, 1.f);
        unsigned s = 12345;
        for (int i = 0; i < 9000; i++) {
            s = s * 1664525u + 1013904223u; int x = (int)((s >> 8) % SCR_W);
            s = s * 1664525u + 1013904223u; int y = (int)((s >> 8) % SCR_H);
            s = s * 1664525u + 1013904223u;
            dr_px(x, y, (s >> 9) & 1 ? INK : hx(0xffffff), (float)((s >> 12) & 255) / 255.f * .05f);
        }
        paper_ready = 1;
    }
    memcpy(fb, paper_fb, sizeof(paper_fb));
    dr_target(fb);
}

/* the fermata: "hold this as long as you like" */
static void fermata(float cx, float cy, float s, Col c, float a)
{
    for (float t = 0; t <= 3.14159f; t += 0.5f / s) {
        float w = (0.6f + 0.9f * sinf(t)) * s / 8.f;
        dr_disc(cx + cosf(t) * s, cy - sinf(t) * s * .8f, w, c, a);
    }
    dr_disc(cx, cy - s * .15f, s * .14f + .5f, c, a);
}

static void fmt_time(double s, char *o, int n)
{
    if (s < 0) { snprintf(o, (size_t)n, "FOREVER"); return; }
    if (s >= 36000) { snprintf(o, (size_t)n, "OVER 10 H"); return; }
    int h = (int)(s / 3600), m = (int)(s / 60) % 60, sec = (int)s % 60;
    if (h) snprintf(o, (size_t)n, "%d:%02d:%02d", h, m, sec); else snprintf(o, (size_t)n, "%d:%02d", m, sec);
}

static void upper(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) d[i] = (char)toupper((unsigned char)s[i]);
    d[i] = 0;
}

/* text cut to fit a width, with ".." when it doesn't */
static void fit(char *s, int w)
{
    int max = w / 6;
    if ((int)strlen(s) > max && max > 2) { s[max - 2] = '.'; s[max - 1] = '.'; s[max] = 0; }
}

static void header(const UiEnv *e, const char *title)
{
    dr_text(16, 10, "DWELL", 2, INK, 1.f);
    char b[48];
    int rx = SCR_W - 16;
    if (e && e->battery >= 0) {
        snprintf(b, sizeof(b), "%s%d%%", e->charging ? "+" : "", e->battery);
        rx -= dr_text_w(b, 1);
        dr_text(rx, 17, b, 1, e->battery < 15 ? RED : PENCIL, 1.f);
        rx -= 12;
    }
    if (e && e->out_label) { rx -= dr_text_w(e->out_label, 1); dr_text(rx, 17, e->out_label, 1, e->out_ok ? PENCIL : RED, 1.f); }
    if (title && *title) {
        char t[80]; upper(t, title, sizeof(t));
        fit(t, rx - 12 - 96);
        dr_text(96, 17, t, 1, PENCIL, 1.f);
    }
}

static void hints(const char *s)
{
    dr_hline(16, SCR_W - 17, SCR_H - 22, RULE, .8f);
    dr_text_c(SCR_W / 2, SCR_H - 14, s, 1, PENCIL, 1.f);
}

static void toast_draw(double now)
{
    float a = clampf((float)(3.0 - (now - toast_t)), 0.f, 1.f);
    if (!toast_txt || a <= 0.f) return;
    char t[96]; snprintf(t, sizeof(t), "%s", toast_txt); fit(t, SCR_W - 60);
    int w = dr_text_w(t, 1) + 28;
    int x = SCR_W / 2 - w / 2, y = 142;
    dr_blend(x + 2, y + 2, w, 22, INK, .12f * a);            /* a slip of paper laid on the page */
    dr_blend(x, y, w, 22, SLIP, a);
    dr_round_line(x, y, w, 22, 1, INK, .8f * a);
    dr_text_c(SCR_W / 2, y + 8, t, 1, INK, a);
}

static void screen_files(double now)
{
    (void)now;
    const int rows = 13, rh = 23, y0 = 40;
    int nrows = nfiles + 1;
    if (fsel < ftop) ftop = fsel;
    if (fsel >= ftop + rows) ftop = fsel - rows + 1;
    for (int i = 0; i < rows && ftop + i < nrows; i++) {
        int y = y0 + i * rh, on = ftop + i == fsel;
        int idx = ftop + i;
        dr_hline(20, SCR_W - 21, y + rh - 4, RULE, .9f);
        if (on) dr_disc(14.f, (float)y + 9.5f, 2.5f, RED, 1.f);
        if (idx == 0) {   /* LIVE: whatever comes in through the adapter */
            dr_text(24, y + 6, "LIVE INPUT", 1, on ? INK : INK, 1.f);
            if (on) dr_hline(24, 24 + dr_text_w("LIVE INPUT", 1), y + 15, INK, 1.f);
            dr_text(24 + dr_text_w("LIVE INPUT  ", 1), y + 6, "- THE SYNTH, AS YOU PLAY", 1, PENCIL, 1.f);
            if (in_ok == 0) dr_text_r(SCR_W - 24, y + 6, "NO ADAPTER", 1, RED, 1.f);
            if (!strcmp(cur_path, LIVE_PATH)) fermata(SCR_W - 30 - (in_ok == 0 ? 70 : 0), y + 11, 5, INK, .8f);
            continue;
        }
        const WavInfo *w = &files[idx - 1];
        char nm[64], t[24];
        upper(nm, w->name, sizeof(nm));
        fit(nm, 300);
        fmt_time(w->seconds, t, sizeof(t));
        dr_text(24, y + 6, nm, 1, INK, 1.f);
        if (on) dr_hline(24, 24 + dr_text_w(nm, 1), y + 15, INK, 1.f);
        dr_text_r(SCR_W - 24, y + 6, t, 1, PENCIL, 1.f);
        dr_text_r(SCR_W - 84, y + 6, w->group, 1, PENCIL, 1.f);
        if (!strcmp(w->path, cur_path)) fermata(SCR_W - 30 - dr_text_w(w->group, 1) - 70, y + 11, 5, INK, .8f);
    }
    if (nfiles == 0) {
        dr_text_c(SCR_W / 2, 150, "NO SOUNDS YET", 2, INK, 1.f);
        dr_text_c(SCR_W / 2, 186, "COPY WAV FILES INTO APPS/DWELL/SOUNDS", 1, INK, 1.f);
        dr_text_c(SCR_W / 2, 204, "FERRIC MIXDOWNS SHOW UP HERE BY THEMSELVES", 1, PENCIL, 1.f);
        dr_text_c(SCR_W / 2, 222, "THEN PRESS SELECT TO LOOK AGAIN", 1, PENCIL, 1.f);
    }
    if (nrows > rows) {   /* where we are in a long list */
        int h = (rows * rh) * rows / nrows;
        int y = y0 + (rows * rh - h) * ftop / (nrows - rows);
        dr_blend(SCR_W - 8, y, 2, h < 8 ? 8 : h, PENCIL, 1.f);
    }
}

static void param_value(int r, int live, char *o, int n)
{
    switch (r) {
    case R_STRETCH:
        if (live) { snprintf(o, (size_t)n, "%d%%", P.dry); break; }
        { float s = dw_stretch_value(P.stretch_i); if (s < 10.f) snprintf(o, (size_t)n, "X%.1f", s); else snprintf(o, (size_t)n, "X%.0f", s); } break;
    case R_WINDOW: snprintf(o, (size_t)n, "%d (%.2f S)", 1 << P.win, (double)(1 << P.win) / 48000.0); break;
    case R_SPREAD: snprintf(o, (size_t)n, "%d%%", P.spread); break;
    case R_PITCH: snprintf(o, (size_t)n, "%+d ST", P.pitch); break;
    case R_TONE: if (P.tone == 0) snprintf(o, (size_t)n, "EVEN"); else snprintf(o, (size_t)n, "%s %d", P.tone < 0 ? "DARK" : "BRIGHT", abs(P.tone)); break;
    case R_DRIFT: snprintf(o, (size_t)n, "%d%%", P.drift); break;
    case R_LEVEL: snprintf(o, (size_t)n, "%+d DB", P.level_db); break;
    }
}

static float param_frac(int r, int live)
{
    switch (r) {
    case R_STRETCH: return live ? P.dry / 100.f : (float)P.stretch_i / DW_STRETCH_MAX;
    case R_WINDOW: return (float)(P.win - DW_WIN_MIN) / (DW_WIN_MAX - DW_WIN_MIN);
    case R_SPREAD: return P.spread / 100.f;
    case R_PITCH: return (P.pitch + 24) / 48.f;
    case R_TONE: return (P.tone + 100) / 200.f;
    case R_DRIFT: return P.drift / 100.f;
    case R_LEVEL: return (P.level_db + 40) / 46.f;
    }
    return 0.f;
}

static void wrap_text(int x, int y, int w, const char *s, Col c)
{
    int per = w / 6;
    char line[96];
    int n = (int)strlen(s), i = 0;
    while (i < n) {
        int len = n - i < per ? n - i : per;
        if (i + len < n) { int k = len; while (k > 0 && s[i + k] != ' ') k--; if (k > 0) len = k; }
        snprintf(line, sizeof(line), "%.*s", len, s + i);
        dr_text(x, y, line, 1, c, 1.f);
        y += 11; i += len; while (s[i] == ' ') i++;
    }
}

static unsigned hash2(unsigned a, unsigned b) { unsigned h = a * 2654435761u ^ (b + 0x9e3779b9u + (a << 6) + (a >> 2)); h ^= h >> 15; h *= 2246822519u; h ^= h >> 13; return h; }

static void screen_play(double now, const UiEnv *env)
{
    (void)env;
    DwView v; dw_view(&v);
    const uint8_t *ov = dw_overview();

    /* the stave, and the sound as one brush stroke across it; what is heard turns to pencil */
    const int sx = 16, sw = SCR_W - 32, mid = 88;
    for (int k = 0; k < 5; k++) dr_hline(sx, sx + sw - 1, 44 + k * 22, RULE, .7f);
    int head = (int)(v.pos * sw);
    for (int x = 0; x < sw; x++) {
        int c = x * DW_OV / sw;
        float a = sqrtf(ov[c] / 255.f) * 40.f;
        if (a < .5f) continue;
        float wob = 1.2f * sinf(x * .07f);
        int past = x < head;
        dr_vline(sx + x, (int)(mid - a + wob), (int)(mid + a * .85f + wob), past ? PENCIL : INK, past ? .45f : .9f);
    }
    if (!P.loop && !v.live) dr_text(sx + 2, 32, "ONCE", 1, PENCIL, 1.f);
    int hx_ = sx + head;
    if (P.freeze) { fermata(hx_, 36, 9, INK, 1.f); dr_line(hx_, 40, hx_, 138, RED, 1.f, 1.4f); }
    else { dr_tri(hx_ - 4, 30, hx_ + 4, 30, hx_, 37, RED, 1.f); dr_line(hx_, 34, hx_, 138, RED, 1.f, 1.4f); }

    char a[24], b[24], c[24], line[96];
    if (v.live) {
        if (in_ok == 0) dr_text_c(SCR_W / 2, mid - 3, "NO INPUT: PLUG IN THE USB ADAPTER", 1, RED, 1.f);
        dr_text(sx, 150, "THE LAST 10 SECONDS", 1, PENCIL, 1.f);
        /* what comes in */
        int mx = sx + sw - 90;
        dr_text_r(mx - 8, 150, "IN", 1, PENCIL, 1.f);
        dr_hline(mx, mx + 89, 153, RULE, 1.f);
        float idb = v.in_peak > 0.f ? 20.f * log10f(v.in_peak) : -90.f;
        int iw = (int)(clampf((idb + 48.f) / 48.f, 0.f, 1.f) * 90);
        if (iw > 0) dr_blend(mx, 152, iw, 3, idb > -1.f ? RED : INK, P.freeze ? .35f : 1.f);
        if (P.freeze) dr_text_c(SCR_W / 2, 150, "HOLDING. NOTHING NEW COMES IN", 1, RED, 1.f);
    } else {
        fmt_time(v.pos * v.seconds, a, sizeof(a));
        fmt_time(v.seconds, b, sizeof(b));
        snprintf(line, sizeof(line), "%s OF %s", a, b);
        dr_text(sx, 150, line, 1, PENCIL, 1.f);
        fmt_time(v.out_seconds, c, sizeof(c));
        if (P.freeze) dr_text_r(sx + sw, 150, "HOLD, FOR AS LONG AS YOU LIKE", 1, RED, 1.f);
        else { snprintf(line, sizeof(line), "THE REST LASTS %s", c); dr_text_r(sx + sw, 150, line, 1, PENCIL, 1.f); }
    }

    /* the settings, written down the left like directions on a score */
    const int px = 20, pw = 232, py = 166, rh = 20;
    for (int r = 0; r < R_COUNT; r++) {
        int y = py + r * rh, on = r == row;
        const char *name = (v.live && r == R_STRETCH) ? "DRY" : ROW_NAME[r];
        char val[40];
        param_value(r, v.live, val, sizeof(val));
        if (r == R_STRETCH && !v.live && P.drift > 0 && v.stretch > 0.f) snprintf(val, sizeof(val), v.stretch < 10.f ? "X%.1f NOW" : "X%.0f NOW", v.stretch);
        dr_text(px, y, name, 1, on ? INK : PENCIL, 1.f);
        dr_text_r(px + pw, y, val, 1, on ? INK : PENCIL, 1.f);
        int ly = y + 12;
        dr_hline(px, px + pw, ly, on ? PENCIL : RULE, 1.f);
        int tx = px + (int)(param_frac(r, v.live) * pw);
        dr_line(tx, ly - 2, tx, ly + 2, on ? RED : INK, 1.f, on ? 1.8f : 1.1f);
        if (on) dr_disc(px - 7, y + 3, 2.5f, RED, 1.f);
    }
    const char *help = (v.live && row == R_STRETCH) ? HELP_DRY : (v.live && row == R_WINDOW) ? HELP_LIVE_WINDOW : (v.live && row == R_DRIFT) ? HELP_LIVE_DRIFT : ROW_HELP[row];
    wrap_text(px, py + R_COUNT * rh + 5, pw, help, PENCIL);

    /* what it sounds like: a cluster of dots, like a score drawn in stipple */
    const int bx = 280, by = 180, bw = 216, bh = 126;
    dr_text(bx, py, "WHAT YOU HEAR", 1, PENCIL, 1.f);
    static float disp[DW_BANDS];
    for (int i = 0; i < DW_BANDS; i++) {
        disp[i] += (v.bands[i] - disp[i]) * (v.bands[i] > disp[i] ? 0.5f : 0.12f);
        int n = (int)(disp[i] * disp[i] * 30.f);
        for (int k = 0; k < n; k++) {
            unsigned h = hash2((unsigned)i, (unsigned)k);
            float y = by + bh - ((h & 1023) / 1023.f) * disp[i] * bh;
            float x = bx + (float)i * bw / DW_BANDS + ((h >> 10) & 7) * .4f;
            dr_disc(x, y, .9f + ((h >> 13) & 3) * .25f, INK, .8f);
        }
    }
    dr_hline(bx, bx + bw, by + bh + 2, INK, .8f);
    /* how loud, as a thin pencil line under it */
    float db = v.peak > 0.f ? 20.f * log10f(v.peak) : -90.f;
    int mw = (int)(clampf((db + 48.f) / 48.f, 0.f, 1.f) * bw);
    if (mw > 0) dr_blend(bx, by + bh + 7, mw, 2, db > -3.f ? RED : PENCIL, 1.f);

    /* the state, as marks at the foot of the page */
    int x = 20; const int y = SCR_H - 40;
    if (v.playing) dr_disc(x + 3, y + 3, 3.f, INK, 1.f); else dr_ring(x + 3, y + 3, 3.f, PENCIL, 1.f);
    x += dr_text(x + 11, y, v.playing ? "PLAYING" : "STOPPED", 1, v.playing ? INK : PENCIL, 1.f) + 30;
    if (P.freeze) fermata(x + 5, y + 8, 6, INK, 1.f); else { for (float t = 0; t <= 3.14159f; t += .2f) dr_px((int)(x + 5 + cosf(t) * 6), (int)(y + 8 - sinf(t) * 5), PENCIL, 1.f); }
    x += dr_text(x + 15, y, "HOLD", 1, P.freeze ? INK : PENCIL, 1.f) + 34;
    if (!v.live) { x += dr_text(x, y, P.loop ? "LOOP" : "ONCE", 1, INK, 1.f) + 24; }
    char rec[40];
    if (v.rec) { char t[24]; fmt_time(v.rec_seconds, t, sizeof(t)); snprintf(rec, sizeof(rec), "REC %s", t); dr_disc(x + 4, y + 3, 4.f, RED, 1.f); }
    else { snprintf(rec, sizeof(rec), "REC"); dr_ring(x + 4, y + 3, 4.f, RED, 1.f); }
    dr_text(x + 13, y, rec, 1, RED, 1.f);
    if (v.gaps) { snprintf(line, sizeof(line), "GAPS %u", v.gaps); dr_text_r(SCR_W - 20, y, line, 1, PENCIL, .7f); }
    (void)now; (void)cut_note;
}

static void screen_splash_body(void)
{
    fermata(SCR_W / 2, 132, 22, INK, 1.f);
    dr_text_c(SCR_W / 2, 150, "DWELL", 5, INK, 1.f);
    dr_hline(SCR_W / 2 - 90, SCR_W / 2 + 90, 196, RULE, 1.f);
    dr_text_c(SCR_W / 2, 210, "STAY IN ONE MOMENT FOR AS LONG AS YOU LIKE", 1, PENCIL, 1.f);
}

void ui_splash(uint32_t *fb)
{
    colours();
    paper(fb);
    screen_splash_body();
}

void ui_draw(uint32_t *fb, double now, const UiEnv *env)
{
    colours();
    paper(fb);
    if (pending_load >= 0) {
        header(env, NULL);
        fermata(SCR_W / 2, 168, 14, INK, 1.f);
        dr_text_c(SCR_W / 2, 186, "ONE MOMENT", 1, PENCIL, 1.f);
    } else if (screen == SC_FILES) {
        header(env, "SOUNDS");
        screen_files(now);
        hints("A OPEN   UP/DOWN CHOOSE   L1/R1 PAGE   RIGHT BACK   SELECT LOOK AGAIN");
    } else {
        int live = is_live();
        header(env, live ? "LIVE, AS YOU PLAY" : cur_name);
        screen_play(now, env);
        if (live) hints("B PLAY   A HOLD   START REC   R2 DICE   SELECT LIST");
        else hints("B PLAY  A HOLD  X LOOP  START REC  L1/R1 SCRUB  R2 DICE  SELECT LIST");
    }
    toast_draw(now);
    /* the volume, while the buttons are used: a slip at the top with a pencil line */
    float va = clampf((float)(1.8 - (now - vol_shown)), 0.f, 1.f);
    if (vol_shown > 0 && va > 0.f) {
        int w = 220, x = SCR_W / 2 - w / 2, y = 34;
        dr_blend(x + 2, y + 2, w, 30, INK, .12f * va);
        dr_blend(x, y, w, 30, SLIP, va);
        dr_round_line(x, y, w, 30, 1, INK, .8f * va);
        char t[32]; snprintf(t, sizeof(t), "VOLUME %+d DB", P.level_db);
        dr_text(x + 10, y + 6, t, 1, INK, va);
        int lx = x + 10, lw = w - 20, ly = y + 21;
        dr_hline(lx, lx + lw, ly, PENCIL, va);
        int tx = lx + (int)((P.level_db + 40) / 46.f * lw);
        dr_line(tx, ly - 3, tx, ly + 3, P.level_db > 0 ? RED : INK, va, 1.8f);
        if (P.level_db > 0) dr_text_r(x + w - 10, y + 6, "LOUD", 1, RED, va);
    }
}
