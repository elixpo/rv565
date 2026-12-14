/* ZMBV playback on the Falera Badge, for comparison with RV565.
 *
 * Plays one embedded .zpk (pack_zmbv.py) on the badge's 320x240 ST7789 with
 * everything else as in benchmarks/esp32s3_v7_player: the same SPI driver,
 * clock, stripes, nearest-neighbour scaling to the whole panel, pacer and
 * statistics, dual-core (the next frame decodes on core 1 while this one is
 * sent) or serial. Only the decoding and what is sent differ. ZMBV_MODE:
 *
 *   0  whole frames: every frame that changed is sent whole, as ZMBV players
 *      do (the decoder output is a whole frame).
 *   1  changed blocks: each 16x16 block whose pixels changed since the frame
 *      on the panel is sent as its own window (all blocks on keyframes), the
 *      best-case player of docs/RESULTS_V8.md.
 *   2  block runs: like 1, but horizontally adjacent changed blocks in a row
 *      of blocks share one window, which a careful player would do.
 *
 * ZMBV pixels are RGB565 little-endian and the panel takes big-endian, so the
 * scaler swaps each pixel's bytes as it copies it (no extra pass).
 *
 * Build: idf.py -DZMBV_CLIP=/abs/path/clip.zpk -DZMBV_OVERLAP=1 -DZMBV_MODE=0 build
 * (see README.md). */
#include <stdio.h>
#include <string.h>

#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "port/esp32/rv565_esp32.h"
#include "rv565.h"
#include "zmbv_dec.h"

#define PANEL       RV565_PANEL_320X240
#define PANEL_W     320
#define PANEL_H     240
#define STRIPE_ROWS 24
#define MAX_BLOCKS  1024

static const char *TAG = "zmbv";
static const char *const MODE_NAMES[] = {"whole frames", "changed blocks", "block runs"};

extern const uint8_t clip_start[] asm("_binary_clip_zpk_start");
extern const uint8_t clip_end[] asm("_binary_clip_zpk_end");

static uint16_t xmap[PANEL_W], ymap[PANEL_H];
static uint8_t *stripes[2];
static rv565_display_ops_t display;

/* Clip. */
static uint16_t clip_w, clip_h, clip_fps, clip_frames;
static const uint8_t *clip_offsets, *clip_data;

/* Decoder: frames ping-pong; `last` is the newest decoded frame, in buffer
 * `last_buf`. */
static zmbv_dec_t dec;
static uint8_t *frames[2];
static int32_t last = -1;
static int last_buf = 1;
static uint8_t pending[MAX_BLOCKS];   /* blocks changed since the frame on the panel */
static uint8_t scratch[MAX_BLOCKS];   /* changed blocks of one decoded frame */
static int pending_all = 1;           /* send everything (start, keyframes) */
static int32_t ready_index = -1;      /* frame the last prefetch decoded */
static uint32_t ready_us;             /* and its decode time on core 1 */

typedef struct {
    uint32_t presented, late, skipped;
    uint64_t work_us, transfer_us, decode_us, rows, pixels, windows;
    uint32_t work_max_us, transfer_max_us;
} pass_stats_t;

typedef struct {
    uint32_t decode_us, transfer_us, rows, pixels, windows;
} frame_stats_t;

static unsigned u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }

/* Decode frame i (which must be last + 1, or a keyframe) into the other
 * buffer; its changed blocks go to `changed`. */
static int decode_next(uint32_t i, uint8_t *changed, int *key)
{
    const uint32_t a = u32(clip_offsets + 4u * i), b = u32(clip_offsets + 4u * (i + 1u));
    const int dst = last_buf ^ 1;
    const int st = zmbv_decode(&dec, clip_data + a, b - a, last >= 0 ? frames[last_buf] : NULL,
                               frames[dst], changed, key);
    if (st == 0) {
        last = (int32_t)i;
        last_buf = dst;
    }
    return st;
}

static void merge_changed(const uint8_t *changed, int key)
{
    if (key) {
        pending_all = 1;
        return;
    }
    for (uint32_t k = 0; k < zmbv_blocks(&dec); ++k) {
        pending[k] |= changed[k];
    }
}

/* Core 1 worker: decodes the next frame while core 0 sends this one. */
static TaskHandle_t worker, main_task;
static volatile uint32_t job_index;
static volatile int job_status, job_key;
static volatile uint32_t job_us;

static void worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const uint32_t t = rv565_esp32_micros();
        int key = 0;
        job_status = decode_next(job_index, scratch, &key);
        job_key = key;
        job_us = rv565_esp32_micros() - t;
        xTaskNotifyGive(main_task);
    }
}

