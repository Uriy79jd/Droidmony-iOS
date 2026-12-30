/* The security chip's keys on iOS (chip.c): Security.framework makes them on the device and signs with them; they never leave the app's own
 * folder (ROOT/.chip). The keys are made as plain, non-permanent keys: what HarmonyOS needs is the bytes, as a phone's chip would hold them. */
#ifdef __APPLE__
#include "kernel.h"
#include <Security/Security.h>
#include <stdio.h>

void k_port_random(void *p, size_t n) { if (SecRandomCopyBytes(kSecRandomDefault, n, p) != errSecSuccess) arc4random_buf(p, n); }

/* DER pieces for the SubjectPublicKeyInfo around what Security.framework gives (RSA: PKCS#1 RSAPublicKey; ECC: the point 04|X|Y) */
static size_t hdr(uint8_t *o, int tag, size_t n) { size_t k = 0; o[k++] = (uint8_t)tag; if (n < 128) o[k++] = (uint8_t)n; else if (n < 256) o[k++] = 0x81, o[k++] = (uint8_t)n; else o[k++] = 0x82, o[k++] = (uint8_t)(n >> 8), o[k++] = (uint8_t)n; return k; }
static bool spki_of(int kind, const uint8_t *pub, size_t n, uint8_t *out, size_t *room) {
    static const uint8_t rsa[] = { 0x30, 0x0d, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01, 0x05, 0x00 };
    static const uint8_t p256[] = { 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07 };
    static const uint8_t p384[] = { 0x30, 0x10, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06, 0x05, 0x2b, 0x81, 0x04, 0x00, 0x22 };
    const uint8_t *alg = kind == K_CHIP_RSA ? rsa : kind == K_CHIP_P256 ? p256 : p384;
    size_t an = kind == K_CHIP_RSA ? sizeof rsa : kind == K_CHIP_P256 ? sizeof p256 : sizeof p384;
    uint8_t bh[6], sh[6]; size_t bk = hdr(bh, 3, n + 1), body = an + bk + 1 + n, sk = hdr(sh, 0x30, body);
    if (sk + body > *room) return false;
    size_t at = 0; memcpy(out, sh, sk); at += sk; memcpy(out + at, alg, an); at += an; memcpy(out + at, bh, bk); at += bk; out[at++] = 0; memcpy(out + at, pub, n); at += n;
    *room = at; return true;
}

bool k_port_chip_key(int kind, k_chip_key *k, uint8_t *spki, size_t *spki_len, uint8_t *priv, size_t *priv_len) {
    int bits = kind == K_CHIP_RSA ? 2048 : kind == K_CHIP_P256 ? 256 : 384;
    CFNumberRef size = CFNumberCreate(NULL, kCFNumberIntType, &bits);
    const void *keys[] = { kSecAttrKeyType, kSecAttrKeySizeInBits }, *vals[] = { kind == K_CHIP_RSA ? kSecAttrKeyTypeRSA : kSecAttrKeyTypeECSECPrimeRandom, size };
    CFDictionaryRef a = CFDictionaryCreate(NULL, keys, vals, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFErrorRef e = NULL; SecKeyRef key = SecKeyCreateRandomKey(a, &e);
    CFRelease(a), CFRelease(size);
    if (!key) { if (e) CFRelease(e); return false; }
    SecKeyRef pub = SecKeyCopyPublicKey(key);
    CFDataRef pd = pub ? SecKeyCopyExternalRepresentation(pub, NULL) : NULL, sd = SecKeyCopyExternalRepresentation(key, NULL);
    bool ok = pd && sd && spki_of(kind, CFDataGetBytePtr(pd), (size_t)CFDataGetLength(pd), spki, spki_len);
    if (ok) {
        const uint8_t *s = CFDataGetBytePtr(sd); size_t n = (size_t)CFDataGetLength(sd);
        if (kind == K_CHIP_RSA) { ok = n <= *priv_len; if (ok) memcpy(priv, s, n), *priv_len = n; }       /* PKCS#1 RSAPrivateKey already */
        else { size_t f = (size_t)bits / 8; ok = n == 1 + 3 * f && f <= *priv_len; if (ok) memcpy(priv, s + 1 + 2 * f, f), *priv_len = f; }   /* 04|X|Y|K */
    }
    if (pd) CFRelease(pd);
    if (sd) CFRelease(sd);
    if (pub) CFRelease(pub);
    if (!ok) { CFRelease(key); return false; }
    k->h = (void *)key; return true;
}
bool k_port_chip_sign(k_chip_key *k, int kind, const uint8_t *msg, size_t len, uint8_t *sig, size_t *sig_len) {
    SecKeyAlgorithm how = kind == K_CHIP_RSA ? kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA256 : kind == K_CHIP_P256 ? kSecKeyAlgorithmECDSASignatureMessageX962SHA256 : kSecKeyAlgorithmECDSASignatureMessageX962SHA384;
    CFDataRef m = CFDataCreate(NULL, msg, (CFIndex)len), s = SecKeyCreateSignature((SecKeyRef)k->h, how, m, NULL);
    CFRelease(m);
    if (!s) return false;
    size_t n = (size_t)CFDataGetLength(s); bool ok = n <= *sig_len;
    if (ok) memcpy(sig, CFDataGetBytePtr(s), n), *sig_len = n;
    CFRelease(s); return ok;
}
void k_port_chip_free(k_chip_key *k) { if (k->h) CFRelease((SecKeyRef)k->h); k->h = NULL; }
#endif
