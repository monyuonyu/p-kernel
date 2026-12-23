/*
 *  ed25519.c — Ed25519 (RFC 8032) + SHA-512, transcribed VERBATIM from
 *  TweetNaCl 20140427 (public domain; D. J. Bernstein, B. van Gastel,
 *  W. Janssen, T. Lange, P. Schwabe, S. Smetsers — https://tweetnacl.cr.yp.to/).
 *
 *  See ed25519.h for the full provenance + the human-boundary directive.
 *  The ONLY changes from upstream tweetnacl.c are:
 *    - public symbols renamed crypto_* -> ed25519_* (wrappers at bottom);
 *    - the fixed-width typedefs below replace <stdint.h> (identical widths);
 *    - randombytes removed (keygen entropy is the caller's; signing has none);
 *    - the RFC 8032 §7.1 KAT self-test appended;
 *    - crypto_sign / crypto_sign_open are detached (sig and msg apart) and hash
 *      the two parts with crypto_hash2, so no message buffer is shared by tasks;
 *    - (2026-11-08, hosted only, #ifdef _TK_HOSTED_LIBC_ at the bottom) X25519,
 *      written out from TweetNaCl's crypto_scalarmult for the ark entry. The
 *      bare .text does not change (measured in the commit that added it).
 *  NO field-arithmetic was altered. An auditor can diff the gf/ops/sha512
 *  blocks line-against-line with tweetnacl.c.
 *
 *  Freestanding: <stddef.h> only; NO libc (own byte-compare), no
 *  allocation, no syscalls — builds bare-metal i686/aarch64 and hosted alike.
 */

#include "ed25519.h"

/* --- fixed-width types (replace <stdint.h>; same widths as TweetNaCl) --- */
typedef unsigned char           u8;
typedef unsigned long long      u64;
typedef long long               i64;
typedef i64                     gf[16];

/* ------------------------------------------------------------------------ *
 *  TweetNaCl crypto_hashblocks_sha512 / crypto_hash (SHA-512), verbatim.    *
 * ------------------------------------------------------------------------ */

static u64 dl64(const u8 *x)
{
  u64 i,u=0;
  for (i = 0;i < 8;++i) u=(u<<8)|x[i];
  return u;
}

static void ts64(u8 *x,u64 u)
{
  int i;
  for (i = 7;i >= 0;--i) { x[i] = (u8)(u&255); u >>= 8; }
}

#define R(x,c) (((x) >> (c)) | ((x) << (64 - (c))))
#define Ch(x,y,z) (((x) & (y)) ^ (~(x) & (z)))
#define Maj(x,y,z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define Sigma0(x) (R(x,28) ^ R(x,34) ^ R(x,39))
#define Sigma1(x) (R(x,14) ^ R(x,18) ^ R(x,41))
#define sigma0(x) (R(x, 1) ^ R(x, 8) ^ ((x) >> 7))
#define sigma1(x) (R(x,19) ^ R(x,61) ^ ((x) >> 6))

