/* A small ZMBV (Zip Motion Blocks Video) decoder for the badge comparison.
 *
 * Decodes the 16-bit (RGB565, little-endian) streams FFmpeg's zmbv encoder
 * writes: a keyframe holds the whole frame; an inter frame holds one motion
 * vector per block and, for blocks flagged, the XOR of the block with its
 * motion-compensated prediction. All packets from a keyframe on are one zlib
 * stream (each packet ends with a sync flush), so the decoder keeps tinfl's
 * state and its 32 KiB window between packets, as a zlib-based player must.
 *
 * Written from the format's description for this benchmark; it is not
 * FFmpeg's decoder. tests/host_test.c checks it frame by frame against the
 * source frames. Only formats 15 and 16 bpp, compression 0 (raw) and 1 (zlib).
 */
#ifndef ZMBV_DEC_H
#define ZMBV_DEC_H

#include <stddef.h>
#include <stdint.h>

#if ZMBV_BUNDLED_TINFL
#include "third_party/miniz_tinfl.h"
#else
#include "miniz.h" /* ESP32 ROM tinfl, from ESP-IDF's esp_rom component */
#endif

#define ZMBV_WINDOW 32768u /* zlib window: tinfl's circular dictionary */

typedef struct {
    uint16_t width, height;
    uint16_t bx, by;          /* blocks per row and per column */
    uint8_t bw, bh;           /* block size, from the last keyframe */
    uint8_t comp;             /* 0 raw, 1 zlib */
    uint8_t keyed;            /* a keyframe has been decoded */
    tinfl_decompressor inflate;
    uint8_t *window;          /* ZMBV_WINDOW bytes */
    uint32_t window_pos;
    uint8_t *buf;             /* one inter packet's inflated bytes */
    size_t buf_size;
} zmbv_dec_t;

/* Bytes `buf` needs for frames of this size with blocks of at least
 * min_block x min_block pixels (FFmpeg's encoder uses 16x16). */
size_t zmbv_buf_size(uint16_t width, uint16_t height, uint8_t min_block);

void zmbv_dec_init(zmbv_dec_t *d, uint16_t width, uint16_t height,
                   uint8_t *window, uint8_t *buf, size_t buf_size);

/* Decode one packet into `dst` (width*height RGB565 little-endian pixels).
 * `prev` holds the previous frame (unused for keyframes; must differ from
 * dst). If `changed` is not NULL it receives bx*by flags: 1 for each block
 * whose pixels differ from `prev`, all 1 for a keyframe. Returns 0, or a
 * negative value for a malformed or unsupported packet. */
int zmbv_decode(zmbv_dec_t *d, const uint8_t *pkt, size_t len,
                const uint8_t *prev, uint8_t *dst, uint8_t *changed, int *keyframe);

/* Blocks per row and column after the first keyframe (0 before). */
static inline uint32_t zmbv_blocks(const zmbv_dec_t *d) { return (uint32_t)d->bx * d->by; }

#endif /* ZMBV_DEC_H */
