/* DWELL - Paulstretch for the TrimUI Brick Pro.
 * Pick a sound, and let it dwell: the same moment, stretched into a drone. */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <signal.h>
#include <time.h>
#include "audio.h"
#include "dsp.h"
#include "engine.h"
#include "ui.h"
#include "draw.h"
#include "battery.h"
#include "log.h"
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <linux/input.h>
#endif

#define VERSION "0.2.0"

static volatile int running = 1;
static void on_signal(int s) { (void)s; running = 0; }

/* ---------- settings (controls.cfg) ---------- */
static AudioConfig acfg = { 48000, 512, "auto", "auto" };
static char audio_driver[32] = "auto";
static int nintendo_labels = 1;
static int raw_btn[B_COUNT] = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, -1, -1, 7, 6, 8 };
static int raw_l2_axis = 2, raw_r2_axis = 5;

static void trim_ws(char *s)
{
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
}

static void load_config(void)
{
    FILE *f = fopen("controls.cfg", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        trim_ws(k); while (*v == ' ') v++; trim_ws(v);
        if (!strcmp(k, "buffer")) acfg.frames = atoi(v);
        else if (!strcmp(k, "sample_rate")) acfg.rate = atoi(v);
        else if (!strcmp(k, "live_input")) snprintf(acfg.in_dev, sizeof(acfg.in_dev), "%s", v);
        else if (!strcmp(k, "output_device")) snprintf(acfg.out_dev, sizeof(acfg.out_dev), "%s", v);
        else if (!strcmp(k, "audio_driver")) snprintf(audio_driver, sizeof(audio_driver), "%s", v);
        else if (!strcmp(k, "labels")) nintendo_labels = strcmp(v, "xbox") != 0;
        else if (!strcmp(k, "raw_l2_axis")) raw_l2_axis = atoi(v);
        else if (!strcmp(k, "raw_r2_axis")) raw_r2_axis = atoi(v);
        else {
            static const char *RN[B_COUNT] = { "raw_up", "raw_down", "raw_left", "raw_right", "raw_a", "raw_b", "raw_x", "raw_y",
                                               "raw_l1", "raw_r1", "raw_l2", "raw_r2", "raw_start", "raw_select", "raw_menu" };
            for (int b = 0; b < B_COUNT; b++) if (!strcmp(k, RN[b])) raw_btn[b] = atoi(v);
        }
    }
    fclose(f);
}

static double clock_now(void)
{
    static Uint64 p0;
    if (!p0) p0 = SDL_GetPerformanceCounter();
    return (double)(SDL_GetPerformanceCounter() - p0) / (double)SDL_GetPerformanceFrequency();
}

/* ---------- the volume buttons ----------
 * The firmware turns its own volume with them, which only reaches the Brick's
 * speaker. With the USB adapter, DWELL turns its VOLUME instead. They are read
 * straight from the kernel (without taking them away from the firmware). */
#define MAX_VOLDEV 4
static int voldev[MAX_VOLDEV], nvoldev;
static void vol_open(void)
{
#ifdef __linux__
    DIR *d = opendir("/dev/input");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && nvoldev < MAX_VOLDEV) {
        if (strncmp(de->d_name, "event", 5)) continue;
        char p[64]; snprintf(p, sizeof(p), "/dev/input/%s", de->d_name);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        unsigned long bits[KEY_MAX / (8 * sizeof(long)) + 1];
        memset(bits, 0, sizeof(bits));
        int has = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) >= 0 &&
                  (bits[KEY_VOLUMEUP / (8 * sizeof(long))] >> (KEY_VOLUMEUP % (8 * sizeof(long))) & 1);
        if (has) { voldev[nvoldev++] = fd; nlog("volume buttons: %s", p); } else close(fd);
    }
    closedir(d);
#endif
}
/* +1 up, -1 down for each press (and each repeat while held), 0 when nothing */
static int vol_read(void)
{
    int dir = 0;
#ifdef __linux__
    struct input_event ev[16];
    for (int i = 0; i < nvoldev; i++) {
        ssize_t n;
        while ((n = read(voldev[i], ev, sizeof(ev))) > 0)
            for (int k = 0; k < (int)(n / sizeof(ev[0])); k++)
                if (ev[k].type == EV_KEY && ev[k].value >= 1) {
                    if (ev[k].code == KEY_VOLUMEUP) dir++;
                    else if (ev[k].code == KEY_VOLUMEDOWN) dir--;
                }
    }
#endif
    return dir;
}

/* ---------- the pad: SDL's mapping, a learned pad.cfg (from another app), or raw buttons ---------- */
enum { SRC_NONE, SRC_BTN, SRC_HAT, SRC_AXIS };
typedef struct { int type, idx, val, base; } Src;
enum { P_LX = B_COUNT, P_LY, P_RX, P_RY, P_R3, P_L3, P_COUNT };
static const char *PNAME[P_COUNT] = { "up","down","left","right","a","b","x","y","l1","r1","l2","r2",
                                      "start","select","menu","lx","ly","rx","ry","r3","l3" };