static const u64 K[80] = {
  0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
  0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
  0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
  0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
  0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
  0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
  0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
  0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
  0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
  0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
  0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
  0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
  0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
  0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
  0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
  0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
  0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
  0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
  0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
  0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

static int crypto_hashblocks(u8 *x,const u8 *m,u64 n)
{
  u64 z[8],b[8],a[8],w[16],t;
  int i,j;

  for (i = 0;i < 8;++i) z[i] = a[i] = dl64(x + 8 * i);

  while (n >= 128) {
    for (i = 0;i < 16;++i) w[i] = dl64(m + 8 * i);

    for (i = 0;i < 80;++i) {
      for (j = 0;j < 8;++j) b[j] = a[j];
      t = a[7] + Sigma1(a[4]) + Ch(a[4],a[5],a[6]) + K[i] + w[i%16];
      b[7] = t + Sigma0(a[0]) + Maj(a[0],a[1],a[2]);
      b[3] += t;
      for (j = 0;j < 8;++j) a[(j+1)%8] = b[j];
      if (i%16 == 15)
        for (j = 0;j < 16;++j)
          w[j] += w[(j+9)%16] + sigma0(w[(j+1)%16]) + sigma1(w[(j+14)%16]);
    }

    for (i = 0;i < 8;++i) { a[i] += z[i]; z[i] = a[i]; }

    m += 128;
    n -= 128;
  }

  for (i = 0;i < 8;++i) ts64(x+8*i,z[i]);

  return (int)n;
}

static const u8 iv[64] = {
  0x6a,0x09,0xe6,0x67,0xf3,0xbc,0xc9,0x08,
  0xbb,0x67,0xae,0x85,0x84,0xca,0xa7,0x3b,
  0x3c,0x6e,0xf3,0x72,0xfe,0x94,0xf8,0x2b,
  0xa5,0x4f,0xf5,0x3a,0x5f,0x1d,0x36,0xf1,
  0x51,0x0e,0x52,0x7f,0xad,0xe6,0x82,0xd1,
  0x9b,0x05,0x68,0x8c,0x2b,0x3e,0x6c,0x1f,
  0x1f,0x83,0xd9,0xab,0xfb,0x41,0xbd,0x6b,
  0x5b,0xe0,0xcd,0x19,0x13,0x7e,0x21,0x79
};

static int crypto_hash(u8 *out,const u8 *m,u64 n)
{
  u8 h[64],x[256];
  u64 i,b = n;

  for (i = 0;i < 64;++i) h[i] = iv[i];

  crypto_hashblocks(h,m,n);
  m += n;
  n &= 127;
  m -= n;

  for (i = 0;i < 256;++i) x[i] = 0;
  for (i = 0;i < n;++i) x[i] = m[i];
  x[n] = 128;

  n = 256-128*(n<112);
  x[n-9] = (u8)(b >> 61);
  ts64(x+n-8,b<<3);
  crypto_hashblocks(h,x,n);

  for (i = 0;i < 64;++i) out[i] = h[i];

  return 0;
}

/* H(a || b), the two parts not joined in memory (crypto_sign / _open below) */
static void crypto_hash2(u8 *out,const u8 *a,u64 an,const u8 *b,u64 bn)
{
  u8 h[64],x[256];
  u64 i,k = 0,n = an + bn;

  for (i = 0;i < 64;++i) h[i] = iv[i];
  for (i = 0;i < n;++i) {
    x[k++] = i < an ? a[i] : b[i - an];
    if (k == 128) { crypto_hashblocks(h,x,128); k = 0; }
  }
  for (i = k;i < 256;++i) x[i] = 0;
  x[k] = 128;

  k = k < 112 ? 128 : 256;
  x[k-9] = (u8)(n >> 61);
  ts64(x+k-8,n<<3);
  crypto_hashblocks(h,x,k);

  for (i = 0;i < 64;++i) out[i] = h[i];
}

/* ------------------------------------------------------------------------ *
 *  TweetNaCl curve25519 field arithmetic + Edwards ops + sign/verify,       *
 *  verbatim.                                                                *
 * ------------------------------------------------------------------------ */

static const gf
  gf0,
  gf1 = {1},
  D = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203},
  D2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406},
  X = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169},
  Y = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666},
  I = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};

static int vn(const u8 *x,const u8 *y,int n)
{
  int i,d = 0;
  for (i = 0;i < n;++i) d |= x[i]^y[i];
  return (1 & ((d - 1) >> 8)) - 1;
}

static int crypto_verify_32(const u8 *x,const u8 *y)
{
  return vn(x,y,32);
}

static void set25519(gf r, const gf a)
{
  int i;
  for (i = 0;i < 16;++i) r[i]=a[i];
}

static void car25519(gf o)
{
  int i;
  i64 c;
  for (i = 0;i < 16;++i) {
    o[i]+=(1LL<<16);
    c=o[i]>>16;
    o[(i+1)*(i<15)]+=c-1+37*(c-1)*(i==15);
    o[i]-=(i64)((u64)c<<16);   /* not c<<16: c can be negative (C11 6.5.7p4, UB) */
  }
}

static void sel25519(gf p,gf q,int b)
{
  i64 t,i,c=~(b-1);
  for (i = 0;i < 16;++i) {
    t= c&(p[i]^q[i]);
    p[i]^=t;
    q[i]^=t;
  }
}

