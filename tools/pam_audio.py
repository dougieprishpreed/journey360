"""forever360: the ATRAC3plus audio of a PAMF movie (Katamari Forever's Movie/*.pam) as an OMA file FFmpeg decodes.

A PAMF file is a 2048-byte-sector header and an MPEG program stream. The audio is private stream 1 (0xBD): each PES
payload starts with a 4-byte header, then the access units, each an 8-byte header (0x0F 0xD0, then the codec
parameters as OMA writes them: rate index << 13 | channel id << 10 | frame bytes / 8 - 1) and the frame. FFmpeg's
MPEG-PS demuxer doesn't take PAMF's private stream, but its OMA demuxer decodes ATRAC3plus.

    python -I tools/pam_audio.py <movie.pam> <out.oma>
"""
import struct
import sys

src, dst = sys.argv[1], sys.argv[2]
data = open(src, "rb").read()
hdr_sectors = struct.unpack_from(">I", data, 8)[0]
i = max(hdr_sectors, 1) * 2048
payload = bytearray()
while i + 6 <= len(data):
    if data[i:i + 3] != b"\x00\x00\x01":
        i += 1
        continue
    sid = data[i + 3]
    if sid == 0xBA:   # pack header
        i += 14 + (data[i + 13] & 7)
        continue
    if sid == 0xB9:   # program end
        break
    length = struct.unpack_from(">H", data, i + 4)[0]
    if sid == 0xBD:
        hl = data[i + 8]
        payload += data[i + 9 + hl + 4:i + 6 + length]   # minus the 4-byte private header
    i += 6 + length

# The access units, one after another from the first sync word.
p = payload.find(b"\x0f\xd0")
if p < 0:
    sys.exit("no ATRAC3plus access units")
params = struct.unpack_from(">H", payload, p + 2)[0]
frame = ((params & 0x3FF) + 1) * 8
frames = bytearray()
n = 0
while p + 8 + frame <= len(payload):
    if payload[p:p + 2] != b"\x0f\xd0":
        q = payload.find(b"\x0f\xd0", p + 1)   # resync
        if q < 0:
            break
        p = q
        continue
    frames += payload[p + 8:p + 8 + frame]
    p += 8 + frame
    n += 1

oma = bytearray(96)
oma[0:3] = b"EA3"
oma[3] = 1
oma[5] = 96
oma[6:8] = b"\xff\xff"            # not encrypted
oma[32] = 1                       # ATRAC3plus
oma[33:36] = struct.pack(">I", params)[1:]
open(dst, "wb").write(bytes(oma) + bytes(frames))
rate = [32000, 44100, 48000, 88200, 96000][(params >> 13) & 7]
print(f"{src}: {n} frames of {frame} bytes, channel id {(params >> 10) & 7}, {rate} Hz -> {dst}")