static Src pmap[P_COUNT];
static int pad_learned;
static int held[B_COUNT];

static void press(int b) { if (b >= 0 && b < B_COUNT) { held[b] = 1; ui_press(b, clock_now()); } }
static void release(int b) { if (b >= 0 && b < B_COUNT) { held[b] = 0; ui_release(b, clock_now()); } }

static void load_pad(void)
{
    FILE *f = fopen("pad.cfg", "r");
    if (!f) return;
    char line[128];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        char name[16], type[8];
        int idx, val, base = 0;
        if (line[0] == '#' || sscanf(line, "%15s %7s %d %d %d", name, type, &idx, &val, &base) < 4) continue;
        for (int p = 0; p < P_COUNT; p++) {
            if (strcmp(name, PNAME[p])) continue;
            pmap[p].type = !strcmp(type, "btn") ? SRC_BTN : !strcmp(type, "hat") ? SRC_HAT : !strcmp(type, "axis") ? SRC_AXIS : SRC_NONE;
            pmap[p].idx = idx; pmap[p].val = val; pmap[p].base = base;
            n++;
        }
    }
    fclose(f);
    pad_learned = n > 0;
    nlog("pad.cfg: %d controls", n);
}

static int swap_label(int b)
{
    if (!nintendo_labels) return b;
    switch (b) { case B_A: return B_B; case B_B: return B_A; case B_X: return B_Y; case B_Y: return B_X; }
    return b;
}
static int pad_btn(int sdl_b)
{
    switch (sdl_b) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return B_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return B_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return B_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return B_RIGHT;
    case SDL_CONTROLLER_BUTTON_A: return swap_label(B_A);
    case SDL_CONTROLLER_BUTTON_B: return swap_label(B_B);
    case SDL_CONTROLLER_BUTTON_X: return swap_label(B_X);
    case SDL_CONTROLLER_BUTTON_Y: return swap_label(B_Y);
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return B_L1;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return B_R1;
    case SDL_CONTROLLER_BUTTON_START: return B_START;
    case SDL_CONTROLLER_BUTTON_BACK: return B_SELECT;
    case SDL_CONTROLLER_BUTTON_GUIDE: return B_MENU;
    }
    return -1;
}
static void trigger(int b, int value)
{
    if (value > 16000 && !held[b]) press(b);
    else if (value < 8000 && held[b]) release(b);
}
static void pad_raw_event(const SDL_Event *e)
{
    for (int p = 0; p < B_COUNT; p++) {
        const Src *m = &pmap[p];
        if (e->type == SDL_JOYBUTTONDOWN || e->type == SDL_JOYBUTTONUP) {
            if (m->type != SRC_BTN || m->idx != e->jbutton.button) continue;
            if (e->type == SDL_JOYBUTTONDOWN) press(p); else release(p);
        } else if (e->type == SDL_JOYHATMOTION) {
            if (m->type != SRC_HAT || m->idx != e->jhat.hat) continue;
            int on = (e->jhat.value & m->val) != 0;
            if (on && !held[p]) press(p);
            else if (!on && held[p]) release(p);
        } else if (e->type == SDL_JOYAXISMOTION) {
            if (m->type != SRC_AXIS || m->idx != e->jaxis.axis) continue;
            float v = (float)(e->jaxis.value - m->base) * (float)m->val / 32767.f;
            if (v > 0.5f && !held[p]) press(p);
            else if (v < 0.25f && held[p]) release(p);
        }
    }
}
static void raw_fallback_event(const SDL_Event *e)
{
    if (e->type == SDL_JOYBUTTONDOWN || e->type == SDL_JOYBUTTONUP) {
        for (int b = 0; b < B_COUNT; b++) if (raw_btn[b] == e->jbutton.button) {
            if (e->type == SDL_JOYBUTTONDOWN) press(b); else release(b);
        }
    } else if (e->type == SDL_JOYHATMOTION) {
        static const int HB[4] = { B_UP, B_RIGHT, B_DOWN, B_LEFT };
        static const int HM[4] = { SDL_HAT_UP, SDL_HAT_RIGHT, SDL_HAT_DOWN, SDL_HAT_LEFT };
        for (int k = 0; k < 4; k++) {
            int on = (e->jhat.value & HM[k]) != 0;
            if (on && !held[HB[k]]) press(HB[k]);
            else if (!on && held[HB[k]]) release(HB[k]);
        }
    } else if (e->type == SDL_JOYAXISMOTION) {
        if (e->jaxis.axis == raw_l2_axis) trigger(B_L2, e->jaxis.value);
        if (e->jaxis.axis == raw_r2_axis) trigger(B_R2, e->jaxis.value);
    }
}

/* ---------- the screen ---------- */
static SDL_Renderer *g_ren;
static SDL_Texture *g_tex;
static uint32_t *g_fb;