/* Index of the first map entry >= v (len if none); maps are nondecreasing. */
static uint16_t first_at_least(const uint16_t *map, uint16_t len, uint32_t v)
{
    uint16_t lo = 0, hi = len;
    while (lo < hi) {
        const uint16_t mid = (uint16_t)((lo + hi) / 2u);
        if (map[mid] < v) {
            lo = (uint16_t)(mid + 1u);
        } else {
            hi = mid;
        }
    }
    return lo;
}

/* rv565_scale_stripe with a byte swap: little-endian source pixels. */
static void scale_stripe_swap(const uint8_t *frame, const uint16_t *xm, uint16_t cols,
                              uint16_t first_row, uint16_t rows, uint8_t *stripe)
{
    for (uint16_t r = 0; r < rows; ++r) {
        const uint8_t *src = frame + (size_t)ymap[first_row + r] * clip_w * 2u;
        uint8_t *dst = stripe + (size_t)r * cols * 2u;
        for (uint16_t x = 0; x < cols; ++x) {
            const uint8_t *px = src + (size_t)xm[x] * 2u;
            *dst++ = px[1];
            *dst++ = px[0];
        }
    }
}

/* The player's send_window: scale stripe n+1 while stripe n is sent. */
static void send_window(const uint8_t *frame, uint16_t x, uint16_t cols, uint16_t first_row,
                        uint16_t count, frame_stats_t *s)
{
    const uint32_t start = rv565_esp32_micros();
    const uint16_t end_row = (uint16_t)(first_row + count);
    const uint32_t fit = (uint32_t)STRIPE_ROWS * PANEL_W / cols;
    const uint16_t stripe_rows = (uint16_t)(fit < count ? fit : count);
    const uint16_t *xm = xmap + x;

    if (cols == PANEL_W && first_row == 0 && count == PANEL_H) {
        display.begin_frame(display.ctx);
    } else if (cols == PANEL_W) {
        display.begin_rows(display.ctx, first_row, count);
    } else {
        display.begin_window(display.ctx, x, first_row, cols, count);
    }
    int current = 0;
    uint16_t row = first_row, rows = stripe_rows;
    scale_stripe_swap(frame, xm, cols, row, rows, stripes[current]);
    while (row < end_row) {
        display.queue_stripe(display.ctx, stripes[current], (size_t)rows * cols * 2u);
        const uint16_t next_row = (uint16_t)(row + rows);
        const uint16_t left = (uint16_t)(end_row - next_row);
        const uint16_t next_rows = next_row < end_row ? (left < stripe_rows ? left : stripe_rows) : 0;
        if (next_rows != 0) {
            scale_stripe_swap(frame, xm, cols, next_row, next_rows, stripes[current ^ 1]);
        }
        display.wait_stripe(display.ctx);
        row = next_row;
        rows = next_rows;
        current ^= 1;
    }
    display.end_frame(display.ctx);
    s->transfer_us += rv565_esp32_micros() - start;
    s->rows += count;
    s->pixels += (uint32_t)count * cols;
    s->windows += 1;
}

/* Send what changed on the panel, per ZMBV_MODE. */
static void present_changes(const uint8_t *frame, frame_stats_t *s)
{
    const uint32_t nb = zmbv_blocks(&dec);
    int any = pending_all;
    for (uint32_t k = 0; k < nb && !any; ++k) {
        any = pending[k];
    }
    if (!any) {
        return;  /* the panel already shows these pixels */
    }
    if (ZMBV_MODE == 0) {
        send_window(frame, 0, PANEL_W, 0, PANEL_H, s);
        return;
    }
    for (uint16_t by = 0; by < dec.by; ++by) {
        const uint32_t y0 = (uint32_t)by * dec.bh;
        const uint32_t y1 = y0 + dec.bh < clip_h ? y0 + dec.bh : clip_h;
        const uint16_t d0 = first_at_least(ymap, PANEL_H, y0);
        const uint16_t d1 = first_at_least(ymap, PANEL_H, y1);
        if (d0 == d1) {
            continue;  /* scaled away */
        }
        for (uint16_t bx = 0; bx < dec.bx;) {
            if (!pending_all && !pending[(uint32_t)by * dec.bx + bx]) {
                ++bx;
                continue;
            }
            uint16_t end = (uint16_t)(bx + 1u);
            while (ZMBV_MODE == 2 && end < dec.bx &&
                   (pending_all || pending[(uint32_t)by * dec.bx + end])) {
                ++end;
            }
            const uint32_t x0 = (uint32_t)bx * dec.bw;
            const uint32_t x1 = (uint32_t)end * dec.bw < clip_w ? (uint32_t)end * dec.bw : clip_w;
            const uint16_t c0 = first_at_least(xmap, PANEL_W, x0);
            const uint16_t c1 = first_at_least(xmap, PANEL_W, x1);
            if (c0 != c1) {
                send_window(frame, c0, (uint16_t)(c1 - c0), d0, (uint16_t)(d1 - d0), s);
            }
            bx = end;
        }
    }
}

