import sys, hashlib, struct
def make_tmd(app_bytes):
    t = bytearray(0x208)
    t[0x18C:0x190] = app_bytes[0x234:0x238][::-1]   # bswap of LE u32 -> BE
    t[0x190:0x194] = app_bytes[0x0C:0x10]
    t[0x198:0x19A] = app_bytes[0x10:0x12]
    for i in range(0x10): t[0x1AA+i] = 0x80
    t[0x1DE:0x1E0] = b'\x00\x01'
    t[0x1EA:0x1EC] = b'\x00\x01'
    t[0x1F0:0x1F4] = struct.pack('>I', len(app_bytes))
    t[0x1F4:0x208] = hashlib.sha1(app_bytes).digest()
    return bytes(t)
if __name__ == '__main__':
    app = open(sys.argv[1],'rb').read()
    out = make_tmd(app)
    if len(sys.argv) > 2 and sys.argv[2] == '--compare':
        old = open(sys.argv[3],'rb').read()
        diff = [hex(i) for i in range(0x208) if old[i]!=out[i]]
        print('identical' if not diff else f'differs at {len(diff)} bytes: {diff[:12]}')
    else:
        open(sys.argv[2],'wb').write(out)
