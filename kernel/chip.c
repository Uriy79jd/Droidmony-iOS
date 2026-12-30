/* The secrets of this device's security chip (Droidmony's Chip.kt): made once, on the device, the first time HarmonyOS starts, and never replaced
 * or taken from another one. HUKS' key engine and user authentication (chip/, built from OpenHarmony's public sources) read them under
 * /dev/msh_tee/<service>/, which the kernel keeps in ROOT/.chip (vfs.c: /dev itself is emptied at every start).
 *   huks/root      32 random bytes: the root key every stored key is wrapped with
 *   huks/token, user_auth/token   64 random bytes, the same in both: the key that signs "this user has just proved who they are"
 *   huks/<name>.der, .key  the attestation chain: an RSA root, CA and device certificate, and an ECC root, anonymous CA and service certificate.
 * The certificates are Droidmony's own and say so in every name ("msh software attestation (not a Huawei device)"); the private keys of the
 * certifying steps are thrown away. Making keys and signatures is the platform's (Security.framework on iOS, OpenSSL on the Linux test machine:
 * k_port_chip_*); the certificates are written here in DER, as Chip.kt and Der.kt write them. */
#include "kernel.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define WHO "msh software attestation (not a Huawei device)"
typedef struct { uint8_t *p; size_t n; } buf;

static buf cat(int count, const buf *parts) {
    size_t n = 0; for (int i = 0; i < count; i++) n += parts[i].n;
    buf b = { malloc(n + 1), n }; size_t at = 0;
    for (int i = 0; i < count; i++) { if (parts[i].n) memcpy(b.p + at, parts[i].p, parts[i].n); at += parts[i].n; }
    return b;
}
static buf tlv_n(int tag, int count, const buf *parts) {
    buf body = cat(count, parts); uint8_t h[6]; size_t k = 0; h[k++] = (uint8_t)tag;
    if (body.n < 128) h[k++] = (uint8_t)body.n;
    else { int bytes = body.n > 0xFFFFFF ? 4 : body.n > 0xFFFF ? 3 : body.n > 0xFF ? 2 : 1; h[k++] = (uint8_t)(0x80 | bytes); for (int i = bytes - 1; i >= 0; i--) h[k++] = (uint8_t)(body.n >> (8 * i)); }
    buf o = { malloc(k + body.n + 1), k + body.n }; memcpy(o.p, h, k); if (body.n) memcpy(o.p + k, body.p, body.n); free(body.p); return o;
}
/* Every part handed in is freed: the writing below reads like Der.kt's nesting. */
static buf tlv_v(int tag, int count, ...) {
    buf parts[12]; va_list a; va_start(a, count); for (int i = 0; i < count; i++) parts[i] = va_arg(a, buf); va_end(a);
    buf o = tlv_n(tag, count, parts); for (int i = 0; i < count; i++) free(parts[i].p); return o;
}
#define seq(...) tlv_v(0x30, NARGS(__VA_ARGS__), __VA_ARGS__)
#define NARGS(...) NARGS_(__VA_ARGS__, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define NARGS_(a, b, c, d, e, f, g, h, i, j, k, l, n, ...) n
static buf raw(const void *p, size_t n) { buf b = { malloc(n + 1), n }; if (n) memcpy(b.p, p, n); return b; }
static buf prim(int tag, const void *p, size_t n) { return tlv_v(tag, 1, raw(p, n)); }
static buf octets(buf b) { return tlv_v(4, 1, b); }
static buf utf8(const char *s) { return prim(12, s, strlen(s)); }
static buf yes(void) { return prim(1, "\xff", 1); }
static buf null_(void) { return prim(5, "", 0); }
/* an unsigned big-endian number as INTEGER: no leading zeroes but one where the top bit is set */
static buf integer(const uint8_t *p, size_t n) {
    while (n > 1 && !p[0]) p++, n--;
    if (p[0] & 0x80) { uint8_t *q = malloc(n + 1); q[0] = 0; memcpy(q + 1, p, n); buf r = prim(2, q, n + 1); free(q); return r; }
    return prim(2, p, n);
}
static buf bits(buf b, int unused) { uint8_t u = (uint8_t)unused; return tlv_v(3, 2, raw(&u, 1), b); }
static buf oid(const char *s) {
    unsigned long v[16]; int k = 0; for (const char *c = s; *c && k < 16; ) { v[k++] = strtoul(c, (char **)&c, 10); if (*c == '.') c++; }
    uint8_t o[64]; size_t n = 0;
    for (int i = 1; i < k; i++) {
        unsigned long x = i == 1 ? v[0] * 40 + v[1] : v[i];      /* the first two parts make one number */
        uint8_t t[10]; int m = 0; do { t[m++] = x & 127; x >>= 7; } while (x);
        while (m--) o[n++] = (uint8_t)(t[m] | (m ? 128 : 0));
    }
    return prim(6, o, n);
}
static buf when(time_t t) {
    struct tm g; gmtime_r(&t, &g); char s[24];
    if (g.tm_year + 1900 < 2050) { strftime(s, sizeof s, "%y%m%d%H%M%SZ", &g); return prim(0x17, s, strlen(s)); }
    strftime(s, sizeof s, "%Y%m%d%H%M%SZ", &g); return prim(0x18, s, strlen(s));
}