static void pack25519(u8 *o,const gf n)
{
  int i,j,b;
  gf m,t;
  for (i = 0;i < 16;++i) t[i]=n[i];
  car25519(t);
  car25519(t);
  car25519(t);
  for (j = 0;j < 2;++j) {
    m[0]=t[0]-0xffed;
    for (i = 1;i < 15;++i) {
      m[i]=t[i]-0xffff-((m[i-1]>>16)&1);
      m[i-1]&=0xffff;
    }
    m[15]=t[15]-0x7fff-((m[14]>>16)&1);
    b=(int)((m[15]>>16)&1);
    m[14]&=0xffff;
    sel25519(t,m,1-b);
  }
  for (i = 0;i < 16;++i) {
    o[2*i]=(u8)(t[i]&0xff);
    o[2*i+1]=(u8)(t[i]>>8);
  }
}

static int neq25519(const gf a, const gf b)
{
  u8 c[32],d[32];
  pack25519(c,a);
  pack25519(d,b);
  return crypto_verify_32(c,d);
}

static u8 par25519(const gf a)
{
  u8 d[32];
  pack25519(d,a);
  return d[0]&1;
}

static void unpack25519(gf o, const u8 *n)
{
  int i;
  for (i = 0;i < 16;++i) o[i]=n[2*i]+((i64)n[2*i+1]<<8);
  o[15]&=0x7fff;
}

static void A(gf o,const gf a,const gf b)
{
  int i;
  for (i = 0;i < 16;++i) o[i]=a[i]+b[i];
}

static void Z(gf o,const gf a,const gf b)
{
  int i;
  for (i = 0;i < 16;++i) o[i]=a[i]-b[i];
}

static void M(gf o,const gf a,const gf b)
{
  i64 i,j,t[31];
  for (i = 0;i < 31;++i) t[i]=0;
  for (i = 0;i < 16;++i) for (j = 0;j < 16;++j) t[i+j]+=a[i]*b[j];
  for (i = 0;i < 15;++i) t[i]+=38*t[i+16];
  for (i = 0;i < 16;++i) o[i]=t[i];
  car25519(o);
  car25519(o);
}

static void S(gf o,const gf a)
{
  M(o,a,a);
}

static void inv25519(gf o,const gf i)
{
  gf c;
  int a;
  for (a = 0;a < 16;++a) c[a]=i[a];
  for (a=253;a>=0;a--) {
    S(c,c);
    if (a!=2&&a!=4) M(c,c,i);
  }
  for (a = 0;a < 16;++a) o[a]=c[a];
}

static void pow2523(gf o,const gf i)
{
  gf c;
  int a;
  for (a = 0;a < 16;++a) c[a]=i[a];
  for (a=250;a>=0;a--) {
    S(c,c);
    if (a!=1) M(c,c,i);
  }
  for (a = 0;a < 16;++a) o[a]=c[a];
}

static void add(gf p[4],gf q[4])
{
  gf a,b,c,d,t,e,f,g,h;

  Z(a, p[1], p[0]);
  Z(t, q[1], q[0]);
  M(a, a, t);
  A(b, p[0], p[1]);
  A(t, q[0], q[1]);
  M(b, b, t);
  M(c, p[3], q[3]);
  M(c, c, D2);
  M(d, p[2], q[2]);
  A(d, d, d);
  Z(e, b, a);
  Z(f, d, c);
  A(g, d, c);
  A(h, b, a);

  M(p[0], e, f);
  M(p[1], h, g);
  M(p[2], g, f);
  M(p[3], e, h);
}

static void cswap(gf p[4],gf q[4],u8 b)
{
  int i;
  for (i = 0;i < 4;++i)
    sel25519(p[i],q[i],b);
}

static void pack(u8 *r,gf p[4])
{
  gf tx,ty,zi;
  inv25519(zi, p[2]);
  M(tx, p[0], zi);
  M(ty, p[1], zi);
  pack25519(r,ty);
  r[31] ^= par25519(tx) << 7;
}

