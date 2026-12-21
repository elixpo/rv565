#!/usr/bin/env python3
"""Encode the frames of an RV565 clip as ZMBV, for the badge comparison.

    pack_zmbv.py CLIP.rv565 OUT.zpk [--frames OUT.raw]

The clip is decoded with the rv565 Python package, so ZMBV gets exactly the
same pixels. FFmpeg's zmbv encoder then codes them as 16-bit RGB565 with the
settings of tools/compare_zmbv.py (a keyframe every 24 frames, compression
level 9), and the packets are taken out of the AVI file into a small
container the badge can index without parsing AVI:

    "ZPK1", u16 width, u16 height, u16 fps, u16 frames,
    u32 offsets[frames + 1] (from the start of the packet data), packets

all little-endian. --frames also writes the source frames as RGB565
little-endian, for tests/host_test.c.
"""
import argparse
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "python" / "src"))
import rv565  # noqa: E402

KEYFRAME_INTERVAL = 24


def avi_video_packets(data):
    """The '##dc'/'##db' chunks of an AVI file's movi list, in order."""
    packets = []

    def walk(pos, end):
        while pos + 8 <= end:
            fourcc = data[pos:pos + 4]
            size = struct.unpack_from("<I", data, pos + 4)[0]
            body = pos + 8
            if fourcc in (b"RIFF", b"LIST"):
                walk(body + 4, body + size)
            elif fourcc[2:] in (b"dc", b"db"):
                packets.append(bytes(data[body:body + size]))
            pos = body + size + (size & 1)

    walk(0, len(data))
    return packets


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("clip", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--frames", type=Path, help="also write the source frames (RGB565 LE)")
    p.add_argument("--ffmpeg", default="ffmpeg")
    args = p.parse_args()

    clip = rv565.open(args.clip.read_bytes())
    h = clip.header
    if h.pixel_format != "rgb565be":
        sys.exit("expected an rgb565be clip, got %s" % h.pixel_format)
    # RGB565 big-endian to little-endian: swap each pixel's bytes.
    frames = []
    for f in clip:
        le = bytearray(len(f))
        le[0::2], le[1::2] = f[1::2], f[0::2]
        frames.append(bytes(le))

    with tempfile.TemporaryDirectory() as t:
        avi = Path(t) / "zmbv.avi"
        subprocess.run(
            [args.ffmpeg, "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb565le",
             "-s", "%dx%d" % (h.width, h.height), "-r", str(h.fps), "-i", "-",
             "-c:v", "zmbv", "-g", str(KEYFRAME_INTERVAL), "-compression_level", "9", str(avi)],
            input=b"".join(frames), check=True)
        decoded = subprocess.run(
            [args.ffmpeg, "-v", "error", "-i", str(avi), "-f", "rawvideo", "-pix_fmt",
             "rgb565le", "-"], capture_output=True, check=True).stdout
        if decoded != b"".join(frames):
            sys.exit("FFmpeg's ZMBV round trip is not lossless")
        packets = avi_video_packets(avi.read_bytes())
    if len(packets) != len(frames):
        sys.exit("%d packets for %d frames" % (len(packets), len(frames)))

    offsets, pos = [], 0
    for pkt in packets:
        offsets.append(pos)
        pos += len(pkt)
    offsets.append(pos)
    head = b"ZPK1" + struct.pack("<4H", h.width, h.height, h.fps, len(frames))
    args.out.write_bytes(head + struct.pack("<%dI" % len(offsets), *offsets) + b"".join(packets))
    if args.frames:
        args.frames.write_bytes(b"".join(frames))
    keys = sum(pkt[0] & 1 for pkt in packets)
    print("%s: %dx%d @ %d FPS, %d frames (%d keyframes), ZMBV %d bytes; RV565 clip %d bytes"
          % (args.out.name, h.width, h.height, h.fps, len(frames), keys, pos,
             args.clip.stat().st_size))


if __name__ == "__main__":
    main()