/* SHA-1, for the number of a key as OpenSSL makes it (FIPS 180-4) */
static void sha1(const uint8_t *m, size_t n, uint8_t out[20]) {
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    size_t total = ((n + 8) / 64 + 1) * 64; uint8_t *b = calloc(1, total); memcpy(b, m, n); b[n] = 0x80;
    uint64_t bitlen = (uint64_t)n * 8; for (int i = 0; i < 8; i++) b[total - 1 - i] = (uint8_t)(bitlen >> (8 * i));
#define ROL(x, c) (((x) << (c)) | ((x) >> (32 - (c))))
    for (size_t at = 0; at < total; at += 64) {
        uint32_t w[80]; for (int i = 0; i < 16; i++) w[i] = (uint32_t)b[at + 4 * i] << 24 | (uint32_t)b[at + 4 * i + 1] << 16 | (uint32_t)b[at + 4 * i + 2] << 8 | b[at + 4 * i + 3];
        for (int i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) f = (bb & c) | (~bb & d), k = 0x5A827999; else if (i < 40) f = bb ^ c ^ d, k = 0x6ED9EBA1;
            else if (i < 60) f = (bb & c) | (bb & d) | (c & d), k = 0x8F1BBCDC; else f = bb ^ c ^ d, k = 0xCA62C1D6;
            uint32_t t = ROL(a, 5) + f + e + k + w[i]; e = d, d = c, c = ROL(bb, 30), bb = a, a = t;
        }
        h[0] += a, h[1] += bb, h[2] += c, h[3] += d, h[4] += e;
    }
#undef ROL
    for (int i = 0; i < 5; i++) for (int j = 0; j < 4; j++) out[4 * i + j] = (uint8_t)(h[i] >> (24 - 8 * j));
    free(b);
}
/* reads one DER header at p: where the contents start and how long they are */
static bool der_at(const uint8_t *p, size_t room, size_t *start, size_t *len) {
    if (room < 2) return false;
    size_t l = p[1], s = 2;
    if (l & 0x80) { int k = l & 127; if (k > 4 || room < 2 + (size_t)k) return false; l = 0; for (int i = 0; i < k; i++) l = l << 8 | p[2 + i]; s = 2 + k; }
    if (s + l > room) return false;
    *start = s, *len = l; return true;
}
/* SHA-1 of the bits of the public key in a SubjectPublicKeyInfo */
static bool key_id(buf spki, uint8_t out[20]) {
    size_t s, l, s2, l2; if (!der_at(spki.p, spki.n, &s, &l)) return false;
    const uint8_t *in = spki.p + s; size_t room = l;
    if (!der_at(in, room, &s2, &l2)) return false;              /* AlgorithmIdentifier */
    in += s2 + l2, room -= s2 + l2;
    if (!room || in[0] != 3 || !der_at(in, room, &s2, &l2) || l2 < 1) return false;
    sha1(in + s2 + 1, l2 - 1, out); return true;
}

