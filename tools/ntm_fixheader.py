import sys, hashlib, struct
def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc
def ntm_install(app, code):
    h = bytearray(app)
    h[0x0C:0x10] = code.encode()
    tid_low = int.from_bytes(code.encode(), 'big')
    h[0x230:0x234] = struct.pack('<I', tid_low)
    h[0x234:0x238] = struct.pack('<I', 0x00030004)
    h[0x15E:0x160] = struct.pack('<H', crc16(h[:0x15E]))
    h[0xF80+0x6C:0xF80+0x80] = hashlib.sha1(h[:0xE00]).digest()
    return bytes(h)
if __name__ == '__main__':
    src, code, out = sys.argv[1], sys.argv[2], sys.argv[3]
    r = ntm_install(open(src,'rb').read(), code)
    if len(sys.argv) > 4 and sys.argv[4] == '--compare':
        o = open(out,'rb').read(); print('identical' if o == r else 'DIFFERENT')
    else:
        open(out,'wb').write(r)
