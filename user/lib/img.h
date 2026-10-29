/*
 * Image decoders for the browser: PNG (all colour types and depths, interlaced too), baseline JPEG
 * (grey / YCbCr, any common subsampling, restart markers) and GIF (first frame). Integer math only.
 * Pixels are 0xAARRGGBB, not premultiplied.
 */
#ifndef IMG_H
#define IMG_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct IMG {
    int       w, h;
    uint32_t *px;                       /* w * h, malloc'ed; release with img_free */
} IMG;

#define IMG_MAX_PIXELS (3u << 20)       /* decoded images larger than this are refused */

/* Detects the format from the data and decodes it. Returns false (and leaves *out empty) on any error. */
bool img_decode(const uint8_t *data, size_t n, IMG *out);
void img_free(IMG *img);

/* Box-filter downscale to w x h (w, h <= source size); returns a new image or a copy when nothing changes. */
bool img_scale_down(const IMG *src, int w, int h, IMG *out);

const char *img_error(void);

#endif
