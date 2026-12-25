// Thumbnail decoder: opens one local video and returns small BGRA frames.
#pragma once
#include <stdint.h>

typedef struct { int w, h; double time; uint32_t px[]; } Thumb; // free() when done
typedef struct Decoder Decoder;
typedef int (*AbortFn)(void *); // return nonzero to give up early

// path is UTF-8. Thumbnails fit inside box_w x box_h, keeping display aspect.
Decoder *dec_open(const char *path, int box_w, int box_h, AbortFn abort_fn, void *ctx);
void dec_close(Decoder *);
double dec_duration(const Decoder *);

// Nearest keyframe at or before t. Fast: decodes a single frame.
Thumb *dec_keyframe(Decoder *, double t);
// The frame at t itself. Decodes forward from the keyframe, so it is slower.
// Gives up after budget seconds and returns the closest frame reached.
// Returns NULL if aborted, or if the keyframe already is the right frame.
Thumb *dec_exact(Decoder *, double t, double budget);
