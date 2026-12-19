/* DWELL - the two calls the sound output makes into the stretcher (audio.c is shared with FERRIC) */
#ifndef DWELL_ENGINE_H
#define DWELL_ENGINE_H
void engine_process(float *l, float *r, int frames);   /* audio thread: fill with what to play */
void engine_duck(int on);                              /* fade out before the output is switched */
#endif
