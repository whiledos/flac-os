/*
 * vimg - PNG and JPEG content handlers for NetSurf that decode with the FlacOS image library (user/lib/img.c)
 * instead of libpng and libjpeg. They stand in for nspng_init and nsjpeg_init; GIF and BMP use NetSurf's own
 * libnsgif and libnsbmp. NetSurf headers only (img.h has no names that clash).
 */

#include <stdbool.h>
#include <stdlib.h>

#include "utils/utils.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "netsurf/bitmap.h"
#include "content/llcache.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "content/content_factory.h"
#include "desktop/gui_internal.h"
#include "desktop/bitmap.h"

#include "image/image_cache.h"
#include "image/png.h"
#include "image/jpeg.h"

#include "img.h"

static nserror vimg_create(const content_handler *handler, lwc_string *imime_type, const struct http_parameter *params,
                           llcache_handle *llcache, const char *fallback_charset, bool quirks, struct content **c)
{
    struct content *img = calloc(1, sizeof(struct content));
    if (img == NULL)
        return NSERROR_NOMEM;
    nserror error = content__init(img, handler, imime_type, params, llcache, fallback_charset, quirks);
    if (error != NSERROR_OK) {
        free(img);
        return error;
    }
    *c = img;
    return NSERROR_OK;
}

/* Decoded on demand by the image cache: our pixels are 0xAARRGGBB, the bitmap wants R, G, B, A bytes. */
static struct bitmap *vimg_cache_convert(struct content *c)
{
    size_t n;
    const uint8_t *data = content__get_source_data(c, &n);
    if (data == NULL || n < 8)
        return NULL;

    IMG im;
    if (!img_decode(data, n, &im))
        return NULL;

    bool opaque = true;
    for (size_t i = 0, total = (size_t)im.w * (size_t)im.h; i < total; i++) {
        if ((im.px[i] >> 24) != 0xFF) {
            opaque = false;
            break;
        }
    }

    struct bitmap *bm = guit->bitmap->create(im.w, im.h, opaque ? BITMAP_OPAQUE : BITMAP_NONE);
    uint8_t *dst = bm ? guit->bitmap->get_buffer(bm) : NULL;
    if (dst == NULL) {
        if (bm)
            guit->bitmap->destroy(bm);
        img_free(&im);
        return NULL;
    }
    size_t stride = guit->bitmap->get_rowstride(bm);
    for (int y = 0; y < im.h; y++) {
        const uint32_t *s = im.px + (size_t)y * im.w;
        uint8_t *d = dst + y * stride;
        for (int x = 0; x < im.w; x++, d += 4) {
            uint32_t p = s[x];
            d[0] = (p >> 16) & 0xFF;
            d[1] = (p >> 8) & 0xFF;
            d[2] = p & 0xFF;
            d[3] = p >> 24;
        }
    }
    guit->bitmap->modified(bm);
    img_free(&im);
    return bm;
}

/* The size is read from the headers by a trial decode; the pixels stay in the image cache. */
static bool vimg_convert(struct content *c)
{
    size_t n;
    const uint8_t *data = content__get_source_data(c, &n);
    IMG im;
    if (data == NULL || !img_decode(data, n, &im)) {
        union content_msg_data msg;
        msg.errordata.errorcode = NSERROR_UNKNOWN;
        msg.errordata.errormsg = img_error();
        content_broadcast(c, CONTENT_MSG_ERROR, &msg);
        return false;
    }
    c->width = im.w;
    c->height = im.h;
    c->size = (size_t)im.w * (size_t)im.h * 4;
    img_free(&im);

    image_cache_add(c, NULL, vimg_cache_convert);

    char *title = messages_get_buff("PNGTitle", nsurl_access_leaf(llcache_handle_get_url(c->llcache)), c->width, c->height);
    if (title != NULL) {
        content__set_title(c, title);
        free(title);
    }
    content_set_ready(c);
    content_set_done(c);
    content_set_status(c, "");
    return true;
}

static nserror vimg_clone(const struct content *old, struct content **newc)
{
    struct content *c = calloc(1, sizeof(struct content));
    if (c == NULL)
        return NSERROR_NOMEM;
    nserror error = content__clone(old, c);
    if (error != NSERROR_OK) {
        content_destroy(c);
        return error;
    }
    if ((old->status == CONTENT_STATUS_READY || old->status == CONTENT_STATUS_DONE) && !vimg_convert(c)) {
        content_destroy(c);
        return NSERROR_CLONE_FAILED;
    }
    *newc = c;
    return NSERROR_OK;
}

static const content_handler vimg_handler = {
    .create = vimg_create,
    .data_complete = vimg_convert,
    .destroy = image_cache_destroy,
    .redraw = image_cache_redraw,
    .clone = vimg_clone,
    .get_internal = image_cache_get_internal,
    .type = image_cache_content_type,
    .is_opaque = image_cache_is_opaque,
    .no_share = false,
};

static const char *vimg_png_types[] = { "image/png", "image/x-png" };
static const char *vimg_jpeg_types[] = { "image/jpeg", "image/jpg", "image/pjpeg" };

nserror nspng_init(void)
{
    for (uint32_t i = 0; i < NOF_ELEMENTS(vimg_png_types); i++) {
        nserror e = content_factory_register_handler(vimg_png_types[i], &vimg_handler);
        if (e != NSERROR_OK)
            return e;
    }
    return NSERROR_OK;
}

nserror nsjpeg_init(void)
{
    for (uint32_t i = 0; i < NOF_ELEMENTS(vimg_jpeg_types); i++) {
        nserror e = content_factory_register_handler(vimg_jpeg_types[i], &vimg_handler);
        if (e != NSERROR_OK)
            return e;
    }
    return NSERROR_OK;
}