static void present(void)
{
    SDL_UpdateTexture(g_tex, NULL, g_fb, SCR_W * 4);
    int w, h; SDL_GetRendererOutputSize(g_ren, &w, &h);
    SDL_Rect dst;
    if (w * 3 > h * 4) { dst.h = h; dst.w = h * 4 / 3; } else { dst.w = w; dst.h = w * 3 / 4; }
    dst.x = (w - dst.w) / 2; dst.y = (h - dst.h) / 2;
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    SDL_RenderCopy(g_ren, g_tex, NULL, &dst);
    SDL_RenderPresent(g_ren);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    setvbuf(stdout, NULL, _IOLBF, 0);
    nlog_open("dwell-log.txt");
    nlog("DWELL %s", VERSION);
    load_config();
    if (strcmp(audio_driver, "auto") != 0) setenv("SDL_AUDIODRIVER", audio_driver, 1);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
        nlog("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    clock_now();
    SDL_Window *win = SDL_CreateWindow("DWELL", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1024, 768, SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (!win) win = SDL_CreateWindow("DWELL", 0, 0, 1024, 768, 0);
    if (!win) { nlog("window failed: %s", SDL_GetError()); return 1; }
    SDL_ShowCursor(SDL_DISABLE);
    g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_ren) g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!g_ren) { nlog("renderer failed: %s", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    g_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, SCR_W, SCR_H);
    g_fb = malloc(SCR_W * SCR_H * 4);
    if (!g_tex || !g_fb) { nlog("screen buffer failed"); return 1; }
    ui_splash(g_fb);
    present();

    load_pad();
    SDL_GameController *pad = NULL;
    SDL_Joystick *joy = NULL;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!pad_learned && SDL_IsGameController(i)) { pad = SDL_GameControllerOpen(i); if (pad) break; }
        if (!joy) joy = SDL_JoystickOpen(i);
    }
    nlog("pad: %s", pad ? "SDL mapping" : pad_learned ? "pad.cfg" : joy ? "raw buttons from controls.cfg" : "none found");

    if (!dw_init(acfg.rate)) { nlog("could not start the stretcher"); return 1; }
    ui_init((unsigned)time(NULL));
    audio_start(&acfg);
    SDL_Delay(300);

    int bat = -1, chg = 0;
    double next_bat = 0;
    int on_adapter = 0;
    vol_open();
    while (running) {
        double now = clock_now();
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_QUIT: running = 0; break;
            case SDL_KEYDOWN:   /* in case the volume buttons arrive this way instead */
                if (!nvoldev && e.key.keysym.sym == SDLK_VOLUMEUP) ui_volume(1, on_adapter, now);
                else if (!nvoldev && e.key.keysym.sym == SDLK_VOLUMEDOWN) ui_volume(-1, on_adapter, now);
                break;
            case SDL_CONTROLLERBUTTONDOWN: { int b = pad_btn(e.cbutton.button); if (b >= 0) press(b); } break;
            case SDL_CONTROLLERBUTTONUP: { int b = pad_btn(e.cbutton.button); if (b >= 0) release(b); } break;
            case SDL_CONTROLLERAXISMOTION:
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) trigger(B_L2, e.caxis.value);
                else if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) trigger(B_R2, e.caxis.value);
                break;
            case SDL_JOYBUTTONDOWN: case SDL_JOYBUTTONUP: case SDL_JOYHATMOTION: case SDL_JOYAXISMOTION:
                if (pad) break;
                if (pad_learned) pad_raw_event(&e); else raw_fallback_event(&e);
                break;
            case SDL_JOYDEVICEADDED: if (!pad && !joy) joy = SDL_JoystickOpen(e.jdevice.which); break;
            case SDL_AUDIODEVICEADDED: audio_device_event(1, e.adevice.iscapture, e.adevice.which); break;
            case SDL_AUDIODEVICEREMOVED: audio_device_event(0, e.adevice.iscapture, e.adevice.which); break;
            }
        }
        { int v = vol_read(); if (v) ui_volume(v, on_adapter, now); }
        if (ui_tick(now)) running = 0;
        audio_poll(now);
        AudioStatus as;
        audio_status(&as);
        if (now >= next_bat) { battery_read(&bat, &chg); next_bat = now + 30.0; }
        ui_input(as.in_ok);
        on_adapter = as.out_ok && !strcmp(as.out_label, "ADAPTER");
        UiEnv env = { bat, chg, as.out_ok ? as.out_label : "NO OUTPUT", as.out_ok };
        ui_draw(g_fb, now, &env);
        present();
    }

    nlog("leaving");
    ui_save();
    dw_play(0);
    engine_duck(1);
    SDL_Delay(120);
    audio_stop();
    dw_quit();
    if (pad) SDL_GameControllerClose(pad);
    if (joy) SDL_JoystickClose(joy);
    SDL_Quit();
    nlog_close();
    return 0;
}
