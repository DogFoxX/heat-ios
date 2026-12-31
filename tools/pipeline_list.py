"""Put the lists of Metal programs and pipelines that phones recorded together for the app.

On the phone: cache/pipelines.bin in Heat's folder (src/runtime/gpu/pipeline_list.h). Put it at the
project's root as pipelines.bin, or as pipelines-<anything>.bin, or name it (or a folder with several) as
game.pipelines in toolchain.yml; build_ipa.py runs this. What was
added stays in out/pipelines.bin, so the files at the root can be replaced by newer ones. The PC finds
more in recordings and in runs of the game (src/pc/pipeline_finder.h), which go to out/pipelines. All
of them hold the game's shaders: git-ignored, not to be published.

    python tools/pipeline_list.py [--translator]    puts them together, or says the translator's number
"""
import hashlib
import struct
import sys
import zlib

import config

root = config.root
MAGIC, VERSION = b"HEATPIPE", 1
OUT = root / "out/pipelines.bin"


def translator():
    """A number for what makes the programs' texts. Texts of another one would never be asked for."""
    digest = hashlib.sha256()
    for file in sorted((root / "src/runtime/gcn").iterdir()):
        digest.update(file.read_bytes().replace(b"\r\n", b"\n"))
    return int.from_bytes(digest.digest()[:4], "little")


def read(file):
    """(kind, hash) -> record. None: another version's or translator's."""
    data = file.read_bytes()
    if data[:8] != MAGIC or struct.unpack_from("<II", data, 8) != (VERSION, translator()):
        return None
    records, at = {}, 16
    while at + 24 <= len(data):
        kind, _, stored, _, key = struct.unpack_from("<IIIIQ", data, at)
        end = at + 24 + stored
        if end > len(data):
            break  # cut off: the app was closed while it wrote
        records.setdefault((kind, key), packed(data[at:end]))
        at = end
    return records


def packed(record):
    """The PC does not pack what it writes."""
    kind, packing, stored, size, key = struct.unpack_from("<IIIIQ", record)
    if packing or size < 256:
        return record
    pack = zlib.compressobj(9, zlib.DEFLATED, -15)
    data = pack.compress(record[24:]) + pack.flush()
    return struct.pack("<IIIIQ", kind, 1, len(data), size, key) + data


def merge():
    all_records = {}
    given = config.path("game.pipelines")
    given = sorted(given.glob("pipelines*.bin")) if given and given.is_dir() else [given] if given else []
    for file in dict.fromkeys([OUT, *sorted(root.glob("pipelines*.bin")), *sorted((root / "out/pipelines").glob("*.bin")), *given]):
        if not file.is_file():
            continue
        records = read(file)
        if records is None:
            print(f"{file.name}: of another translator or version, left out")
            continue
        before = len(all_records)
        all_records = {**records, **all_records}
        print(f"{file.name}: {len(records)} records, {len(all_records) - before} new")
    if not all_records:
        return None
    # Programs first: pipelines name them.
    body = b"".join(all_records[key] for key in sorted(all_records))
    OUT.write_bytes(MAGIC + struct.pack("<II", VERSION, translator()) + body)
    kinds = [sum(kind == k for kind, _ in all_records) for k in (1, 2, 3)]
    print(f"{OUT.name}: {kinds[0]} programs, {kinds[1]} pipelines for draws, {kinds[2]} for dispatches, {len(body) >> 10} KiB")
    return OUT


if __name__ == "__main__":
    if "--translator" in sys.argv:
        print(translator())
    else:
        merge()
