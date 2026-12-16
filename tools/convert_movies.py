"""forever360: Katamari Forever's movies converted for the console (game data, never committed).

The disc's movies are PAMF: MPEG-2 video at 1920x1088, 32 Mbit/s, and ATRAC3plus 5.1. Neither decodes in real time
on Xenon. Each becomes, beside where it was:
  <name>.mpg   MPEG-1 video at 960x544 and MP2 stereo at 48 kHz, an MPEG-1 program stream, which cellSail decodes
               with pl_mpeg (deps/ps3recomp/libs/codec/cellSail.c)
  <name>.pam   the PAMF header alone (its first sectors), which the game reads through cellPamf to count streams
About 400 MB for the 16 movies, from 3.3 GB.

    python -I tools/convert_movies.py <game folder holding PS3_GAME> <out folder> [--width 960 --height 544]
Needs FFmpeg (ffmpeg on PATH) and tools/pam_audio.py.
"""
import argparse
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument("game", type=Path)
ap.add_argument("out", type=Path)
ap.add_argument("--width", type=int, default=960)
ap.add_argument("--height", type=int, default=544)
ap.add_argument("--vbitrate", default="4M")
args = ap.parse_args()

ffmpeg = shutil.which("ffmpeg")
if not ffmpeg:
    sys.exit("ffmpeg isn't on PATH")
here = Path(__file__).resolve().parent
movies = sorted((args.game / "PS3_GAME/USRDIR/Movie").rglob("*.pam"))
total_in = total_out = 0
for pam in movies:
    rel = pam.relative_to(args.game)
    dst = args.out / rel
    dst.parent.mkdir(parents=True, exist_ok=True)
    data = pam.read_bytes()
    header = max(struct.unpack_from(">I", data, 8)[0], 1) * 2048
    dst.write_bytes(data[:header])
    oma = dst.with_suffix(".oma")
    subprocess.run([sys.executable, "-I", str(here / "pam_audio.py"), str(pam), str(oma)], check=True,
                   stdout=subprocess.DEVNULL)
    mpg = dst.with_suffix(".mpg")
    subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-f", "mpeg", "-i", str(pam), "-i", str(oma),
                    "-map", "0:v:0", "-map", "1:a:0", "-vf", f"scale={args.width}:{args.height}:flags=bicubic",
                    "-c:v", "mpeg1video", "-b:v", args.vbitrate, "-maxrate", "6M", "-bufsize", "2M", "-g", "15",
                    "-c:a", "mp2", "-ac", "2", "-ar", "48000", "-b:a", "224k", "-f", "mpeg", str(mpg)], check=True)
    oma.unlink()
    total_in += len(data)
    total_out += mpg.stat().st_size + header
    print(f"{rel}: {len(data) >> 20} MB -> {mpg.stat().st_size >> 20} MB", flush=True)
print(f"{len(movies)} movies: {total_in >> 20} MB -> {total_out >> 20} MB")
