/* Start animations. load.c copies the program to RAM and shows one of these meanwhile. It does all that they have in
 * common: the time, the fade, the end. An animation only draws. boot/README.md tells creators how to bring their own.
 *
 * A new one is a file here with an `Animation` in it, and a line in animation_for(). DriftOS, AGPL-3.0-only. */
#ifndef ANIMATION_H
#define ANIMATION_H

#include "../boot.h"

typedef struct
{
    double age;       /* seconds since the animation began */
    double ready;     /* its age when the program had its first picture, -1 until then */
    int permille;     /* of the program's bytes that have arrived */
    const char* text; /* "Loading", then "Starting" */
} Moment;

typedef struct
{
    int (*open)(const Program* p);     /* other than 0: it cannot play, and the icon does */
    void (*draw)(const Moment* m);     /* a picture on the screen: screen_present(), or screen_draw() and screen_show() */
    int (*opacity)(const Moment* m);   /* 255..0 over the program's first picture, 0 ends it. NULL: a quarter second's fade */
    void (*close)(void);
} Animation;

extern const Animation icon_animation; /* the program's icon and a loading bar: what every program has by default */
extern const Animation gif_animation;  /* animation.gif in the program's folder, over the same bar */
extern const Animation still_animation; /* splash= in app.ini, or splash.bmp or splash.png beside it: a picture, over the bar */
extern const Animation vhs_animation;  /* animation=vhs in app.ini: DriftOS's */
/* in load.c */
const Animation* animation_for(const Program* p);
const Animation* animation_open(const Program* p); /* the same, open. One that cannot play is replaced by the icon */
void program_of_choice(Program* p);                /* from the choice file's variables, in the environment */

/* icon.c, for the others too */
void draw_bar(int y, int permille, const char* text);
void draw_start(const Program* p, Picture* icon, int permille, const char* text, const char* hint);
#endif
