#!/usr/bin/env python3
"""Encode user-provided Bad Apple!! video (assets/badapple.mp4) and audio (assets/badapple.m4a)
into MariOS BAP2 format:
- Exact 1:1 native 480x360 resolution from source YouTube MP4 (zero scaling blur/pixelation!)
- Temporal Delta + Run-Length Encoding (fast C decode @ 18 FPS, >15 FPS bonus spec)
- Real 11025 Hz 8-bit unsigned mono PCM audio for SB16 hardware DMA
"""
import struct
import subprocess
import sys
from pathlib import Path
import numpy as np
import imageio_ffmpeg

W, H = 480, 360
FPS = 18
SAMPLE_RATE = 11025
ROOT = Path(__file__).resolve().parents[1]


def encode_frame_delta_rle(cur_q4: np.ndarray, prev_q4: np.ndarray | None) -> bytes:
    """Compress one 4-bit quantized grayscale frame using temporal Delta-RLE.

    Marks pixels unchanged from `prev_q4` as skip runs (1-byte or 16-bit skip
    opcodes) and encodes changed spans as compact black/white runs, single 4-bit
    pixels, or 8-/16-bit gray runs matching `decode_bap2_delta_rle()` in C.
    """
    flat = cur_q4.ravel()
    if prev_q4 is not None:
        sym = np.where(flat == prev_q4.ravel(), np.uint8(255), flat)
    else:
        sym = flat

    n = sym.size
    change_idx = np.flatnonzero(sym[1:] != sym[:-1]) + 1
    starts = np.empty(change_idx.size + 1, dtype=np.int32)
    starts[0] = 0
    starts[1:] = change_idx
    ends = np.empty_like(starts)
    ends[:-1] = change_idx
    ends[-1] = n
    vals = sym[starts]
    lengths = ends - starts

    out = bytearray()
    for val, length in zip(vals.tolist(), lengths.tolist()):
        rem = length
        if val == 255:
            while rem > 0:
                if rem <= 127:
                    out.append(rem - 1)
                    break
                chunk = 65535 if rem > 65535 else rem
                out.append(0x7F)
                out.append(chunk & 0xFF)
                out.append((chunk >> 8) & 0xFF)
                rem -= chunk
        else:
            while rem > 0:
                if val == 0 and rem <= 32:
                    out.append(0x80 | (rem - 1))
                    break
                if val == 15 and rem <= 32:
                    out.append(0xA0 | (rem - 1))
                    break
                if rem == 1:
                    out.append(0xC0 | val)
                    break
                if rem <= 256:
                    out.append(0xD0 | val)
                    out.append(rem - 1)
                    break
                chunk = 65535 if rem > 65535 else rem
                out.append(0xE0 | val)
                out.append(chunk & 0xFF)
                out.append((chunk >> 8) & 0xFF)
                rem -= chunk
    return bytes(out)


def convert_video_and_audio(src_video: Path, src_audio: Path, out_vid: Path) -> None:
    """Transcode source video and audio via ffmpeg into a single BAP2 container.

    Extracts 11025 Hz unsigned 8-bit mono PCM audio for SB16 DMA, scales video
    to 480x360 grayscale at 18 FPS, quantizes to 4 levels with Delta-RLE, and
    writes the 32-byte header, frame offset table, video stream, and PCM payload.
    """
    ffmpeg = imageio_ffmpeg.get_ffmpeg_exe()
    print(f"Encoding video={src_video.name} + audio={src_audio.name} -> {W}x{H} @{FPS}fps + {SAMPLE_RATE}Hz PCM...")

    audio_cmd = [
        ffmpeg, "-v", "error", "-i", str(src_audio),
        "-vn", "-ac", "1", "-ar", str(SAMPLE_RATE), "-f", "u8", "-"
    ]
    pcm_data = subprocess.check_output(audio_cmd)
    print(f"Extracted audio: {len(pcm_data)} bytes ({len(pcm_data) / SAMPLE_RATE:.2f}s @ {SAMPLE_RATE} Hz)")

    vid_cmd = [
        ffmpeg, "-v", "error", "-i", str(src_video),
        "-an", "-vf", f"fps={FPS},scale={W}:{H}:flags=lanczos,format=gray",
        "-f", "rawvideo", "-pix_fmt", "gray", "-"
    ]
    proc = subprocess.Popen(vid_cmd, stdout=subprocess.PIPE)
    frame_bytes = W * H
    encoded_frames: list[bytes] = []
    prev_q4 = None
    frame_idx = 0

    while True:
        raw = proc.stdout.read(frame_bytes)
        if len(raw) < frame_bytes:
            break
        arr = np.frombuffer(raw, dtype=np.uint8)
        q4 = np.zeros_like(arr)
        q4[arr >= 48] = 5
        q4[arr >= 128] = 10
        q4[arr >= 208] = 15

        enc = encode_frame_delta_rle(q4, prev_q4 if frame_idx > 0 else None)
        encoded_frames.append(enc)
        prev_q4 = q4
        frame_idx += 1
        if frame_idx % 1000 == 0:
            tot_kb = sum(len(f) for f in encoded_frames) // 1024
            print(f"  encoded {frame_idx} frames ({tot_kb} KiB video so far)...")

    proc.wait()
    if not encoded_frames:
        raise SystemExit("No frames decoded from source video!")

    count = len(encoded_frames)
    header_sz = 32
    table_sz = count * 8
    cur_off = header_sz + table_sz

    table = bytearray()
    video_payload = bytearray()
    for fr in encoded_frames:
        table.extend(struct.pack("<II", cur_off, len(fr)))
        video_payload.extend(fr)
        cur_off += len(fr)

    audio_offset = cur_off
    audio_length = len(pcm_data)

    header = struct.pack(
        "<4sHHHHIIIII",
        b"BAP2", W, H, FPS, SAMPLE_RATE,
        count, header_sz, audio_offset, audio_length, 0
    )
    assert len(header) == 32

    out_vid.parent.mkdir(parents=True, exist_ok=True)
    out_vid.write_bytes(header + table + video_payload + pcm_data)
    total_mb = out_vid.stat().st_size / (1024 * 1024)
    print(f"Wrote {out_vid}: {count} frames ({W}x{H} @ {FPS} FPS), {total_mb:.2f} MiB total")


def main() -> None:
    src_video = Path(sys.argv[1]) if len(sys.argv) >= 2 else (ROOT / "assets" / "badapple.mp4")
    src_audio = Path(sys.argv[2]) if len(sys.argv) >= 3 else (ROOT / "assets" / "badapple.m4a")
    out_vid = Path(sys.argv[3]) if len(sys.argv) >= 4 else (ROOT / "bin" / "badapple.vid")
    if not src_video.is_file():
        raise SystemExit(f"Missing Bad Apple video source: {src_video}")
    if not src_audio.is_file():
        src_audio = src_video
    convert_video_and_audio(src_video, src_audio, out_vid)


if __name__ == "__main__":
    main()
