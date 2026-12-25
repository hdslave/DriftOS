/* The default start animation: the program's icon and name over a loading bar. DriftOS, AGPL-3.0-only. */
#include "animation.h"

static const Program* program;
static Picture* icon;
static int drawn;

/* The bar shows bytes that have arrived. What a program does before its first picture cannot be measured, so the bar
 * then stays full and says "Starting". */
void draw_bar(int y, int permille, const char* text)
{
    draw_box(240, y, 320, 8, 4, 0xc02a2e36);
    draw_box(240, y, 8 + 312 * (permille > 1000 ? 1000 : permille) / 1000, 8, 4, 0xffe6e8ec);
    draw_text(FONT_SMALL, text, SCREEN_W / 2, y + 34, 700, 1, 0x8b9099);
}

/* `permille` below 0: no bar. `hint`: a line at the bottom. */
void draw_start(const Program* p, Picture* picture, int permille, const char* text, const char* hint)
{
    draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
    draw_icon(p, picture, (SCREEN_W - 144) / 2, 116, 144);
    draw_text(FONT_TITLE, p->name, SCREEN_W / 2, 312, 700, 1, 0xe6e8ec);
    if (permille >= 0)
        draw_bar(356, permille, text);
    if (hint)
        draw_text(FONT_SMALL, hint, SCREEN_W / 2, 456, 760, 1, 0x8b9099);
}

static int open_icon(const Program* p)
{
    program = p, icon = program_icon(p), drawn = -1;
    return 0;
}

static void draw(const Moment* m)
{
    const int look = m->permille * 2 + (*m->text == 'S'); /* most of the time nothing has changed */
    if (look == drawn)
        return;
    drawn = look;
    draw_start(program, icon, m->permille, m->text, NULL);
    screen_present();
}

static void close_icon(void)
{
    picture_free(icon), icon = NULL;
}

const Animation icon_animation = {open_icon, draw, NULL, close_icon};