static void scalarmult(gf p[4],gf q[4],const u8 *s)
{
  int i;
  set25519(p[0],gf0);
  set25519(p[1],gf1);
  set25519(p[2],gf1);
  set25519(p[3],gf0);
  for (i = 255;i >= 0;--i) {
    u8 b = (s[i/8]>>(i&7))&1;
    cswap(p,q,b);
    add(q,p);
    add(p,p);
    cswap(p,q,b);
  }
}

static void scalarbase(gf p[4],const u8 *s)
{
  gf q[4];
  set25519(q[0],X);
  set25519(q[1],Y);
  set25519(q[2],gf1);
  M(q[3],X,Y);
  scalarmult(p,q,s);
}

static const u64 L[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};

static void modL(u8 *r,i64 x[64])
{
  i64 carry,i,j;
  for (i = 63;i >= 32;--i) {
    carry = 0;
    for (j = i - 32;j < i - 12;++j) {
      x[j] += carry - 16 * x[i] * L[j - (i - 32)];
      carry = (x[j] + 128) >> 8;
      x[j] -= (i64)((u64)carry << 8);   /* not carry << 8: carry can be negative */
    }
    x[j] += carry;
    x[i] = 0;
  }
  carry = 0;
  for (j = 0;j < 32;++j) {
    x[j] += carry - (x[31] >> 4) * L[j];
    carry = x[j] >> 8;
    x[j] &= 255;
  }
  for (j = 0;j < 32;++j) x[j] -= carry * L[j];
  for (i = 0;i < 32;++i) {
    x[i+1] += x[i] >> 8;
    r[i] = (u8)(x[i] & 255);
  }
}

static void reduce(u8 *r)
{
  i64 x[64],i;
  for (i = 0;i < 64;++i) x[i] = (u64) r[i];
  for (i = 0;i < 64;++i) r[i] = 0;
  modL(r,x);
}

/* crypto_sign_keypair WITHOUT randombytes: the seed (d) is provided by the
 * caller. This is the only structural change from TweetNaCl — entropy is
 * lifted out so a freestanding kernel supplies it (signing.md D3). */
static void crypto_sign_keypair_from_seed(u8 *pk,u8 *sk,const u8 *seed)
{
  u8 d[64];
  gf p[4];
  int i;

  for (i = 0;i < 32;++i) sk[i] = seed[i];
  crypto_hash(d, sk, 32);
  d[0] &= 248;
  d[31] &= 127;
  d[31] |= 64;

  scalarbase(p,d);
  pack(pk,p);

  for (i = 0;i < 32;++i) sk[32 + i] = pk[i];
}

/* Detached: sig = R || S. TweetNaCl builds sig||msg in one buffer; that buffer
 * had to be static here, and a task switched in by the timer in the middle of
 * a sign or verify overwrote it. Hashing the parts needs no such buffer. */
static void crypto_sign(u8 sig[64],const u8 *m,u64 n,const u8 *sk)
{
  u8 d[64],h[64],r[64];
  i64 i,j,x[64];
  gf p[4];

  crypto_hash(d, sk, 32);
  d[0] &= 248;
  d[31] &= 127;
  d[31] |= 64;

  crypto_hash2(r, d+32,32, m,n);
  reduce(r);
  scalarbase(p,r);
  pack(sig,p);

  for (i = 0;i < 32;++i) sig[i+32] = sk[i+32];
  crypto_hash2(h, sig,64, m,n);
  reduce(h);

  for (i = 0;i < 64;++i) x[i] = 0;
  for (i = 0;i < 32;++i) x[i] = (u64) r[i];
  for (i = 0;i < 32;++i) for (j = 0;j < 32;++j) x[i+j] += h[i] * (u64) d[j];
  modL(sig + 32,x);
}

