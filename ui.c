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
enum { R_STRETCH, R_WINDOW, R_SPREAD, R_PITCH, R_DRIFT, R_LEVEL, R_COUNT };
static const char *ROW_NAME[R_COUNT] = { "STRETCH", "WINDOW", "SPREAD", "PITCH", "DRIFT", "LEVEL" };
static const char *ROW_HELP[R_COUNT] = {
    "HOW MUCH LONGER IT LASTS. X2000: A SECOND BECOMES HALF AN HOUR.",
    "BIG: SMOOTH AND DREAMY. SMALL: GRAINY, AND IT REACTS FASTER.",
    "SMEARS PITCHES TOGETHER: SHIMMER, THEN WIND AND AIR.",
    "UP OR DOWN IN SEMITONES. 12 IS AN OCTAVE.",
    "LETS THE STRETCH AND THE PLACE WANDER BY THEMSELVES.",
    "HOW LOUD IT IS.",
};

static WavInfo files[MAX_FILES];
static int nfiles, fsel, ftop;           /* fsel/ftop count rows of the list: row 0 is LIVE, then the files */
#define LIVE_PATH "LIVE"
static int in_ok = -1;                   /* is the input open (from main), -1: not told */
static int screen = SC_FILES;
static int row;
static DwParams P = { 15, 12, 20, 0, -6, 0, 0, 1 };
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
        else if (!strcmp(k, "level")) P.level_db = clampi(atoi(v), -40, 0);
        else if (!strcmp(k, "loop")) P.loop = atoi(v) != 0;
        else if (!strcmp(k, "file")) snprintf(cur_path, sizeof(cur_path), "%s", v);
    }
    fclose(f);
}

void ui_save(void)
{
    FILE *f = fopen("state.txt.tmp", "w");
    if (!f) return;
    fprintf(f, "win %d\nstretch %d\nspread %d\npitch %d\ndrift %d\nlevel %d\nloop %d\nfile %s\n",
            P.win, P.stretch_i, P.spread, P.pitch, P.drift, P.level_db, P.loop, cur_path);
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
    dw_set(&P);
}

int ui_screen(void) { return screen; }
int ui_file_count(void) { return nfiles; }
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
    if (row == R_STRETCH) row = R_WINDOW;    /* stretch means nothing live: it is always now */
    screen = SC_PLAY;
    if (in_ok == 0) say(now, "NO INPUT YET: PLUG IN THE USB ADAPTER");
    else say(now, "LISTENING. A FREEZES THE MOMENT");
    dw_play(1);
    ui_save();
}

