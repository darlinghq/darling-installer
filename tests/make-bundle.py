#!/usr/bin/env python3
"""Writes a minimal bundle-format package (odc cpio payload plus BOM) for the host tests.

make-bundle.py OUT.pkg IDENTIFIER INSTALL_LOCATION [--file PATH]... [--dir MODE:PATH]... [--link PATH:TARGET]...
               [--bom PATH]...

--file adds a payload file (mode 0644) without entries for its parent directories.
--dir adds a payload directory entry with an octal mode.
--link adds a payload symlink.
--bom adds a BOM entry as a ':'-separated chain of names; a trailing ':' marks a directory.
"""
import gzip
import os
import plistlib
import struct
import sys


def cpio(files):
    out = b""
    for name, mode, data in files + [("TRAILER!!!", 0, b"")]:
        raw = name.encode() + b"\0"
        out += ("070707%06o%06o%06o%06o%06o%06o%06o%011o%06o%011o"
                % (0, 0, mode, 0, 0, 1, 0, 0, len(raw), len(data))).encode() + raw + data
    return out


def bom(entries):
    """entries: (parent id, item id, name, is directory)"""
    blocks = [b""]

    def block(data):
        blocks.append(data)
        return len(blocks) - 1

    records = b""
    for parent, item, name, is_dir in sorted(entries, key=lambda e: e[0]):
        path = block(struct.pack(">BBHHIIIIBIIc", 2 if is_dir else 1, 0, 0, 0o755, 0, 0, 0, 0, 1, 0, 0, b"\0"))
        leaf = block(struct.pack(">II", item, path))
        key = block(struct.pack(">I", parent) + name.encode() + b"\0")
        records += struct.pack(">II", leaf, key)
    node = block(struct.pack(">HHII", 1, len(entries), 0, 0) + records)
    tree = block(struct.pack(">IIIIIB", 0x74726565, 1, node, 4096, len(entries), 0))

    body, locators, offset = b"", [], 32
    for data in blocks:
        locators.append((offset, len(data)))
        body += data
        offset += len(data)
    table = struct.pack(">I", len(blocks)) + b"".join(struct.pack(">II", *loc) for loc in locators)
    toc = struct.pack(">IIB", 1, tree, 5) + b"Paths"
    header = b"BOMStore" + struct.pack(">IIIIII", 1, len(blocks), offset, len(table),
                                       offset + len(table), len(toc))
    return header + body + table + toc


def main():
    out, identifier, location = sys.argv[1:4]
    files, entries, ids = [], [(0, 1, ".", True)], {(): 1}
    args = sys.argv[4:]
    for option, value in zip(args[::2], args[1::2]):
        if option == "--file":
            files.append((value, 0o100644, b"payload\n"))
        elif option == "--dir":
            mode, path = value.split(":", 1)
            files.append((path, 0o40000 | int(mode, 8), b""))
        elif option == "--link":
            path, target = value.split(":", 1)
            files.append((path, 0o120755, target.encode()))
        elif option == "--bom":
            parts = value.rstrip(":").split(":")
            for depth in range(1, len(parts) + 1):
                chain = tuple(parts[:depth])
                if chain not in ids:
                    ids[chain] = len(ids) + 1
                    entries.append((ids[chain[:-1]], ids[chain], chain[-1],
                                    depth < len(parts) or value.endswith(":")))
        else:
            sys.exit("unknown option " + option)

    os.makedirs(out + "/Contents")
    with open(out + "/Contents/Info.plist", "wb") as f:
        plistlib.dump({"CFBundleIdentifier": identifier, "CFBundleShortVersionString": "1",
                       "IFPkgFlagDefaultLocation": location}, f)
    with open(out + "/Contents/Archive.pax.gz", "wb") as f:
        f.write(gzip.compress(cpio(files)))
    with open(out + "/Contents/Archive.bom", "wb") as f:
        f.write(bom(entries))


main()