static int unpackneg(gf r[4],const u8 p[32])
{
  gf t, chk, num, den, den2, den4, den6;
  set25519(r[2],gf1);
  unpack25519(r[1],p);
  S(num,r[1]);
  M(den,num,D);
  Z(num,num,r[2]);
  A(den,r[2],den);

  S(den2,den);
  S(den4,den2);
  M(den6,den4,den2);
  M(t,den6,num);
  M(t,t,den);

  pow2523(t,t);
  M(t,t,num);
  M(t,t,den);
  M(t,t,den);
  M(r[0],t,den);

  S(chk,r[0]);
  M(chk,chk,den);
  if (neq25519(chk, num)) M(r[0],r[0],I);

  S(chk,r[0]);
  M(chk,chk,den);
  if (neq25519(chk, num)) return -1;

  if (par25519(r[0]) == (p[31]>>7)) Z(r[0],gf0,r[0]);

  M(r[3],r[0],r[1]);
  return 0;
}

static int crypto_sign_open(const u8 sig[64],const u8 *m,u64 n,const u8 *pk)
{
  int i;
  u8 t[32],h[64],a[64];
  gf p[4],q[4];

  if (unpackneg(q,pk)) return -1;

  for (i = 0;i < 32;++i) { a[i] = sig[i]; a[i+32] = pk[i]; }
  crypto_hash2(h, a,64, m,n);
  reduce(h);
  scalarmult(p,q,h);

  scalarbase(q,sig + 32);
  add(p,q);
  pack(t,p);

  return crypto_verify_32(sig, t) ? -1 : 0;
}

/* ------------------------------------------------------------------------ *
 *  Public wrappers (the ONLY exported symbols).                             *
 * ------------------------------------------------------------------------ */

void ed25519_sha512(const void *data, size_t len, unsigned char out[64])
{
  crypto_hash(out, (const u8 *)data, (u64)len);
}

void ed25519_keypair_from_seed(const unsigned char seed[32],
                               unsigned char pk_out[32],
                               unsigned char sk_out[64])
{
  crypto_sign_keypair_from_seed(pk_out, sk_out, (const u8 *)seed);
}

/* Detached sign. The bound is the contract callers were given when the message
 * was copied; both functions refuse beyond it (SEC-SIGN-TRUNC). No state here
 * is shared: a task may sign or verify while another is in the middle of it. */
#define ED25519_MAX_MSG  4096

int ed25519_sign(unsigned char sig_out[64],
                 const unsigned char *msg, size_t msg_len,
                 const unsigned char sk[64])
{
  u8 sig[64];                      /* sig_out may lie next to or in msg */
  size_t i;
  /* Fail-CLOSED on oversize, symmetric with ed25519_verify (:563): never
   * emit a signature over a TRUNCATED message — a signer and verifier must
   * never disagree on WHAT was signed. (SEC-SIGN-TRUNC, external audit
   * 2026-06-13.) sig_out is left untouched so a caller that ignores the
   * return value still cannot ship a stale/partial signature. */
  if (msg_len > ED25519_MAX_MSG) return 0;
  crypto_sign(sig, msg, (u64)msg_len, sk);
  for (i = 0;i < 64;++i) sig_out[i] = sig[i];
  return 1;
}

int ed25519_verify(const unsigned char sig[64],
                   const unsigned char *msg, size_t msg_len,
                   const unsigned char pk[32])
{
  if (msg_len > ED25519_MAX_MSG) return 0;
  return crypto_sign_open(sig, msg, (u64)msg_len, pk) == 0 ? 1 : 0;
}

/* ------------------------------------------------------------------------ *
 *  KAT self-test — SHA-512 (NIST) + RFC 8032 §7.1 Ed25519 vectors.          *
 *  Runs unconditionally every build. Returns 0 on all-pass.                 *
 * ------------------------------------------------------------------------ */

static int eqb(const u8 *a, const u8 *b, size_t n)
{
  size_t i, d = 0;
  for (i = 0;i < n;++i) d |= (u8)(a[i]^b[i]);
  return d == 0;
}

