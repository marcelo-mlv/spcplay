#!/usr/bin/env python3
"""Copies songs/**/*.spc into the web site folder and writes library.txt.

library.txt format (tab separated, one record per line):
  G<TAB>game name
  T<TAB>url<TAB>title<TAB>length_ms
"""
import os
import shutil
import sys
import urllib.parse


def id666_length_ms(data: bytes) -> int:
    if len(data) < 0x100 or data[0x23] != 26:
        return 0
    secs, fade = data[0xA9:0xAC], data[0xAC:0xB1]
    def digits(b):
        s = b.split(b"\0")[0].strip()
        return s.decode() if s.isdigit() else None
    s, f = digits(secs), digits(fade)
    if s is not None:  # text ID666
        return int(s) * 1000
    # binary ID666
    return int.from_bytes(data[0xA9:0xAC], "little") * 1000


def main(src: str, out: str) -> None:
    lines = []
    for game_dir in sorted(os.listdir(src)):
        gpath = os.path.join(src, game_dir)
        if not os.path.isdir(gpath):
            continue
        tracks = sorted(f for f in os.listdir(gpath) if f.lower().endswith(".spc"))
        if not tracks:
            continue
        game = game_dir.replace(" (EMU).zophar", "").replace(".zophar", "")
        lines.append(f"G\t{game}")
        os.makedirs(os.path.join(out, "songs", game_dir), exist_ok=True)
        for t in tracks:
            shutil.copy2(os.path.join(gpath, t), os.path.join(out, "songs", game_dir, t))
            with open(os.path.join(gpath, t), "rb") as fh:
                length = id666_length_ms(fh.read(0x100))
            url = "songs/" + urllib.parse.quote(game_dir) + "/" + urllib.parse.quote(t)
            title = os.path.splitext(t)[0].replace("\t", " ")
            lines.append(f"T\t{url}\t{title}\t{length}")
    with open(os.path.join(out, "library.txt"), "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    print(f"library: {sum(1 for l in lines if l[0] == 'T')} tracks in "
          f"{sum(1 for l in lines if l[0] == 'G')} games -> {out}")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "songs", sys.argv[2] if len(sys.argv) > 2 else "build-web/site")