/* Present frame `index`: decode up to it (frames the pacer skipped are
 * decoded but not shown, as ZMBV needs every packet), send the changes, and
 * with overlap decode the next frame on core 1 during the transfer. */
static int present(uint32_t index, frame_stats_t *s)
{
    memset(s, 0, sizeof(*s));
    if (ready_index == (int32_t)index && last == (int32_t)index) {
        s->decode_us = ready_us;  /* prefetched during the previous frame */
    }
    if ((int32_t)index < last) {
        /* Back to an earlier frame (the clip looped without a prefetch):
         * restart from its keyframe. */
        uint32_t k = index;
        while (k > 0 && !(clip_data[u32(clip_offsets + 4u * k)] & 1)) {
            --k;
        }
        last = (int32_t)k - 1;
    }
    while (last < (int32_t)index) {
        const uint32_t t = rv565_esp32_micros();
        int key = 0;
        const int st = decode_next((uint32_t)(last + 1), scratch, &key);
        s->decode_us += rv565_esp32_micros() - t;
        if (st != 0) {
            ESP_LOGE(TAG, "frame %ld: decode error %d", (long)(last + 1), st);
            return st;
        }
        merge_changed(scratch, key);
    }
    const uint8_t *frame = frames[last_buf];

    /* Past the last frame the next is frame 0, a keyframe: it restarts the
     * stream, so it can be prefetched too. */
    const uint32_t next = (index + 1u) % clip_frames;
    const int prefetch = ZMBV_OVERLAP && next != index;
    if (prefetch) {
        job_index = next;
        xTaskNotifyGive(worker);
    }
    present_changes(frame, s);
    memset(pending, 0, sizeof(pending));
    pending_all = 0;
    if (prefetch) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (job_status != 0) {
            ESP_LOGE(TAG, "frame %lu: decode error %d", (unsigned long)next, job_status);
            return job_status;
        }
        merge_changed(scratch, job_key);
        ready_index = (int32_t)next;
        ready_us = job_us;
    }
    return 0;
}

static void report(int pass, const pass_stats_t *s, uint32_t period_us)
{
    const double n = s->presented ? (double)s->presented : 1.0;
    printf("pass %d: %lu presented, %lu late, %lu skipped | work mean %.2f max %.2f ms | "
           "transfer mean %.2f max %.2f ms | decode mean %.2f ms | rows sent %.1f%% "
           "| pixels sent %.1f%% | windows %.1f | period %.2f ms\n",
           pass, (unsigned long)s->presented, (unsigned long)s->late,
           (unsigned long)s->skipped, s->work_us / n / 1e3, s->work_max_us / 1e3,
           s->transfer_us / n / 1e3, s->transfer_max_us / 1e3, s->decode_us / n / 1e3,
           100.0 * (double)s->rows / (n * PANEL_H),
           100.0 * (double)s->pixels / (n * PANEL_W * PANEL_H), s->windows / n,
           period_us / 1e3);
    fflush(stdout);
}

