#define ROTR(x,n) (((x) >> (n)) | ((x) << (32 - (n))))
#define CH(x,y,z) (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x,y,z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x) (ROTR(x,2) ^ ROTR(x,13) ^ ROTR(x,22))
#define EP1(x) (ROTR(x,6) ^ ROTR(x,11) ^ ROTR(x,25))
#define SIG0(x) (ROTR(x,7) ^ ROTR(x,18) ^ ((x) >> 3))
#define SIG1(x) (ROTR(x,17) ^ ROTR(x,19) ^ ((x) >> 10))
static const uint32_t K[64] = {
0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
void block(uint32_t *s, const uint8_t *d)
{
    uint32_t a,b,c,dd,e,f,g,h,t1,t2,m[64]; int i, j;
    for (i = 0, j = 0; i < 16; ++i, j += 4) m[i] = (d[j] << 24) | (d[j+1] << 16) | (d[j+2] << 8) | d[j+3];
    for (; i < 64; ++i) m[i] = SIG1(m[i-2]) + m[i-7] + SIG0(m[i-15]) + m[i-16];
    a=s[0];b=s[1];c=s[2];dd=s[3];e=s[4];f=s[5];g=s[6];h=s[7];
    for (i = 0; i < 64; ++i) { t1 = h + EP1(e) + CH(e,f,g) + K[i] + m[i]; t2 = EP0(a) + MAJ(a,b,c); h=g; g=f; f=e; e=dd+t1; dd=c; c=b; b=a; a=t1+t2; }
    s[0]+=a;s[1]+=b;s[2]+=c;s[3]+=dd;s[4]+=e;s[5]+=f;s[6]+=g;s[7]+=h;
}
uint8_t buf[4096];
int main(void)
{
    uint32_t st[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    int n = 3000; for (int i = 0; i < n; i++) buf[i] = i * 7;
    buf[n] = 0x80; int tot = (n + 9 + 63) / 64 * 64; uint32_t bits = n * 8;
    for (int i = 0; i < 4; i++) buf[tot - 1 - i] = bits >> (8 * i);
    for (int i = 0; i < tot; i += 64) block(st, buf + i);
    for (int i = 0; i < 8; i++) printf("%08x", st[i]);
    printf("\n");
    return 0;
}
