#include "zmbv_dec.h"

#include <string.h>

#define ZMBV_KEYFRAME 1
#define ZMBV_DELTAPAL 2
#define ZMBV_FMT_15BPP 5
#define ZMBV_FMT_16BPP 6

size_t zmbv_buf_size(uint16_t width, uint16_t height, uint8_t min_block)
{
    const size_t bx = (width + min_block - 1u) / min_block;
    const size_t by = (height + min_block - 1u) / min_block;
    return ((bx * by * 2u + 3u) & ~(size_t)3u) + (size_t)width * height * 2u;
}

void zmbv_dec_init(zmbv_dec_t *d, uint16_t width, uint16_t height,
                   uint8_t *window, uint8_t *buf, size_t buf_size)
{
    memset(d, 0, sizeof(*d));
    d->width = width;
    d->height = height;
    d->window = window;
    d->buf = buf;
    d->buf_size = buf_size;
}

/* Inflate one packet's part of the stream into out[0 .. cap). tinfl writes
 * into the circular 32 KiB window, from which the bytes are copied out, the
 * way zlib keeps its own window. Returns the byte count, or -1. */
static long inflate_packet(zmbv_dec_t *d, const uint8_t *src, size_t len,
                           uint8_t *out, size_t cap)
{
    size_t total = 0;
    for (;;) {
        size_t in = len;
        size_t room = ZMBV_WINDOW - d->window_pos;
        const tinfl_status st = tinfl_decompress(
            &d->inflate, src, &in, d->window, d->window + d->window_pos, &room,
            TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_HAS_MORE_INPUT);
        if (room > cap - total) {
            return -1;
        }
        memcpy(out + total, d->window + d->window_pos, room);
        total += room;
        d->window_pos = (uint32_t)((d->window_pos + room) & (ZMBV_WINDOW - 1u));
        src += in;
        len -= in;
        if (st < 0) {
            return -1;
        }
        if (st == TINFL_STATUS_HAS_MORE_OUTPUT) {
            continue;
        }
        /* NEEDS_MORE_INPUT: everything the sync flush ended is out. */
        if (len == 0 || st == TINFL_STATUS_DONE || (in == 0 && room == 0)) {
            break;
        }
    }
    return (long)total;
}

static long packet_bytes(zmbv_dec_t *d, const uint8_t *src, size_t len, uint8_t *out, size_t cap)
{
    if (d->comp == 0) {
        if (len > cap) {
            return -1;
        }
        memcpy(out, src, len);
        return (long)len;
    }
    return inflate_packet(d, src, len, out, cap);
}

int zmbv_decode(zmbv_dec_t *d, const uint8_t *pkt, size_t len,
                const uint8_t *prev, uint8_t *dst, uint8_t *changed, int *keyframe)
{
    if (len < 1) {
        return -1;
    }
    const uint8_t flags = pkt[0];
    ++pkt;
    --len;
    const size_t frame_bytes = (size_t)d->width * d->height * 2u;
    *keyframe = flags & ZMBV_KEYFRAME;

    if (flags & ZMBV_KEYFRAME) {
        if (len < 6) {
            return -1;
        }
        const uint8_t hi = pkt[0], lo = pkt[1], comp = pkt[2], fmt = pkt[3];
        d->bw = pkt[4];
        d->bh = pkt[5];
        pkt += 6;
        len -= 6;
        if (hi != 0 || lo != 1 || comp > 1 || d->bw == 0 || d->bh == 0 ||
                (fmt != ZMBV_FMT_15BPP && fmt != ZMBV_FMT_16BPP)) {
            return -2;
        }
        d->comp = comp;
        d->bx = (uint16_t)((d->width + d->bw - 1u) / d->bw);
        d->by = (uint16_t)((d->height + d->bh - 1u) / d->bh);
        if (((((size_t)d->bx * d->by * 2u + 3u) & ~(size_t)3u) + frame_bytes) > d->buf_size) {
            return -2;
        }
        tinfl_init(&d->inflate);
        d->window_pos = 0;
        /* Whole frame, straight into dst. */
        if (packet_bytes(d, pkt, len, dst, frame_bytes) != (long)frame_bytes) {
            return -1;
        }
        d->keyed = 1;
        if (changed != NULL) {
            memset(changed, 1, zmbv_blocks(d));
        }
        return 0;
    }
    if (!d->keyed || prev == NULL || (flags & ZMBV_DELTAPAL)) {
        return -1;
    }

    const long got = packet_bytes(d, pkt, len, d->buf, d->buf_size);
    const size_t vec_bytes = ((size_t)d->bx * d->by * 2u + 3u) & ~(size_t)3u;
    if (got < (long)vec_bytes) {
        return -1;
    }
    const int8_t *mv = (const int8_t *)d->buf;
    const uint8_t *xr = d->buf + vec_bytes;
    const uint8_t *xr_end = d->buf + got;
    const int w = d->width, h = d->height;
    const size_t stride = (size_t)w * 2u;
    uint32_t block = 0;

    for (int y = 0; y < h; y += d->bh) {
        const int bh2 = h - y > d->bh ? d->bh : h - y;
        for (int x = 0; x < w; x += d->bw, ++block) {
            const int bw2 = w - x > d->bw ? d->bw : w - x;
            const int xor_flag = mv[2 * block] & 1;
            const int dx = mv[2 * block] >> 1;
            const int dy = mv[2 * block + 1] >> 1;
            uint8_t *out = dst + (size_t)y * stride + (size_t)x * 2u;

            /* Prediction: the previous frame moved by (dx, dy); pixels from
             * outside the frame are zero. */
            const int mx = x + dx, my = y + dy;
            for (int j = 0; j < bh2; ++j) {
                uint8_t *o = out + (size_t)j * stride;
                if (my + j < 0 || my + j >= h) {
                    memset(o, 0, (size_t)bw2 * 2u);
                    continue;
                }
                const uint8_t *p = prev + (size_t)(my + j) * stride;
                if (mx >= 0 && mx + bw2 <= w) {
                    memcpy(o, p + (size_t)mx * 2u, (size_t)bw2 * 2u);
                } else {
                    for (int i = 0; i < bw2; ++i) {
                        const int sx = mx + i;
                        if (sx < 0 || sx >= w) {
                            o[2 * i] = o[2 * i + 1] = 0;
                        } else {
                            o[2 * i] = p[2 * sx];
                            o[2 * i + 1] = p[2 * sx + 1];
                        }
                    }
                }
            }
            if (xor_flag) {
                const size_t n = (size_t)bw2 * 2u;
                if ((size_t)(xr_end - xr) < n * (size_t)bh2) {
                    return -1;
                }
                for (int j = 0; j < bh2; ++j) {
                    uint8_t *o = out + (size_t)j * stride;
                    for (size_t i = 0; i < n; ++i) {
                        o[i] ^= xr[i];
                    }
                    xr += n;
                }
            }
            if (changed != NULL) {
                /* An unmoved block without an XOR is the previous block. */
                int differs = 0;
                if (xor_flag || dx != 0 || dy != 0) {
                    const uint8_t *p = prev + (size_t)y * stride + (size_t)x * 2u;
                    for (int j = 0; j < bh2 && !differs; ++j) {
                        differs = memcmp(out + (size_t)j * stride, p + (size_t)j * stride,
                                         (size_t)bw2 * 2u) != 0;
                    }
                }
                changed[block] = (uint8_t)differs;
            }
        }
    }
    return xr == xr_end ? 0 : -1;
}