static buf name(const char *cn) { return seq(tlv_v(0x31, 1, seq(oid("2.5.4.10"), utf8(WHO))), tlv_v(0x31, 1, seq(oid("2.5.4.3"), utf8(cn)))); }

typedef struct { k_chip_key k; buf spki; int kind; } pair;
static bool make(int kind, pair *p, buf *priv) {
    uint8_t s[1200], v[2400]; size_t sn = sizeof s, vn = sizeof v;
    if (!k_port_chip_key(kind, &p->k, s, &sn, v, &vn)) return false;
    p->spki = raw(s, sn), p->kind = kind;
    if (priv) *priv = raw(v, vn);
    return true;
}
/* The private keys in the old forms OpenSSL writes: RSA as PKCS#1 (the platform's own), ECC (P-256) as SEC1 from its 32-byte number */
static buf sec1(pair *p, buf scalar) {
    size_t n = p->spki.n; const uint8_t *pt = p->spki.p + n - 65;        /* the uncompressed point closes a P-256 SubjectPublicKeyInfo */
    uint8_t one = 1;
    return seq(prim(2, &one, 1), octets(scalar), tlv_v(0xa0, 1, oid("1.2.840.10045.3.1.7")), tlv_v(0xa1, 1, bits(raw(pt, 65), 0)));
}

static buf certificate(const char *cn, buf key, const char *issuer, pair *by, bool root, int days) {
    bool ec = by->kind != K_CHIP_RSA, big = by->kind == K_CHIP_P384;
    #define HOW() (!ec ? seq(oid("1.2.840.113549.1.1.11"), null_()) : seq(oid(big ? "1.2.840.10045.4.3.3" : "1.2.840.10045.4.3.2")))
    time_t from = time(NULL) - 60, to = from + (time_t)days * 86400;
    uint8_t kid[20], bid[20]; key_id(key, kid); key_id(by->spki, bid);
    uint8_t ku = 6;
    buf ext[4]; int ne = 0;
    ext[ne++] = seq(oid("2.5.29.19"), yes(), octets(seq(yes())));
    ext[ne++] = seq(oid("2.5.29.15"), yes(), octets(bits(raw(&ku, 1), 1)));
    ext[ne++] = seq(oid("2.5.29.14"), octets(octets(raw(kid, 20))));
    if (!root) ext[ne++] = seq(oid("2.5.29.35"), octets(seq(prim(0x80, bid, 20))));
    buf exts = tlv_n(0x30, ne, ext); for (int i = 0; i < ne; i++) free(ext[i].p);
    uint8_t serial[15]; k_port_random(serial, sizeof serial); serial[0] = (serial[0] & 0x3F) | 0x40;   /* 119 bits, the highest set */
    uint8_t two = 2;
    buf body = seq(tlv_v(0xa0, 1, prim(2, &two, 1)), integer(serial, sizeof serial), HOW(), name(issuer), seq(when(from), when(to)), name(cn),
                   raw(key.p, key.n), tlv_v(0xa3, 1, exts));
    uint8_t sig[1024]; size_t sn = sizeof sig;
    if (!k_port_chip_sign(&by->k, by->kind, body.p, body.n, sig, &sn)) { free(body.p); return (buf){ 0 }; }
    return seq(body, HOW(), bits(raw(sig, sn), 0));
    #undef HOW
}

