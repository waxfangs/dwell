/* DWELL - the screens and what the buttons do (no SDL in here, so a PC can run it) */
#ifndef DWELL_UI_H
#define DWELL_UI_H
#include <stdint.h>

enum { B_UP, B_DOWN, B_LEFT, B_RIGHT, B_A, B_B, B_X, B_Y,
       B_L1, B_R1, B_L2, B_R2, B_START, B_SELECT, B_MENU, B_COUNT };

typedef struct { int battery, charging; const char *out_label; int out_ok; } UiEnv;

void ui_init(unsigned seed);
void ui_press(int b, double now);
void ui_release(int b, double now);
/* Once per frame. Returns 1 when it is time to quit. */
int  ui_tick(double now);
void ui_draw(uint32_t *fb, double now, const UiEnv *env);
void ui_save(void);                 /* settings, on the way out */
void ui_splash(uint32_t *fb);
/* for tests */
int  ui_screen(void);
int  ui_file_count(void);
/* main: is the input (the USB adapter) open right now */
void ui_input(int ok);
/* the volume buttons: +1 / -1. adapter: the output is the USB adapter */
void ui_volume(int dir, int adapter, double now);

#endif
