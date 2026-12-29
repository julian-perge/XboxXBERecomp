import struct

DXT1, DXT3, DXT5 = 0x0C, 0x0E, 0x0F
A8R8G8B8, X8R8G8B8 = 0x06, 0x07


def title_image(code: int, width: int, height: int, pixels: bytes) -> bytes:
    size = (width.bit_length() - 1) << 20 | (height.bit_length() - 1) << 24
    header = struct.pack("<4s7I", b"XPR0", 32 + len(pixels), 32, 0x40001, 0, 0, code << 8 | size, 0)
    return header + pixels


def xbe(section: bytes | None, name: bytes = b"$$XTIMAGE") -> bytes:
    base, entry_key, thunk_key = 0x10000, 0xA8FC57AB, 0x5B6D40B6
    image = bytearray(0x1000)
    image[:4] = b"XBEH"
    fields = {0x104: base, 0x108: 0x1000, 0x10C: 0x2000, 0x118: base + 0x200}
    fields |= {0x128: base ^ entry_key, 0x158: base ^ thunk_key}
    if section is not None:
        fields |= {0x11C: 1, 0x120: base + 0x400}
        fields |= {0x404: base + 0x1000, 0x408: len(section), 0x40C: 0x1000}
        fields |= {0x410: len(section), 0x414: base + 0x500}
        image[0x500 : 0x500 + len(name)] = name
    for at, value in fields.items():
        struct.pack_into("<I", image, at, value)
    return bytes(image) + (section or b"")