static bool put(const char *dir, const char *n, buf b) {
    char p[1200]; snprintf(p, sizeof p, "%s/%s", dir, n);
    int f = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); if (f < 0) return false;
    bool ok = b.p && write(f, b.p, b.n) == (ssize_t)b.n; fsync(f); close(f); free(b.p); return ok;
}

static void rmtree(const char *d) {
    const char *sub[] = { "huks", "user_auth", "pin_auth" }; char p[1200];
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "%s/%s", d, sub[i]); DIR *x = opendir(p); struct dirent *e;
        if (x) { while ((e = readdir(x))) if (e->d_name[0] != '.') { char q[1500]; snprintf(q, sizeof q, "%s/%s", p, e->d_name); unlink(q); } closedir(x); }
        rmdir(p);
    }
    rmdir(d);
}

/* Makes ROOT/.chip if it is not there. False only if it could not be made; the boot goes on without (HUKS then refuses, as on a phone without a chip). */
bool droidmony_chip(const char *root) {
    char dir[1100], t[1100]; snprintf(dir, sizeof dir, "%s/.chip", root); snprintf(t, sizeof t, "%s/.chip.new", root);
    struct stat s; if (!stat(dir, &s)) return true;
    rmtree(t);
    char h[1200], p[1200];
    if (mkdir(t, 0700)) return false;
    snprintf(h, sizeof h, "%s/huks", t); mkdir(h, 0700); snprintf(p, sizeof p, "%s/user_auth", t); mkdir(p, 0700); snprintf(p, sizeof p, "%s/pin_auth", t); mkdir(p, 0700);
    uint8_t key[32], token[64]; k_port_random(key, 32); k_port_random(token, 64);
    bool ok = put(h, "root", raw(key, 32)) && put(h, "token", raw(token, 64));
    snprintf(p, sizeof p, "%s/user_auth", t); ok = ok && put(p, "token", raw(token, 64));
    memset(key, 0, sizeof key), memset(token, 0, sizeof token);
    pair root_, ca, dev, aroot, aca, adev; buf dkey = { 0 }, acakey = { 0 }, adevkey = { 0 };
    ok = ok && make(K_CHIP_RSA, &root_, NULL) && make(K_CHIP_RSA, &ca, NULL) && make(K_CHIP_RSA, &dev, &dkey)
            && make(K_CHIP_P384, &aroot, NULL) && make(K_CHIP_P256, &aca, &acakey) && make(K_CHIP_P256, &adev, &adevkey);
    if (ok) {
        const char *R = "msh Attestation Root", *C = "msh Attestation CA", *AR = "msh ECC Attestation Root", *AC = "msh ECC Anonymous Attestation CA";
        ok = put(h, "root.der", certificate(R, root_.spki, R, &root_, true, 7300)) && put(h, "ca.der", certificate(C, ca.spki, R, &root_, false, 7200))
          && put(h, "device.der", certificate("msh Software Device", dev.spki, C, &ca, false, 7200))
          && put(h, "anon_root.der", certificate(AR, aroot.spki, AR, &aroot, true, 7300)) && put(h, "anon_ca.der", certificate(AC, aca.spki, AR, &aroot, false, 7200))
          && put(h, "anon_dev.der", certificate("msh Attestation Service", adev.spki, AC, &aca, false, 7200))
          && put(h, "device.key", dkey) && put(h, "anon_ca.key", sec1(&aca, acakey)) && put(h, "anon_dev.key", sec1(&adev, adevkey));
        dkey.p = acakey.p = adevkey.p = NULL;
        pair *all[] = { &root_, &ca, &dev, &aroot, &aca, &adev };
        for (int i = 0; i < 6; i++) { k_port_chip_free(&all[i]->k); free(all[i]->spki.p); }
    }
    free(dkey.p), free(acakey.p), free(adevkey.p);
    if (!ok || rename(t, dir)) { rmtree(t); k_say("chip: the security chip's secrets could not be made"); return false; }
    k_say("chip: this device's security chip was made (%s)", dir);
    return true;
}