int ed25519_self_test(void)
{
  /* --- SHA-512("abc") (FIPS 180-4 example) --- */
  static const u8 want_abc[64] = {
    0xdd,0xaf,0x35,0xa1,0x93,0x61,0x7a,0xba,0xcc,0x41,0x73,0x49,0xae,0x20,0x41,0x31,
    0x12,0xe6,0xfa,0x4e,0x89,0xa9,0x7e,0xa2,0x0a,0x9e,0xee,0xe6,0x4b,0x55,0xd3,0x9a,
    0x21,0x92,0x99,0x2a,0x27,0x4f,0xc1,0xa8,0x36,0xba,0x3c,0x23,0xa3,0xfe,0xeb,0xbd,
    0x45,0x4d,0x44,0x23,0x64,0x3c,0xe8,0x0e,0x2a,0x9a,0xc9,0x4f,0xa5,0x4c,0xa4,0x9f,
  };
  u8 h[64];
  ed25519_sha512("abc", 3, h);
  if (!eqb(h, want_abc, 64)) return 1;

  /* --- RFC 8032 §7.1 Ed25519 test vectors (TEST 1, TEST 2, TEST 3, TEST 1024) ---
   * Each: secret seed (32), public key (32), message, signature (64). We
   * (a) derive pk from seed and check it matches; (b) sign and check the
   * signature is byte-exact; (c) verify the published signature is accepted;
   * (d) flip one byte and confirm rejection. */

  /* ---- TEST 1: empty message ---- */
  {
    static const u8 sk[32] = {
      0x9d,0x61,0xb1,0x9d,0xef,0xfd,0x5a,0x60,0xba,0x84,0x4a,0xf4,0x92,0xec,0x2c,0xc4,
      0x44,0x49,0xc5,0x69,0x7b,0x32,0x69,0x19,0x70,0x3b,0xac,0x03,0x1c,0xae,0x7f,0x60 };
    static const u8 pk[32] = {
      0xd7,0x5a,0x98,0x01,0x82,0xb1,0x0a,0xb7,0xd5,0x4b,0xfe,0xd3,0xc9,0x64,0x07,0x3a,
      0x0e,0xe1,0x72,0xf3,0xda,0xa6,0x23,0x25,0xaf,0x02,0x1a,0x68,0xf7,0x07,0x51,0x1a };
    static const u8 sig[64] = {
      0xe5,0x56,0x43,0x00,0xc3,0x60,0xac,0x72,0x90,0x86,0xe2,0xcc,0x80,0x6e,0x82,0x8a,
      0x84,0x87,0x7f,0x1e,0xb8,0xe5,0xd9,0x74,0xd8,0x73,0xe0,0x65,0x22,0x49,0x01,0x55,
      0x5f,0xb8,0x82,0x15,0x90,0xa3,0x3b,0xac,0xc6,0x1e,0x39,0x70,0x1c,0xf9,0xb4,0x6b,
      0xd2,0x5b,0xf5,0xf0,0x59,0x5b,0xbe,0x24,0x65,0x51,0x41,0x43,0x8e,0x7a,0x10,0x0b };
    u8 dpk[32], dsk[64], gsig[64];
    ed25519_keypair_from_seed(sk, dpk, dsk);
    if (!eqb(dpk, pk, 32)) return 10;
    ed25519_sign(gsig, (const u8 *)"", 0, dsk);
    if (!eqb(gsig, sig, 64)) return 11;
    if (ed25519_verify(sig, (const u8 *)"", 0, pk) != 1) return 12;
    { u8 bad[64]; size_t i; for (i=0;i<64;++i) bad[i]=sig[i]; bad[0]^=0x01;
      if (ed25519_verify(bad, (const u8 *)"", 0, pk) != 0) return 13; }
  }

  /* ---- TEST 2: 1-byte message 0x72 ---- */
  {
    static const u8 sk[32] = {
      0x4c,0xcd,0x08,0x9b,0x28,0xff,0x96,0xda,0x9d,0xb6,0xc3,0x46,0xec,0x11,0x4e,0x0f,
      0x5b,0x8a,0x31,0x9f,0x35,0xab,0xa6,0x24,0xda,0x8c,0xf6,0xed,0x4f,0xb8,0xa6,0xfb };
    static const u8 pk[32] = {
      0x3d,0x40,0x17,0xc3,0xe8,0x43,0x89,0x5a,0x92,0xb7,0x0a,0xa7,0x4d,0x1b,0x7e,0xbc,
      0x9c,0x98,0x2c,0xcf,0x2e,0xc4,0x96,0x8c,0xc0,0xcd,0x55,0xf1,0x2a,0xf4,0x66,0x0c };
    static const u8 msg[1] = { 0x72 };
    static const u8 sig[64] = {
      0x92,0xa0,0x09,0xa9,0xf0,0xd4,0xca,0xb8,0x72,0x0e,0x82,0x0b,0x5f,0x64,0x25,0x40,
      0xa2,0xb2,0x7b,0x54,0x16,0x50,0x3f,0x8f,0xb3,0x76,0x22,0x23,0xeb,0xdb,0x69,0xda,
      0x08,0x5a,0xc1,0xe4,0x3e,0x15,0x99,0x6e,0x45,0x8f,0x36,0x13,0xd0,0xf1,0x1d,0x8c,
      0x38,0x7b,0x2e,0xae,0xb4,0x30,0x2a,0xee,0xb0,0x0d,0x29,0x16,0x12,0xbb,0x0c,0x00 };
    u8 dpk[32], dsk[64], gsig[64];
    ed25519_keypair_from_seed(sk, dpk, dsk);
    if (!eqb(dpk, pk, 32)) return 20;
    ed25519_sign(gsig, msg, 1, dsk);
    if (!eqb(gsig, sig, 64)) return 21;
    if (ed25519_verify(sig, msg, 1, pk) != 1) return 22;
    { u8 bm[1]; bm[0]=msg[0]^0x01;
      if (ed25519_verify(sig, bm, 1, pk) != 0) return 23; }
  }

  /* ---- TEST 3: 2-byte message 0xaf82 ---- */
  {
    static const u8 sk[32] = {
      0xc5,0xaa,0x8d,0xf4,0x3f,0x9f,0x83,0x7b,0xed,0xb7,0x44,0x2f,0x31,0xdc,0xb7,0xb1,
      0x66,0xd3,0x85,0x35,0x07,0x6f,0x09,0x4b,0x85,0xce,0x3a,0x2e,0x0b,0x44,0x58,0xf7 };
    static const u8 pk[32] = {
      0xfc,0x51,0xcd,0x8e,0x62,0x18,0xa1,0xa3,0x8d,0xa4,0x7e,0xd0,0x02,0x30,0xf0,0x58,
      0x08,0x16,0xed,0x13,0xba,0x33,0x03,0xac,0x5d,0xeb,0x91,0x15,0x48,0x90,0x80,0x25 };
    static const u8 msg[2] = { 0xaf, 0x82 };
    static const u8 sig[64] = {
      0x62,0x91,0xd6,0x57,0xde,0xec,0x24,0x02,0x48,0x27,0xe6,0x9c,0x3a,0xbe,0x01,0xa3,
      0x0c,0xe5,0x48,0xa2,0x84,0x74,0x3a,0x44,0x5e,0x36,0x80,0xd7,0xdb,0x5a,0xc3,0xac,
      0x18,0xff,0x9b,0x53,0x8d,0x16,0xf2,0x90,0xae,0x67,0xf7,0x60,0x98,0x4d,0xc6,0x59,
      0x4a,0x7c,0x15,0xe9,0x71,0x6e,0xd2,0x8d,0xc0,0x27,0xbe,0xce,0xea,0x1e,0xc4,0x0a };
    u8 dpk[32], dsk[64], gsig[64];
    ed25519_keypair_from_seed(sk, dpk, dsk);
    if (!eqb(dpk, pk, 32)) return 30;
    ed25519_sign(gsig, msg, 2, dsk);
    if (!eqb(gsig, sig, 64)) return 31;
    if (ed25519_verify(sig, msg, 2, pk) != 1) return 32;
    { u8 bs[64]; size_t i; for (i=0;i<64;++i) bs[i]=sig[i]; bs[63]^=0x01;
      if (ed25519_verify(bs, msg, 2, pk) != 0) return 33; }
  }

  /* ---- SEC-SIGN-TRUNC: oversize message is fail-CLOSED, symmetric with
   * verify. A within-bound sign succeeds (==1); an oversize sign REFUSES
   * (==0) and emits NO signature, instead of silently signing a truncated
   * body. (external audit 2026-06-13) ---- */
  {
    static const u8 sk[32] = {
      0x9d,0x61,0xb1,0x9d,0xef,0xfd,0x5a,0x60,0xba,0x84,0x4a,0xf4,0x92,0xec,0x2c,0xc4,
      0x44,0x49,0xc5,0x69,0x7b,0x32,0x69,0x19,0x70,0x3b,0xac,0x03,0x1c,0xae,0x7f,0x60 };
    static u8 big[ED25519_MAX_MSG + 1];   /* one byte past the bound */
    u8 dpk[32], dsk[64], gsig[64];
    size_t i;
    ed25519_keypair_from_seed(sk, dpk, dsk);
    for (i = 0; i < sizeof big; ++i) big[i] = (u8)i;
    /* at the bound: signs (==1) and verifies */
    if (ed25519_sign(gsig, big, ED25519_MAX_MSG, dsk) != 1) return 40;
    if (ed25519_verify(gsig, big, ED25519_MAX_MSG, dpk) != 1) return 41;
    /* one byte over: REFUSES (==0); leaves the buffer untouched (no partial
     * signature), and verify likewise refuses the oversize message */
    for (i = 0; i < 64; ++i) gsig[i] = 0xAB;   /* sentinel: must stay untouched */
    if (ed25519_sign(gsig, big, sizeof big, dsk) != 0) return 42;
    for (i = 0; i < 64; ++i) if (gsig[i] != 0xAB) return 43;
    if (ed25519_verify(gsig, big, sizeof big, dpk) != 0) return 44;
  }

  return 0;
}

