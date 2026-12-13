"""Write the decrypted, decompressed PE image of a XEX2 file.

Usage: python xex_image.py <file.xex> <image_out> [xex.h]

Handles normal (retail AES) or no encryption with basic or no compression,
which is what Burnout CRASH! uses. The retail key is read from XenonUtils'
xex.h so it is not duplicated here.
"""
import re
import struct
import sys
from pathlib import Path

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

DEFAULT_XEX_H = Path(__file__).resolve().parents[1] / 'XenonRecomp' / 'XenonUtils' / 'xex.h'


def retail_key(xex_h):
    text = Path(xex_h).read_text()
    m = re.search(r'Xex2RetailKey\[16\]\s*=\s*\{([^}]*)\}', text)
    return bytes(int(x, 16) for x in m.group(1).split(','))


def aes_cbc_decrypt(key, data):
    data = data[:len(data) & ~15]
    d = Cipher(algorithms.AES(key), modes.CBC(bytes(16))).decryptor()
    return d.update(data) + d.finalize()


def main():
    xex_path, out_path = sys.argv[1], sys.argv[2]
    xex_h = sys.argv[3] if len(sys.argv) > 3 else DEFAULT_XEX_H
    d = open(xex_path, 'rb').read()
    magic, flags, header_size, _, sec_off, nopt = struct.unpack('>4sIIIII', d[:24])
    assert magic == b'XEX2', magic
    opts = {}
    for i in range(nopt):
        key, val = struct.unpack('>II', d[24 + i * 8:32 + i * 8])
        opts[key] = val

    image_size, = struct.unpack('>I', d[sec_off + 4:sec_off + 8])
    load_addr, = struct.unpack('>I', d[sec_off + 0x110:sec_off + 0x114])
    aes_key = d[sec_off + 0x150:sec_off + 0x160]

    ff = opts[0x000003FF]
    info_size, enc, comp = struct.unpack('>IHH', d[ff:ff + 8])
    payload = d[header_size:]
    if enc == 1:
        session_key = aes_cbc_decrypt(retail_key(xex_h), aes_key)
        payload = aes_cbc_decrypt(session_key, payload)
    elif enc != 0:
        sys.exit('unknown encryption %d' % enc)

    if comp == 0:
        image = payload[:image_size]
    elif comp == 1:
        out = bytearray()
        src = 0
        for i in range((info_size - 8) // 8):
            ds, zs = struct.unpack('>II', d[ff + 8 + i * 8:ff + 16 + i * 8])
            out += payload[src:src + ds]
            out += bytes(zs)
            src += ds
        image = bytes(out)
    else:
        sys.exit('compression %d (LZX) not handled here; use XexInfo' % comp)

    if image[:2] != b'MZ':
        sys.exit('decryption failed: image does not start with MZ')
    if len(image) < image_size:
        image += bytes(image_size - len(image))
    Path(out_path).write_bytes(image[:image_size])
    print('%s: base=0x%08X size=0x%X -> %s' % (xex_path, load_addr, image_size, out_path))


if __name__ == '__main__':
    main()
