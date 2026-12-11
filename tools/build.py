"""Builds the game folder from the two original discs and the official 1.1 update, reading the ISO images
directly (no mounting) and unpacking the update without running it.

    python tools/build.py [--cd1 CD1.iso] [--cd2 CD2.iso] [--patch FocomUpdate1_1.exe] [--out game]

Layout written (the same tree the original installer made, plus the language files apart):
    game/Resource/Focom.exe                 1.1 executable from the update (the same for every language)
    game/Resource/*.dll, *.m3d              Miles Sound System, Smush (movies), C++ runtime
    game/Resource/Movies, Music             cutscenes (.znm) and iMUSE music (.imu) from both discs
    game/Resource/forcecommand/             forcecommand.rpk (CD1), Voice Lines.rpk (CD2), fcv1p1.rpk (1.1),
                                            project.gam, forcecommand.gpl, info.pro
    game/lang/it/Focom Translation/         Italian text (focom.txt, subtext.txt, keyboard.txt...) from CD1
    game/lang/en/Focom Translation/         only info.pro and keyboard.txt: the default key assignments live in
                                            the translation folder, without it every key means camMoveLeft
    game/lang/<en|it>/appname.ini           loading-panel strings
The packs themselves carry the English text; the port's DLL shows the Italian translation only when asked.
"""
import argparse
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import lec_unpack  # noqa: E402

DEFAULT_CD1 = ROOT / "Star Wars Force Commander CD1.iso"
DEFAULT_CD2 = ROOT / "Star Wars Force Commander CD2.iso"
DEFAULT_PATCH = ROOT / "downloads" / "patch11" / "FocomUpdate1_1.exe"
SECTOR = 2048
# Files of the Resource folder the game needs (the rest is installer, DirectX and 16-bit leftovers).
RUNTIME = {"mss32.dll", "smush.dll", "msvcp60.dll", "mssa3d.m3d", "mssds3dh.m3d", "mssds3ds.m3d",
           "msseax.m3d", "mssfast.m3d", "mssrsx.m3d"}
TRANSLATION = "resource/forcecommand/focom translation/"
# The original English loading-panel strings: on the Italian disc they sit in the translation folder,
# swapped with the Italian ones in Resource\appname.ini.
APPNAME_EN = TRANSLATION + "appname.ini"
# Language-neutral files of the translation folder that English needs too (keyboard.txt: action id -> key name).
TRANSLATION_EN = ("info.pro", "keyboard.txt")


class Iso:
    """Minimal ISO 9660 reader with Joliet names when present."""

    def __init__(self, path):
        self.f = open(path, "rb")
        root = None
        for lba in range(16, 64):
            vd = self.read(lba, SECTOR)
            if vd[0] == 255:
                break
            if vd[1:6] != b"CD001":
                raise ValueError(f"{path}: not an ISO 9660 image")
            if vd[0] == 1 and root is None:
                root, self.joliet = vd[156:190], False
            elif vd[0] == 2 and vd[88:91] in (b"%/@", b"%/C", b"%/E"):
                root, self.joliet = vd[156:190], True
        if root is None:
            raise ValueError(f"{path}: no volume descriptor")
        self.files = {}
        self._walk(struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0], "")

    def read(self, lba, size):
        self.f.seek(lba * SECTOR)
        return self.f.read(size)

    def _walk(self, lba, size, prefix):
        data = self.read(lba, size)
        pos = 0
        while pos < len(data):
            n = data[pos]
            if n == 0:  # records do not cross sectors: skip to the next one
                pos = (pos // SECTOR + 1) * SECTOR
                continue
            rec = data[pos:pos + n]
            pos += n
            extent, length, flags, name_len = struct.unpack_from("<I", rec, 2)[0], struct.unpack_from("<I", rec, 10)[0], rec[25], rec[32]
            raw = rec[33:33 + name_len]
            if raw in (b"\0", b"\1"):
                continue
            name = raw.decode("utf-16-be") if self.joliet else raw.decode("ascii")
            name = name.split(";")[0].rstrip(".")
            if flags & 2:
                self._walk(extent, length, prefix + name + "/")
            else:
                self.files[(prefix + name).lower()] = (prefix + name, extent, length)

    def copy(self, key, dst):
        """Streams one file to dst, skipped when dst already has the same size."""
        _, lba, length = self.files[key]
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.exists() and dst.stat().st_size == length:
            return
        self.f.seek(lba * SECTOR)
        with open(dst, "wb") as out:
            left = length
            while left:
                chunk = self.f.read(min(left, 1 << 22))
                out.write(chunk)
                left -= len(chunk)


def resource_files(iso):
    """lower-case ISO key -> path relative to the game folder, for the files the game uses"""
    out = {}
    for key, (name, _, _) in iso.files.items():
        if not key.startswith("resource/") or key == "resource/appname.ini":
            continue
        if key.startswith(TRANSLATION):
            if key != APPNAME_EN:
                out[key] = "lang/it/Focom Translation/" + name[len(TRANSLATION):]
            continue
        if key.count("/") == 1 and Path(key).name not in RUNTIME:
            continue  # Focom.exe 1.0, setup DLL, 16-bit Miles: not used
        out[key] = name
    return out


def unpack_patch(patch, out):
    """Focom.exe and fcv1p1.rpk from the 1.1 update (a scrambled cabinet, see lec_unpack.py)."""
    with tempfile.TemporaryDirectory(dir=ROOT / "scratch") as tmp:
        cab = Path(tmp) / "patch.cab"
        lec_unpack.unpack(patch, cab)
        subprocess.run(["expand", str(cab), "-F:*", tmp], check=True, stdout=subprocess.DEVNULL)
        for name, dst in (("Focom.exe", "Resource/Focom.exe"), ("fcv1p1.rpk", "Resource/forcecommand/fcv1p1.rpk")):
            src = next(Path(tmp).rglob(name))
            (out / dst).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, out / dst)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cd1", type=Path, default=DEFAULT_CD1)
    ap.add_argument("--cd2", type=Path, default=DEFAULT_CD2)
    ap.add_argument("--patch", type=Path, default=DEFAULT_PATCH)
    ap.add_argument("--out", type=Path, default=ROOT / "game")
    args = ap.parse_args()
    out = args.out
    (ROOT / "scratch").mkdir(exist_ok=True)

    count = 0
    for disc in (Iso(args.cd1), Iso(args.cd2)):
        for key, rel in resource_files(disc).items():
            disc.copy(key, out / rel)
            count += 1
    cd1 = Iso(args.cd1)
    cd1.copy("resource/appname.ini", out / "lang/it/appname.ini")
    cd1.copy(APPNAME_EN, out / "lang/en/appname.ini")
    for name in TRANSLATION_EN:
        cd1.copy(TRANSLATION + name, out / "lang/en/Focom Translation" / name)
    unpack_patch(args.patch, out)
    print(f"{out}: {count} files from the discs, Focom.exe and fcv1p1.rpk from the 1.1 update")


if __name__ == "__main__":
    sys.exit(main())
