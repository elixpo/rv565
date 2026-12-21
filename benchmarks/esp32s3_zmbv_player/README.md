# ZMBV playback on the Falera Badge

Plays ZMBV on the badge the same way `esp32s3_v7_player` plays RV565, so the
two can be compared frame for frame on the hardware: same ESP32-S3 at 240 MHz,
same 320x240 ST7789 on 40 MHz SPI with DMA, same 24-row stripes and
nearest-neighbour scaling of 180x135 clips to the whole panel, same pacer and
the same pass line. Dual-core decodes the next frame on core 1 while core 0
sends this one; serial does both on one core. Only decoding and what is sent
differ.

ZMBV is FFmpeg's "Zip Motion Blocks Video": 16x16 blocks, each predicted from
the previous frame with a motion vector and corrected with an XOR, all of it
one zlib stream from keyframe to keyframe. The player decodes it with the
ESP32-S3 ROM's tinfl, the same inflate RV565 uses, keeping tinfl's state and
its 32 KiB window between frames as the stream requires. `main/zmbv_dec.c` is
written for this benchmark from the format; `tests/run.sh` checks it against
the source frames on the host (every pixel of every frame, and every
changed-block flag).

What is sent, `MODE`:

| Mode | Sends | |
| --- | --- | --- |
| 0 `frames` | every changed frame whole | what ZMBV players do: the decoder's output is a whole frame |
| 1 `blocks` | each 16x16 block whose pixels changed, as its own window (all blocks on keyframes) | the best-case player of `docs/RESULTS_V8.md` |
| 2 `runs` | like 1, with horizontally adjacent changed blocks of a block row in one window | a careful player |

ZMBV's 16-bit pixels are RGB565 little-endian and the panel takes big-endian,
so the scaler swaps each pixel's two bytes as it copies it into the stripe;
there is no extra pass.

## Run

ESP-IDF 5.5, FFmpeg with the zmbv encoder, and the badge on `/dev/ttyACM0`.
Use the same RV565 clips as `esp32s3_v7_player` (see its README), so both
formats play exactly the same pixels:

```bash
cd ~/elixpo_projects/rv565
Z=benchmarks/esp32s3_zmbv_player
benchmarks/esp32s3_zmbv_player/tests/run.sh ui.rv565 w90.rv565     # host check
for clip in ui w90; do
    python3 $Z/pack_zmbv.py $clip.rv565 $Z/clips/$clip.zpk
    for mode in 0 1 2; do
        $Z/run.sh $Z/clips/$clip.zpk 1 $mode     # dual-core
        $Z/run.sh $Z/clips/$clip.zpk 0 $mode     # serial
    done
done
```

`pack_zmbv.py` decodes the RV565 clip, encodes its frames with FFmpeg's
encoder (`-g 24 -compression_level 9`, as `tools/compare_zmbv.py`), checks
that FFmpeg decodes them back exactly, and writes the packets to a `.zpk`
file the badge indexes without parsing AVI.

`run.sh CLIP.zpk [OVERLAP] [MODE] [PORT] [PASSES]` builds, flashes, resets
the board and records `PASSES` (default 4) pass lines in
`measurements/<clip>-<overlap|serial>-<frames|blocks|runs>.log`. Ignore pass
1, which includes start-up. Like the v7 benchmark it overwrites only the app
partition; flash the FaleraOS firmware again afterwards.

The pass line is the v7 player's, plus `windows`, the display windows per
frame:

```
pass 2: 240 presented, 0 late, 0 skipped | work mean 14.10 max 31.40 ms | transfer mean 12.90 max 31.30 ms | decode mean 1.10 ms | rows sent 41.0% | pixels sent 30.0% | windows 25.0 | period 41.67 ms
```

(The numbers above only show the format.) `decode` is the decode time of
the frame shown: on the critical path when serial, on core 1 during the
previous frame with overlap. ZMBV has to decode every frame, so when the
pacer skips frames they are still decoded, on the critical path.
