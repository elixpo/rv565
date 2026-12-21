/* Host check of zmbv_dec.c: decodes a .zpk from pack_zmbv.py and compares
 * every frame with the source frames it was made from, and each frame's
 * changed-block flags with a direct comparison of the two frames.
 *
 *   tests/run.sh CLIP.rv565      (packs the clip, builds and runs this)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zmbv_dec.h"

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        perror(path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = malloc(*len ? *len : 1);
    if (data == NULL || fread(data, 1, *len, f) != *len) {
        fprintf(stderr, "%s: read failed\n", path);
        exit(2);
    }
    fclose(f);
    return data;
}

static unsigned u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static unsigned long u32(const uint8_t *p) { return u16(p) | (unsigned long)u16(p + 2) << 16; }

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s CLIP.zpk FRAMES.raw\n", argv[0]);
        return 2;
    }
    size_t zlen, rlen;
    const uint8_t *z = slurp(argv[1], &zlen);
    const uint8_t *raw = slurp(argv[2], &rlen);
    if (zlen < 12 || memcmp(z, "ZPK1", 4) != 0) {
        fprintf(stderr, "not a ZPK1 file\n");
        return 2;
    }
    const unsigned w = u16(z + 4), h = u16(z + 6), frames = u16(z + 10);
    const size_t frame_bytes = (size_t)w * h * 2u;
    const uint8_t *offsets = z + 12;
    const uint8_t *data = offsets + 4u * (frames + 1u);
    if (rlen != frame_bytes * frames) {
        fprintf(stderr, "frames file has %zu bytes, wanted %zu\n", rlen, frame_bytes * frames);
        return 2;
    }

    static uint8_t window[ZMBV_WINDOW];
    const size_t buf_size = zmbv_buf_size((uint16_t)w, (uint16_t)h, 16);
    uint8_t *buf = malloc(buf_size);
    uint8_t *f[2] = {malloc(frame_bytes), malloc(frame_bytes)};
    uint8_t *changed = malloc(((w + 15) / 16) * ((h + 15) / 16));
    zmbv_dec_t d;
    zmbv_dec_init(&d, (uint16_t)w, (uint16_t)h, window, buf, buf_size);

    int bad = 0;
    unsigned keys = 0;
    unsigned long changed_total = 0;
    for (unsigned i = 0; i < frames && bad < 5; ++i) {
        const unsigned long a = u32(offsets + 4u * i), b = u32(offsets + 4u * (i + 1u));
        uint8_t *dst = f[i & 1], *prev = i ? f[(i - 1) & 1] : NULL;
        int key;
        const int st = zmbv_decode(&d, data + a, b - a, prev, dst, changed, &key);
        if (st != 0) {
            printf("frame %u: decode error %d\n", i, st);
            ++bad;
            continue;
        }
        keys += key != 0;
        if (memcmp(dst, raw + (size_t)i * frame_bytes, frame_bytes) != 0) {
            printf("frame %u: pixels differ from the source\n", i);
            ++bad;
            continue;
        }
        /* Changed flags against a direct comparison (all set on keyframes). */
        for (unsigned by = 0, blk = 0; by < d.by; ++by) {
            for (unsigned bx = 0; bx < d.bx; ++bx, ++blk) {
                int differs = key;
                for (unsigned y = by * d.bh; !differs && y < h && y < (by + 1u) * d.bh; ++y) {
                    const unsigned x0 = bx * d.bw, x1 = x0 + d.bw < w ? x0 + d.bw : w;
                    differs = memcmp(dst + (size_t)y * w * 2 + x0 * 2,
                                     prev + (size_t)y * w * 2 + x0 * 2, (x1 - x0) * 2u) != 0;
                }
                if (differs != changed[blk]) {
                    printf("frame %u block %u: changed flag %d, wanted %d\n", i, blk,
                           changed[blk], differs);
                    ++bad;
                }
                changed_total += changed[blk];
            }
        }
    }
    printf("%u frames, %u keyframes, %ux%u blocks of %ux%u, %.1f changed blocks per frame: %s\n",
           frames, keys, d.bx, d.by, d.bw, d.bh, (double)changed_total / frames,
           bad ? "FAILED" : "all frames match");
    return bad ? 1 : 0;
}
