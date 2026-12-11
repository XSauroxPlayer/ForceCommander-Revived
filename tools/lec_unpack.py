"""Unpack a LucasArts 2000-era update installer (e.g. FocomUpdate1_1.exe) without running it.

The PE overlay is "1CNT" + u32 seed + a Microsoft cabinet whose bytes are scrambled with a table of
256 MSVC rand() values t: plain = (b ^ (t[i & 255] & 0xff)) - (t[i & 255] >> 8), i = offset in the cabinet.
Writes the plain cabinet; extract it with `expand <cab> -F:* <dir>` or 7-Zip.

usage: lec_unpack.py <installer.exe> <out.cab>
"""
import struct
import sys

import pefile


def unpack(src, dst):
    data = open(src, 'rb').read()
    start = pefile.PE(data=data, fast_load=True).get_overlay_data_start_offset()
    if start is None or data[start:start + 4] != b'1CNT':
        raise ValueError(f'{src}: no 1CNT overlay')
    seed = struct.unpack_from('<i', data, start + 4)[0]
    xor, sub = bytearray(256), bytearray(256)
    for i in range(256):
        seed = (seed * 0x343fd + 0x269ec3) & 0xffffffff
        t = (seed >> 16) & 0x7fff
        xor[i], sub[i] = t & 0xff, t >> 8
    body = data[start + 8:]
    out = bytearray(len(body))
    for i, b in enumerate(body):
        k = i & 255
        out[i] = ((b ^ xor[k]) - sub[k]) & 0xff
    if out[:4] != b'MSCF':
        raise ValueError(f'{src}: the decoded data is not a cabinet')
    with open(dst, 'wb') as f:
        f.write(out)
    return len(out)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    print('cabinet', unpack(sys.argv[1], sys.argv[2]), 'bytes')
