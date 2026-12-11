"""Ronin PakFile (.rpk) reader: list and extract (Star Wars: Force Commander).

Layout (worked out from forcecommand.rpk and Voice Lines.rpk):
  0x00  "Ronin PakFile\\r\\n\\0" (16 bytes)
  0x10  u32 offset of the directory, which runs to the end of the file
  directory: 24 bytes (unknown), u32 name count, then per name: u32 id, u32 len, chars;
             a 40-byte root record (u32 folder count at +24), the folder records of 28 bytes
             (u32 name id, u32 parent folder id, 8-byte date, 12 bytes; folder id = index + 2, root = 1),
             then file records of 32 bytes up to the trailer
             (u32 name id, u32 folder id, 8-byte date, u32 offset, u32 size, 8 bytes);
             trailer: 8 bytes and the magic again.

usage: rpk.py list <file.rpk> [filter]
       rpk.py extract <file.rpk> <outdir> [filter]
"""
import os
import struct
import sys


def read_rpk(path):
    with open(path, 'rb') as f:
        data = f.read()
    if not data.startswith(b'Ronin PakFile\r\n\0'):
        raise ValueError('not a Ronin PakFile')
    pos = struct.unpack_from('<I', data, 16)[0] + 24
    count = struct.unpack_from('<I', data, pos)[0]
    pos += 4
    names = {}
    for _ in range(count):
        nid, n = struct.unpack_from('<II', data, pos)
        names[nid] = data[pos + 8:pos + 8 + n].decode('latin-1')
        pos += 8 + n
    nfolders = struct.unpack_from('<I', data, pos + 24)[0]
    pos += 40
    folders = {}  # folder id (index + 2; the root is 1) -> (name id, parent folder id)
    for i in range(nfolders):
        name, parent = struct.unpack_from('<II', data, pos)
        folders[i + 2] = (name, parent)
        pos += 28
    files = []
    while pos + 32 <= len(data) - 24:
        name, folder, date, off, size = struct.unpack_from('<II8sII', data, pos)
        parts = [names.get(name, f'#{name}')]
        seen = set()
        while folder in folders and folder != 1 and folder not in seen:
            seen.add(folder)
            parts.append(names.get(folders[folder][0], f'#{folders[folder][0]}'))
            folder = folders[folder][1]
        files.append(('/'.join(reversed(parts)), off, size, date))
        pos += 32
    return data, files


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 64
    cmd, path = sys.argv[1], sys.argv[2]
    data, files = read_rpk(path)
    if cmd == 'list':
        flt = sys.argv[3].lower() if len(sys.argv) > 3 else ''
        for name, off, size, date in files:
            if flt in name.lower():
                print(f'{off:10d} {size:10d} {name}')
    elif cmd == 'extract':
        out = sys.argv[3]
        flt = sys.argv[4].lower() if len(sys.argv) > 4 else ''
        n = 0
        for name, off, size, date in files:
            if flt not in name.lower() or off + size > len(data):
                continue
            dst = os.path.join(out, *name.split('/'))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, 'wb') as f:
                f.write(data[off:off + size])
            n += 1
        print(n, 'files extracted')
    return 0


if __name__ == '__main__':
    sys.exit(main())
