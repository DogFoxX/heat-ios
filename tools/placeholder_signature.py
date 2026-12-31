"""Give an iOS executable an ad-hoc signature that carries entitlements.

It is not valid for installing. Signing apps replace it, but many only ask Apple for the
entitlements they find in the signature they replace. The layout follows xnu's cs_blobs.h.
"""
import hashlib
from pathlib import Path
import plistlib
import struct

PAGE = 4096
LC_SEGMENT_64, LC_CODE_SIGNATURE = 0x19, 0x1D


def blob(magic, body=b""):
    return struct.pack(">II", magic, 8 + len(body)) + body


def der(tag, body):
    size = len(body)
    length = bytes([size]) if size < 128 else bytes([0x82]) + size.to_bytes(2, "big")
    return bytes([tag]) + length + body


def der_entitlements(names):
    pairs = b"".join(der(0x30, der(0x0C, name.encode()) + der(0x01, b"\xff")) for name in sorted(names))
    return der(0x70, der(0x02, b"\x01") + der(0xB0, pairs))


def load_commands(data):
    magic, _, _, _, count = struct.unpack_from("<5I", data)
    if magic != 0xFEEDFACF:
        raise ValueError("not a 64-bit Mach-O file")
    at = 32
    for _ in range(count):
        command, size = struct.unpack_from("<II", data, at)
        yield command, at
        at += size


def sign(path, identifier, names):
    """names: entitlements to set to true."""
    data = bytearray(Path(path).read_bytes())
    signature = linkedit = text_size = None
    for command, at in load_commands(data):
        if command == LC_CODE_SIGNATURE:
            signature = at
        elif command == LC_SEGMENT_64:
            name = bytes(data[at + 8:at + 24]).rstrip(b"\0")
            if name == b"__LINKEDIT":
                linkedit = at
            elif name == b"__TEXT":
                text_size = struct.unpack_from("<Q", data, at + 48)[0]
    if signature is None or linkedit is None or text_size is None:
        raise ValueError("the linker left no signature to replace")
    limit = struct.unpack_from("<I", data, signature + 8)[0]
    del data[limit:]

    # Special slots, by number: 2 requirements, 5 entitlements, 7 the same in DER.
    special = {2: blob(0xFADE0C01, struct.pack(">I", 0)),
               5: blob(0xFADE7171, plistlib.dumps({name: True for name in sorted(names)})),
               7: blob(0xFADE7172, der_entitlements(names))}
    slots = max(special)
    pages = (limit + PAGE - 1) // PAGE
    ident = identifier.encode() + b"\0"
    header = 88
    hashes_at = header + len(ident) + 32 * slots
    directory_size = hashes_at + 32 * pages
    others = {**special, 0x10000: blob(0xFADE0B01)}
    size = 12 + 8 * (1 + len(others)) + directory_size + sum(map(len, others.values()))
    size = (size + 15) & ~15

    # The sizes are in the hashed part of the file, so they are set first.
    struct.pack_into("<I", data, signature + 12, size)
    file_offset = struct.unpack_from("<Q", data, linkedit + 40)[0]
    file_size = limit + size - file_offset
    struct.pack_into("<Q", data, linkedit + 32, (file_size + 0x3FFF) & ~0x3FFF)
    struct.pack_into("<Q", data, linkedit + 48, file_size)

    directory = struct.pack(">9I4B4I4Q", 0xFADE0C02, directory_size, 0x20400, 0x2, hashes_at, header, slots, pages,
                            limit, 32, 2, 0, 12, 0, 0, 0, 0, 0, 0, text_size, 1) + ident
    for slot in range(slots, 0, -1):
        directory += hashlib.sha256(special[slot]).digest() if slot in special else bytes(32)
    for at in range(0, limit, PAGE):
        directory += hashlib.sha256(data[at:at + PAGE]).digest()

    blobs = [(0, directory), *others.items()]
    index, body, at = b"", b"", 12 + 8 * len(blobs)
    for slot, content in blobs:
        index += struct.pack(">II", slot, at + len(body))
        body += content
    whole = struct.pack(">III", 0xFADE0CC0, at + len(body), len(blobs)) + index + body
    Path(path).write_bytes(bytes(data) + whole.ljust(size, b"\0"))
