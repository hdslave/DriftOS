/* DriftOS's start animation: the menu goes to static in stages, only after the program's first picture, the static keeps
 * moving, and the fade starts only once the menu's picture is fully lost. */
#include "../src/animation/vhs.c"

#include <stdio.h>

static uint8_t menu;
int screen_capture(uint8_t* rgba)
{
    memset(rgba, menu, TAPE_W * TAPE_H * 4);
    return 0;
}
uint16_t* screen_draw(int* stride)
{
    return *stride = TAPE_W, NULL;
}
void screen_show(void) {}

static int bad;
#define CHECK(what) ((what) ? 0 : (bad++, printf("FAILED line %d: %s\n", __LINE__, #what)))

static uint16_t first[TAPE_H][TAPE_W], second[TAPE_H][TAPE_W];
static Tape *black, *white;

static int equal_lines(double age, double ready) /* those that show nothing of the menu any more */
{
    int count = 0;
    play(black, age, ready, first[0], TAPE_W), play(white, age, ready, second[0], TAPE_W);
    for (int y = 0; y < TAPE_H; y++)
        count += ! memcmp(first[y], second[y], sizeof first[y]);
    return count;
}

static int opacity_at(double age, double ready)
{
    const Moment m = {age, ready, 1000, ""};
    return vhs_animation.opacity(&m);
}

int main(void)
{
    vhs_animation.open(NULL), black = tape;
    menu = 240, vhs_animation.open(NULL), white = tape;
    CHECK(equal_lines(0, -1) == 0);
    CHECK(equal_lines(18, -1) == 0);
    CHECK(equal_lines(0.89, 0.02) == 0);
    CHECK(equal_lines(18, 18) == 0);
    const int halfway = equal_lines(18.16, 18);
    CHECK(halfway > 15 && halfway < TAPE_H - 15);
    CHECK(equal_lines(18.31, 18) == TAPE_H);
    play(white, 18.37, 18, second[0], TAPE_W);
    int changed = 0;
    for (int i = 0; i < TAPE_W * TAPE_H; i++)
        changed += first[i / TAPE_W][i % TAPE_W] != second[i / TAPE_W][i % TAPE_W];
    CHECK(changed > TAPE_W * TAPE_H * 85 / 100);

    CHECK(opacity_at(60, -1) == 255);
    CHECK(opacity_at(1.299, 0.02) == 255);
    CHECK(opacity_at(1.57, 0.02) >= 127 && opacity_at(1.57, 0.02) <= 128);
    CHECK(opacity_at(4, 4) == 255);
    CHECK(opacity_at(4.39, 4) == 255);
    int last = 255;
    for (int field = 1; field <= 60; field++)
    {
        const int now = opacity_at(4 + field / 60.0, 4);
        CHECK(now <= last);
        last = now;
    }
    CHECK(last == 0);
    vhs_animation.close(), free(black);
    if (! bad)
        puts("PASS the VHS animation loses the menu after the first picture, then fades");
    return bad != 0;
}