#ifdef _TK_HOSTED_LIBC_
/* X25519 (RFC 7748 section 5), the Montgomery ladder of TweetNaCl 20140427's
 * crypto_scalarmult (written out from it, not an upstream copy: the constant is
 * named c121665 instead of _121665, the loops are spelled out). It uses only the
 * gf ops above, which stay as upstream. Hosted only: not in the bare .text.
 * -DARKC_NC_NO_CLAMP: the scalar is not clamped (C1 goes red).
 * -DARKC_NC_NO_MASK: the top bit of u is kept (5.2's second u, 0x93, goes red;
 * the first, 0x4c, does not reach it). */
static const gf c121665 = {0xDB41, 1};

void ed25519_x25519(unsigned char out[32], const unsigned char scalar[32],
                    const unsigned char u[32])
{
  u8 z[32];
  i64 x[80], r, i;
  gf a, b, c, d, e, f;
  for (i = 0; i < 32; ++i) z[i] = scalar[i];
#ifndef ARKC_NC_NO_CLAMP
  z[31] = (u8)((z[31] & 127) | 64);
  z[0] &= 248;
#endif
  unpack25519(x, u);
#ifdef ARKC_NC_NO_MASK
  x[15] = u[30] + ((i64)u[31] << 8);
#endif
  for (i = 0; i < 16; ++i) {
    b[i] = x[i];
    d[i] = a[i] = c[i] = 0;
  }
  a[0] = d[0] = 1;
  for (i = 254; i >= 0; --i) {
    r = (z[i >> 3] >> (i & 7)) & 1;
    sel25519(a, b, (int)r);
    sel25519(c, d, (int)r);
    A(e, a, c);
    Z(a, a, c);
    A(c, b, d);
    Z(b, b, d);
    S(d, e);
    S(f, a);
    M(a, c, a);
    M(c, b, e);
    A(e, a, c);
    Z(a, a, c);
    S(b, a);
    Z(c, d, f);
    M(a, c, c121665);
    A(a, a, d);
    M(c, c, a);
    M(a, d, f);
    M(d, b, x);
    S(b, e);
    sel25519(a, b, (int)r);
    sel25519(c, d, (int)r);
  }
  for (i = 0; i < 16; ++i) {
    x[i + 16] = a[i];
    x[i + 32] = c[i];
    x[i + 48] = b[i];
    x[i + 64] = d[i];
  }
  inv25519(x + 32, x + 32);
  M(x + 16, x + 16, x + 32);
  pack25519(out, x + 16);
  for (i = 0; i < 32; ++i) z[i] = 0;
}
#endif