void app_main(void)
{
    const size_t clip_len = (size_t)(clip_end - clip_start);
    if (clip_len < 12 || memcmp(clip_start, "ZPK1", 4) != 0) {
        ESP_LOGE(TAG, "the embedded clip is not a ZPK1 file");
        return;
    }
    clip_w = (uint16_t)u16(clip_start + 4);
    clip_h = (uint16_t)u16(clip_start + 6);
    clip_fps = (uint16_t)u16(clip_start + 8);
    clip_frames = (uint16_t)u16(clip_start + 10);
    clip_offsets = clip_start + 12;
    clip_data = clip_offsets + 4u * (clip_frames + 1u);
    unsigned keys = 0;
    for (uint32_t i = 0; i < clip_frames; ++i) {
        keys += clip_data[u32(clip_offsets + 4u * i)] & 1;
    }
    printf("clip %s: ZMBV %ux%u @ %u FPS, %u frames, %u bytes, %u keyframes | %s | %s\n",
           ZMBV_CLIP_NAME, clip_w, clip_h, clip_fps, clip_frames, (unsigned)clip_len, keys,
           MODE_NAMES[ZMBV_MODE], ZMBV_OVERLAP ? "dual-core (decode on core 1)" : "serial");

    const size_t frame_bytes = (size_t)clip_w * clip_h * 2u;
    const size_t buf_size = zmbv_buf_size(clip_w, clip_h, 16);
    const size_t stripe_bytes = PANEL_W * STRIPE_ROWS * 2;
    uint8_t *window = heap_caps_malloc(ZMBV_WINDOW, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint8_t *buf = heap_caps_malloc(buf_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    for (int i = 0; i < 2; ++i) {
        stripes[i] = heap_caps_aligned_alloc(4, stripe_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        frames[i] = heap_caps_malloc(frame_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (window == NULL || buf == NULL || stripes[0] == NULL || stripes[1] == NULL ||
            frames[0] == NULL || frames[1] == NULL) {
        ESP_LOGE(TAG, "out of memory for buffers");
        return;
    }
    /* zmbv_decode refuses block grids larger than buf_size allows for
     * 16x16 blocks, so this bounds the changed-block arrays. */
    if ((uint32_t)(clip_w / 16u + 2u) * (clip_h / 16u + 2u) > MAX_BLOCKS) {
        ESP_LOGE(TAG, "clip too large for MAX_BLOCKS");
        return;
    }
    zmbv_dec_init(&dec, clip_w, clip_h, window, buf, buf_size);
    rv565_build_map(xmap, clip_w, PANEL_W);
    rv565_build_map(ymap, clip_h, PANEL_H);

    const rv565_esp32_display_config_t cfg = {
        .host = SPI2_HOST, .pin_mosi = 11, .pin_sclk = 12, .pin_cs = 14,
        .pin_dc = 15, .pin_rst = 16, .pin_bl = 17,
        .clock_hz = 40 * 1000 * 1000, .max_stripe_bytes = stripe_bytes,
        .panel = PANEL,
    };
    rv565_status_t st = rv565_esp32_display_init(&cfg, &display);
    if (st != RV565_OK || display.begin_rows == NULL || display.begin_window == NULL) {
        ESP_LOGE(TAG, "display init: %s", rv565_strerror(st));
        return;
    }
    main_task = xTaskGetCurrentTaskHandle();
    if (ZMBV_OVERLAP &&
            xTaskCreatePinnedToCore(worker_task, "zmbv", 4096, NULL, 5, &worker, 1) != pdPASS) {
        ESP_LOGE(TAG, "worker task");
        return;
    }

    /* The pacer only reads the frame rate and frame count. */
    rv565_header_t h = {0};
    h.fps = (uint8_t)clip_fps;
    h.frames = clip_frames;
    rv565_pacer_t pacer;
    rv565_pacer_start(&pacer, &h, rv565_esp32_micros());
    pass_stats_t pass = {0};
    int pass_number = 0;
    for (bool backlight_on = false;;) {
        const uint16_t shown = pacer.frame;
        const uint32_t work_start = rv565_esp32_micros();
        frame_stats_t fs;
        if (present(shown, &fs) != 0) {
            return;
        }
        const uint32_t work_us = rv565_esp32_micros() - work_start;
        if (!backlight_on) {
            rv565_esp32_backlight(1);
            backlight_on = true;
        }
        uint32_t wait_us;
        const uint16_t skipped = rv565_pacer_advance(&pacer, rv565_esp32_micros(), &wait_us);

        ++pass.presented;
        pass.late += wait_us == 0;
        pass.skipped += skipped;
        pass.work_us += work_us;
        pass.transfer_us += fs.transfer_us;
        /* Decode time of the frame shown: on the critical path when serial,
         * on core 1 during the previous frame with overlap. */
        pass.decode_us += fs.decode_us;
        pass.rows += fs.rows;
        pass.pixels += fs.pixels;
        pass.windows += fs.windows;
        if (work_us > pass.work_max_us) {
            pass.work_max_us = work_us;
        }
        if (fs.transfer_us > pass.transfer_max_us) {
            pass.transfer_max_us = fs.transfer_us;
        }
        if (pacer.frame < shown || (pacer.frame == 0 && shown != 0)) {
            report(++pass_number, &pass, pacer.period_us);
            pass = (pass_stats_t){0};
            rv565_pacer_start(&pacer, &h, rv565_esp32_micros());
        } else if (wait_us) {
            esp_rom_delay_us(wait_us);
        }
    }
}
