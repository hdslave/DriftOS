/* The VHS launch transition (README.md beside it): a launcher records its menu once, then draws analog tracking
 * noise over it while freesp16 starts, and fades the static away over the app's first live frame. Plain C with the
 * math library, no file or display I/O, so any launcher can compile it. */
#ifndef LAUNCH_TRANSITION_VHS_H
#define LAUNCH_TRANSITION_VHS_H

#include <stdint.h>

enum
{
    TAPE_W = 800,
    TAPE_H = 480,
    SNOW_PERIOD = 8192
};

typedef struct
{
    double start;
    uint16_t snow[3][SNOW_PERIOD + TAPE_W];
    /* The low-bandwidth chroma trail is baked once. Under RF loss only luma survives. */
    uint16_t colour[3][TAPE_H][TAPE_W], luma[TAPE_H][TAPE_W];
} Tape;

#ifdef __cplusplus
extern "C"
{
#endif
    /* Record one 800x480 RGBA8 frame with the bottom scanline first. */
    void tape_record(Tape* t, const uint8_t* rgba);
    /* Negative ready_age keeps tracking over the captured menu. */
#define TAPE_HAS_READY_FRAME 1
    void tape_frame_with_ready(const Tape* t, double age, double ready_age, uint16_t* pixels, int stride);
    void tape_frame(const Tape* t, double age, uint16_t* pixels, int stride);
    int tape_opacity(double age, double ready_age); /* RGB plane alpha, 255 while waiting, 0 when clear */
#ifdef __cplusplus
}
#endif
#endif