static void change(int dir, int big)
{
    int s = big ? 5 : 1;
    switch (row) {
    case R_STRETCH: P.stretch_i = clampi(P.stretch_i + dir * (big ? 4 : 1), 0, DW_STRETCH_MAX); break;
    case R_WINDOW: P.win = clampi(P.win + dir, DW_WIN_MIN, DW_WIN_MAX); break;
    case R_SPREAD: P.spread = clampi(P.spread + dir * 5 * (big ? 2 : 1), 0, 100); break;
    case R_PITCH: P.pitch = clampi(P.pitch + dir * (big ? 12 : 1), -24, 24); break;
    case R_DRIFT: P.drift = clampi(P.drift + dir * 5 * (big ? 2 : 1), 0, 100); break;
    case R_LEVEL: P.level_db = clampi(P.level_db + dir * s, -40, 0); break;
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
    push();
    if (is_live()) { say(now, "ROLLED: WINDOW %d, SPREAD %d%%, DRIFT %d%%. L2 TO GO BACK", 1 << P.win, P.spread, P.drift); return; }
    dw_seek(rf());
    say(now, "ROLLED: X%.0f, WINDOW %d, SPREAD %d%%. L2 TO GO BACK", dw_stretch_value(P.stretch_i), 1 << P.win, P.spread);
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
    if (dw_rec_start("stretched", v.live ? "live" : cur_name)) { if (!v.playing) dw_play(1); say(now, "RECORDING WHAT YOU HEAR. START AGAIN TO STOP"); }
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
    case B_UP: if (row > (is_live() ? R_WINDOW : 0)) row--; break;
    case B_DOWN: if (row + 1 < R_COUNT) row++; break;
    case B_LEFT: change(-1, held[B_Y]); break;
    case B_RIGHT: change(1, held[B_Y]); break;
    case B_B: { DwView v; dw_view(&v); dw_play(!v.playing); } break;
    case B_A:
        P.freeze = !P.freeze; push();
        if (is_live()) say(now, P.freeze ? "FROZEN: HOLDING THIS MOMENT. A TO LISTEN AGAIN" : "LISTENING");
        else say(now, P.freeze ? "FROZEN: THE SOUND HOLDS STILL" : "MOVING AGAIN");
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

/* ---------- looks: amber phosphor on rust-black, like FERRIC ---------- */
static inline Col cc(float r, float g, float b) { return col(r * 255.f, g * 255.f, b * 255.f); }
static Col BG, PANEL, DEEP, INK, DIM, FAINT, ACC, HOT, GLOWC;

static void colours(void)
{
    GLOWC = cc(1.f, .52f, .14f);
    BG = cc(.055f, .030f, .022f);
    PANEL = cc(.102f, .054f, .036f);
    DEEP = cc(.030f, .016f, .012f);
    INK = cc(1.f, .70f, .24f);
    DIM = cc(.56f, .37f, .13f);
    FAINT = cc(.22f, .11f, .05f);
    ACC = cc(1.f, .80f, .42f);
    HOT = cc(1.f, .93f, .76f);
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

static void top_bar(const UiEnv *e, const char *title)
{
    dr_blend(0, 0, SCR_W, 20, PANEL, 1.f);
    dr_text(10, 7, "DWELL", 1, INK, 1.f);
    dr_blend(10, 16, 29, 2, ACC, 1.f);
    if (title && *title) {
        char t[64]; upper(t, title, sizeof(t));
        if (strlen(t) > 40) t[40] = 0;
        dr_text(54, 7, t, 1, DIM, 1.f);
    }
    char b[32];
    int rx = SCR_W - 8;
    if (e && e->battery >= 0) {
        snprintf(b, sizeof(b), "%s%d%%", e->charging ? "+" : "", e->battery);
        rx -= dr_text_w(b, 1);
        dr_text(rx, 7, b, 1, e->battery < 15 ? HOT : DIM, 1.f);
        rx -= 12;
    }
    if (e && e->out_label) { rx -= dr_text_w(e->out_label, 1); dr_text(rx, 7, e->out_label, 1, e->out_ok ? DIM : HOT, 1.f); }
}

static void hints(const char *s)
{
    dr_blend(0, SCR_H - 18, SCR_W, 18, PANEL, 1.f);
    dr_text_c(SCR_W / 2, SCR_H - 12, s, 1, DIM, 1.f);
}

static void toast_draw(double now)
{
    float a = clampf((float)(3.0 - (now - toast_t)), 0.f, 1.f);
    if (!toast_txt || a <= 0.f) return;
    int w = dr_text_w(toast_txt, 1) + 24;
    if (w > SCR_W - 8) w = SCR_W - 8;
    dr_round(SCR_W / 2 - w / 2, SCR_H - 44, w, 22, 5, PANEL, .97f * a);
    dr_round_line(SCR_W / 2 - w / 2, SCR_H - 44, w, 22, 5, FAINT, a);
    dr_text_c(SCR_W / 2, SCR_H - 37, toast_txt, 1, INK, a);
}

static void screen_files(double now)
{
    (void)now;
    const int rows = 13, rh = 22, y0 = 30;
    int nrows = nfiles + 1;
    if (fsel < ftop) ftop = fsel;
    if (fsel >= ftop + rows) ftop = fsel - rows + 1;
    for (int i = 0; i < rows && ftop + i < nrows; i++) {
        int y = y0 + i * rh, on = ftop + i == fsel;
        if (on) { dr_round(10, y, SCR_W - 20, rh - 2, 4, PANEL, 1.f); dr_round_line(10, y, SCR_W - 20, rh - 2, 4, ACC, 1.f); }
        if (ftop + i == 0) {   /* LIVE: whatever comes in through the adapter */
            dr_text(20, y + 7, "LIVE INPUT", 1, on ? ACC : INK, 1.f);
            const char *st = in_ok == 0 ? "NO ADAPTER" : "THE SYNTH, AS YOU PLAY";
            dr_text_r(SCR_W - 20, y + 7, st, 1, in_ok == 0 ? HOT : on ? ACC : DIM, in_ok == 0 ? 1.f : .8f);
            if (!strcmp(cur_path, LIVE_PATH)) dr_disc(14.f, (float)y + 10.f, 2.f, ACC, 1.f);
            dr_blend(20, y + rh - 1, SCR_W - 40, 1, FAINT, 1.f);
            continue;
        }
        const WavInfo *w = &files[ftop + i - 1];
        char nm[64], t[24];
        upper(nm, w->name, sizeof(nm));
        if (strlen(nm) > 34) nm[34] = 0;
        fmt_time(w->seconds, t, sizeof(t));
        dr_text(20, y + 7, nm, 1, on ? ACC : INK, 1.f);
        dr_text_r(SCR_W - 20, y + 7, t, 1, on ? ACC : DIM, 1.f);
        dr_text_r(SCR_W - 90, y + 7, w->group, 1, DIM, .6f);
        if (!strcmp(w->path, cur_path)) dr_disc(14.f, (float)y + 10.f, 2.f, ACC, 1.f);
    }
    if (nfiles == 0) {
        dr_text_c(SCR_W / 2, 120, "NO SOUNDS YET", 2, ACC, 1.f);
        dr_text_c(SCR_W / 2, 170, "COPY WAV FILES INTO", 1, DIM, 1.f);
        dr_text_c(SCR_W / 2, 186, "APPS/DWELL/SOUNDS", 1, INK, 1.f);
        dr_text_c(SCR_W / 2, 214, "FERRIC MIXDOWNS SHOW UP HERE BY THEMSELVES", 1, DIM, 1.f);
        dr_text_c(SCR_W / 2, 240, "THEN PRESS SELECT TO LOOK AGAIN", 1, DIM, 1.f);
    }
    if (nrows > rows) {   /* where we are in a long list */
        int h = (rows * rh) * rows / nrows;
        int y = y0 + (rows * rh - h) * ftop / (nrows - rows);
        dr_blend(SCR_W - 6, y, 2, h < 8 ? 8 : h, DIM, 1.f);
    }
}

static void param_value(int r, char *o, int n)
{
    switch (r) {
    case R_STRETCH: { float s = dw_stretch_value(P.stretch_i); if (s < 10.f) snprintf(o, (size_t)n, "X%.1f", s); else snprintf(o, (size_t)n, "X%.0f", s); } break;
    case R_WINDOW: snprintf(o, (size_t)n, "%d (%.2f S)", 1 << P.win, (double)(1 << P.win) / 48000.0); break;
    case R_SPREAD: snprintf(o, (size_t)n, "%d%%", P.spread); break;
    case R_PITCH: snprintf(o, (size_t)n, "%+d ST", P.pitch); break;
    case R_DRIFT: snprintf(o, (size_t)n, "%d%%", P.drift); break;
    case R_LEVEL: snprintf(o, (size_t)n, "%d DB", P.level_db); break;
    }
}

static float param_frac(int r)
{
    switch (r) {
    case R_STRETCH: return (float)P.stretch_i / DW_STRETCH_MAX;
    case R_WINDOW: return (float)(P.win - DW_WIN_MIN) / (DW_WIN_MAX - DW_WIN_MIN);
    case R_SPREAD: return P.spread / 100.f;
    case R_PITCH: return (P.pitch + 24) / 48.f;
    case R_DRIFT: return P.drift / 100.f;
    case R_LEVEL: return (P.level_db + 40) / 40.f;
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
        y += 10; i += len; while (s[i] == ' ') i++;
    }
}

static void screen_play(double now, const UiEnv *env)
{
    (void)env;
    DwView v; dw_view(&v);
    const uint8_t *ov = dw_overview();

    /* the sound, with a bar where it is being read */
    const int wx = 16, wy = 30, ww = DW_OV, wh = 84;
    dr_round(wx - 4, wy - 4, ww + 8, wh + 8, 4, DEEP, 1.f);
    float mid = wy + wh * 0.5f;
    int head = (int)(v.pos * ww);
    for (int x = 0; x < ww; x++) {
        float amp = sqrtf(ov[x] / 255.f) * wh * 0.46f;
        int past = x < head;
        if (amp >= 0.5f) dr_vline(wx + x, (int)(mid - amp), (int)(mid + amp), past ? DIM : INK, past ? .7f : .95f);
    }
    if (!P.loop && !v.live) dr_text(wx + 4, wy + 3, "ONCE", 1, DIM, 1.f);
    dr_vline(wx + head, wy - 2, wy + wh + 2, HOT, 1.f);
    dr_glow((float)(wx + head), mid, 14.f, GLOWC, v.playing ? .5f : .25f);

    char a[24], b[24], c[24], line[96];
    if (v.live) {
        if (in_ok == 0) {
            dr_round(wx + ww / 2 - 150, (int)mid - 14, 300, 28, 5, PANEL, .95f);
            dr_text_c(wx + ww / 2, (int)mid - 4, "NO INPUT: PLUG IN THE USB ADAPTER", 1, HOT, 1.f);
        }
        dr_text(wx, wy + wh + 10, P.freeze ? "FROZEN: NOTHING NEW COMES IN" : "LISTENING: THE LAST 10 SECONDS", 1, P.freeze ? HOT : INK, 1.f);
        /* what comes in */
        int mx = wx + ww - 120;
        dr_text(mx - 22, wy + wh + 10, "IN", 1, DIM, 1.f);
        dr_blend(mx, wy + wh + 10, 120, 5, FAINT, 1.f);
        float idb = v.in_peak > 0.f ? 20.f * log10f(v.in_peak) : -90.f;
        int iw = (int)(clampf((idb + 48.f) / 48.f, 0.f, 1.f) * 120);
        if (iw > 0) dr_blend(mx, wy + wh + 10, iw, 5, idb > -1.f ? HOT : INK, P.freeze ? .35f : 1.f);
        goto settings;
    }
    fmt_time(v.pos * v.seconds, a, sizeof(a));
    fmt_time(v.seconds, b, sizeof(b));
    snprintf(line, sizeof(line), "%s / %s", a, b);
    dr_text(wx, wy + wh + 10, line, 1, INK, 1.f);
    fmt_time(v.out_seconds, c, sizeof(c));
    if (P.loop) snprintf(line, sizeof(line), "THE REST LASTS %s", c);
    else snprintf(line, sizeof(line), "THE REST LASTS %s", c);
    dr_text_r(wx + ww, wy + wh + 10, v.out_seconds < 0 ? "FROZEN" : line, 1, v.out_seconds < 0 ? HOT : DIM, 1.f);

    /* the settings */
settings:;
    const int px = 16, py = 146, pw = 238, rh = 26;
    for (int r = 0; r < R_COUNT; r++) {
        int y = py + r * rh, on = r == row;
        if (v.live && r == R_STRETCH) {   /* live is always now: nothing to stretch */
            dr_round_line(px, y, pw, rh - 3, 4, FAINT, 1.f);
            dr_text(px + 8, y + 9, ROW_NAME[r], 1, FAINT, 1.f);
            dr_text_r(px + pw - 8, y + 9, "LIVE: ALWAYS NOW", 1, FAINT, 1.f);
            continue;
        }
        dr_round(px, y, pw, rh - 3, 4, on ? PANEL : DEEP, 1.f);
        if (on) dr_round_line(px, y, pw, rh - 3, 4, ACC, 1.f);
        dr_text(px + 8, y + 9, ROW_NAME[r], 1, on ? ACC : DIM, 1.f);
        char val[40];
        param_value(r, val, sizeof(val));
        if (r == R_STRETCH && v.stretch > 0.f && P.drift > 0) {
            float s = v.stretch;
            snprintf(val, sizeof(val), s < 10.f ? "X%.1f NOW" : "X%.0f NOW", s);
        }
        dr_text_r(px + pw - 8, y + 9, val, 1, on ? HOT : INK, 1.f);
        dr_blend(px + 8, y + rh - 6, pw - 16, 1, FAINT, 1.f);
        dr_blend(px + 8, y + rh - 6, (int)((pw - 16) * param_frac(r)), 1, on ? ACC : DIM, 1.f);
    }
    if (v.live && row == R_DRIFT) wrap_text(px, py + R_COUNT * rh + 6, pw, "LETS IT REACH BACK INTO THE LAST FEW SECONDS BY ITSELF.", DIM);
    else if (v.live && row == R_WINDOW) wrap_text(px, py + R_COUNT * rh + 6, pw, "BIG: SMOOTH, AND IT FOLLOWS YOU SLOWLY. SMALL: GRAINY, AND IT FOLLOWS QUICKLY.", DIM);
    else wrap_text(px, py + R_COUNT * rh + 6, pw, ROW_HELP[row], DIM);

    /* what it sounds like right now */
    const int sx = 270, sy = 146, sw = 226, sh = R_COUNT * rh - 3;
    dr_round(sx, sy, sw, sh, 4, DEEP, 1.f);
    static float disp[DW_BANDS];
    for (int i = 0; i < DW_BANDS; i++) {
        disp[i] += (v.bands[i] - disp[i]) * (v.bands[i] > disp[i] ? 0.5f : 0.12f);
        float h = disp[i] * (sh - 10);
        int x = sx + 5 + (int)((float)i * (sw - 10) / DW_BANDS);
        if (h >= 1.f) dr_blend(x, sy + sh - 5 - (int)h, 2, (int)h, INK, .9f);
        dr_blend(x, sy + sh - 6, 2, 1, FAINT, 1.f);
    }
    dr_text(sx + 8, sy + 6, "OUT", 1, FAINT, 1.f);
    /* the level */
    dr_blend(sx, sy + sh + 8, sw, 5, FAINT, 1.f);
    float db = v.peak > 0.f ? 20.f * log10f(v.peak) : -90.f;
    int mw = (int)(clampf((db + 48.f) / 48.f, 0.f, 1.f) * sw);
    if (mw > 0) dr_blend(sx, sy + sh + 8, mw, 5, db > -3.f ? HOT : INK, 1.f);

    /* the switches */
    int x = sx;
    const int cy = sy + sh + 22;
    const char *chip[4]; int on[4], nchip = 0, recchip;
    chip[nchip] = v.playing ? "PLAYING" : "STOPPED"; on[nchip++] = v.playing;
    chip[nchip] = "FREEZE"; on[nchip++] = P.freeze;
    if (!v.live) { chip[nchip] = "LOOP"; on[nchip++] = P.loop; }
    char rec[40];
    if (v.rec) { char t[24]; fmt_time(v.rec_seconds, t, sizeof(t)); snprintf(rec, sizeof(rec), "REC %s", t); } else snprintf(rec, sizeof(rec), "REC");
    recchip = nchip; chip[nchip] = rec; on[nchip++] = v.rec;
    for (int i = 0; i < nchip; i++) {
        int w = dr_text_w(chip[i], 1) + 12;
        if (on[i]) { dr_round(x, cy, w, 16, 4, i == recchip ? HOT : ACC, .95f); dr_text(x + 6, cy + 5, chip[i], 1, DEEP, 1.f); }
        else { dr_round_line(x, cy, w, 16, 4, FAINT, 1.f); dr_text(x + 6, cy + 5, chip[i], 1, DIM, 1.f); }
        x += w + 6;
    }
    if (v.gaps) { snprintf(line, sizeof(line), "GAPS %u", v.gaps); dr_text_r(SCR_W - 16, cy + 24, line, 1, FAINT, 1.f); }
    (void)now; (void)cut_note;
}

static void screen_splash_body(void)
{
    dr_text_c(SCR_W / 2, 150, "DWELL", 5, ACC, 1.f);
    dr_bloom(SCR_W / 2 - 100, 140, 200, 60, 4, GLOWC, 1.f);
    dr_text_c(SCR_W / 2, 230, "STAY IN ONE MOMENT FOR AS LONG AS YOU LIKE", 1, DIM, 1.f);
}

void ui_splash(uint32_t *fb)
{
    colours();
    dr_target(fb);
    dr_blend(0, 0, SCR_W, SCR_H, BG, 1.f);
    screen_splash_body();
    dr_scanlines(.82f);
}

void ui_draw(uint32_t *fb, double now, const UiEnv *env)
{
    colours();
    dr_target(fb);
    dr_blend(0, 0, SCR_W, SCR_H, BG, 1.f);
    if (pending_load >= 0) {
        dr_text_c(SCR_W / 2, 170, "LOADING", 2, ACC, 1.f);
        dr_text_c(SCR_W / 2, 200, "ONE MOMENT", 1, DIM, 1.f);
        top_bar(env, NULL);
    } else if (screen == SC_FILES) {
        screen_files(now);
        top_bar(env, "SOUNDS");
        hints("A OPEN   UP/DOWN CHOOSE   L1/R1 PAGE   RIGHT BACK TO IT   SELECT LOOK AGAIN");
    } else {
        screen_play(now, env);
        top_bar(env, cur_name);
        if (is_live()) hints("B PLAY  A FREEZE  START REC  R2 DICE  SELECT LIST");
        else hints("B PLAY  A FREEZE  X LOOP  START REC  L1/R1 SCRUB  R2 DICE  SELECT FILES");
    }
    toast_draw(now);
    dr_scanlines(.82f);
}
