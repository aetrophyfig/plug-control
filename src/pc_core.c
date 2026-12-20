/* Plug Control - platform-neutral helpers. See pc_core.h. */
#include "pc_core.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>

/* ---------- sbuf ---------- */
void sb_init(sbuf *b) { b->data = NULL; b->len = b->cap = 0; b->oom = 0; }
void sb_free(sbuf *b) { free(b->data); sb_init(b); }
void sb_clear(sbuf *b) { b->len = 0; if (b->data) b->data[0] = 0; }
static int sb_grow(sbuf *b, size_t extra) {
    if (b->oom) return 0;
    if (b->len + extra + 1 <= b->cap) return 1;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->len + extra + 1) {
        if (nc > ((size_t)-1) / 2) { b->oom = 1; return 0; }
        nc *= 2;
    }
    char *p = (char *)realloc(b->data, nc);
    if (!p) { b->oom = 1; return 0; }
    b->data = p; b->cap = nc;
    return 1;
}
void sb_add(sbuf *b, const char *s, size_t n) {
    if (!n) { if (!b->data && sb_grow(b, 0)) b->data[0] = 0; return; }
    if (!sb_grow(b, n)) return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}
void sb_adds(sbuf *b, const char *s) { if (s) sb_add(b, s, strlen(s)); }
void sb_addf(sbuf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) { sb_add(b, tmp, (size_t)n); return; }
    if (!sb_grow(b, (size_t)n)) return;
    va_start(ap, fmt);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}
const char *sb_str(const sbuf *b) { return b->data ? b->data : ""; }

char *xstrdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}
void xstrlcpy(char *dst, const char *src, size_t size) {
    if (!size) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= size) {
        n = size - 1;
        /* do not cut a UTF-8 character in half */
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}
int ci_contains(const char *hay, const char *needle) {
    if (!hay || !needle) return 0;
    size_t nl = strlen(needle);
    if (!nl) return 1;
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nl && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return 1;
    }
    return 0;
}

/* ---------- encoding ---------- */
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int utf8_valid(const unsigned char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        size_t k;
        unsigned int cp;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) { k = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { k = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { k = 3; cp = c & 0x07; }
        else return 0;
        if (i + k >= n) return 0;                  /* continuation bytes i+1..i+k must exist */
        for (size_t j = 1; j <= k; j++) {
            if ((s[i + j] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (s[i + j] & 0x3F);
        }
        if ((k == 1 && cp < 0x80) || (k == 2 && cp < 0x800) || (k == 3 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
        i += k + 1;
    }
    return 1;
}
int url_decode_component(const char *s, char **out) {
    *out = NULL;
    size_t n = strlen(s);
    char *r = (char *)malloc(n + 1);
    if (!r) return 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%') {
            int h1 = i + 1 < n ? hexval((unsigned char)s[i + 1]) : -1;
            int h2 = i + 2 < n ? hexval((unsigned char)s[i + 2]) : -1;
            if (h1 < 0 || h2 < 0) { free(r); return 0; }
            r[o++] = (char)(h1 * 16 + h2);
            i += 2;
        } else r[o++] = s[i];
    }
    r[o] = 0;
    if (!utf8_valid((unsigned char *)r, o)) { free(r); return 0; }
    *out = r;
    return 1;
}
char *url_encode_component(const char *s) {
    static const char *keep = "-_.!~*'()";
    sbuf b; sb_init(&b);
    sb_add(&b, "", 0);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (isalnum(*p) && *p < 0x80) sb_add(&b, (const char *)p, 1);
        else if (strchr(keep, *p)) sb_add(&b, (const char *)p, 1);
        else sb_addf(&b, "%%%02X", *p);
    }
    if (b.oom) { sb_free(&b); return NULL; }
    return b.data;
}
/* Node querystring.unescape: '+' is a space, bad % sequences are left as they are */
static char *qs_unescape(const char *s, size_t n) {
    char *r = (char *)malloc(n + 1);
    if (!r) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '+') r[o++] = ' ';
        else if (s[i] == '%' && i + 2 < n &&
                 hexval((unsigned char)s[i + 1]) >= 0 && hexval((unsigned char)s[i + 2]) >= 0) {
            r[o++] = (char)(hexval((unsigned char)s[i + 1]) * 16 + hexval((unsigned char)s[i + 2]));
            i += 2;
        } else r[o++] = s[i];
    }
    r[o] = 0;
    return r;
}
char *query_param(const char *url, const char *name) {
    if (!url) return NULL;
    const char *q = strchr(url, '?');
    if (!q) return NULL;
    q++;
    const char *end = q + strcspn(q, "#");
    size_t nl = strlen(name);
    while (q < end) {
        const char *amp = memchr(q, '&', (size_t)(end - q));
        const char *pe = amp ? amp : end;
        const char *eq = memchr(q, '=', (size_t)(pe - q));
        const char *ke = eq ? eq : pe;
        char *key = qs_unescape(q, (size_t)(ke - q));
        int match = key && strlen(key) == nl && memcmp(key, name, nl) == 0;
        free(key);
        if (match) return qs_unescape(eq ? eq + 1 : pe, eq ? (size_t)(pe - eq - 1) : 0);
        q = amp ? amp + 1 : end;
    }
    return NULL;
}
void base64url(const uint8_t *in, size_t n, char *out) {
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t o = 0, i = 0;
    for (; i + 2 < n; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = t[(v >> 18) & 63]; out[o++] = t[(v >> 12) & 63];
        out[o++] = t[(v >> 6) & 63];  out[o++] = t[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = t[(v >> 18) & 63]; out[o++] = t[(v >> 12) & 63];
    } else if (n - i == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = t[(v >> 18) & 63]; out[o++] = t[(v >> 12) & 63]; out[o++] = t[(v >> 6) & 63];
    }
    out[o] = 0;
}
void hex_encode(const uint8_t *in, size_t n, char *out, int upper) {
    const char *d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = d[in[i] >> 4]; out[2 * i + 1] = d[in[i] & 15]; }
    out[2 * n] = 0;
}

/* ---------- cookies ---------- */
void jar_init(cookiejar *j) { j->v = NULL; j->n = j->cap = 0; }
void jar_free(cookiejar *j) {
    for (int i = 0; i < j->n; i++) { free(j->v[i].name); free(j->v[i].value); }
    free(j->v);
    jar_init(j);
}
static int jar_find(const cookiejar *j, const char *name) {
    for (int i = 0; i < j->n; i++) if (strcmp(j->v[i].name, name) == 0) return i;
    return -1;
}
const char *jar_get(const cookiejar *j, const char *name) {
    int i = jar_find(j, name);
    return i < 0 ? NULL : j->v[i].value;
}
static void jar_append(cookiejar *j, const char *name, size_t nl, const char *value, size_t vl) {
    if (j->n == j->cap) {
        int nc = j->cap ? j->cap * 2 : 16;
        ck_pair *p = (ck_pair *)realloc(j->v, sizeof(ck_pair) * (size_t)nc);
        if (!p) return;
        j->v = p; j->cap = nc;
    }
    char *n = (char *)malloc(nl + 1), *v = (char *)malloc(vl + 1);
    if (!n || !v) { free(n); free(v); return; }
    memcpy(n, name, nl); n[nl] = 0;
    memcpy(v, value, vl); v[vl] = 0;
    j->v[j->n].name = n; j->v[j->n].value = v; j->n++;
}
void jar_set(cookiejar *j, const char *name, const char *value) {
    int i = jar_find(j, name);
    if (i >= 0) {
        char *v = xstrdup(value);
        if (!v) return;
        free(j->v[i].value);
        j->v[i].value = v;
        return;
    }
    jar_append(j, name, strlen(name), value, strlen(value));
}
static int is_ws(char c) { return c == ' ' || c == '\t'; }
void jar_parse(cookiejar *j, const char *str) {
    if (!str) return;
    size_t len = strlen(str);
    if (len < 2) return;
    size_t index = 0;
    do {
        const char *eqp = strchr(str + index, '=');
        if (!eqp) break;
        size_t eq = (size_t)(eqp - str);
        const char *ep = strchr(str + index, ';');
        size_t end;
        if (!ep) end = len;
        else {
            end = (size_t)(ep - str);
            if (eq > end) {                        /* backtrack on prior semicolon */
                size_t k = eq;                     /* lastIndexOf(';', eq - 1) + 1 */
                while (k > 0 && str[k - 1] != ';') k--;
                index = k;                         /* k is 0 or one past a ';' */
                continue;
            }
        }
        size_t ks = index; while (ks < eq && is_ws(str[ks])) ks++;
        size_t ke = eq;    while (ke > ks && is_ws(str[ke - 1])) ke--;
        char *key = (char *)malloc(ke - ks + 1);
        if (!key) return;
        memcpy(key, str + ks, ke - ks); key[ke - ks] = 0;
        if (jar_find(j, key) < 0) {
            size_t vs = eq + 1; while (vs < end && is_ws(str[vs])) vs++;
            size_t ve = end;    while (ve > vs && is_ws(str[ve - 1])) ve--;
            if (vs < len && str[vs] == '"' && ve >= 1 && str[ve - 1] == '"') { vs++; if (ve > 0) ve--; }
            size_t vl = ve > vs ? ve - vs : 0;
            char *raw = (char *)malloc(vl + 1);
            if (!raw) { free(key); return; }
            memcpy(raw, str + vs, vl); raw[vl] = 0;
            char *dec = NULL;
            if (strchr(raw, '%') && url_decode_component(raw, &dec)) { free(raw); raw = dec; }
            jar_append(j, key, strlen(key), raw, strlen(raw));
            free(raw);
        }
        free(key);
        index = end + 1;
    } while (index < len);
}
char *jar_str(const cookiejar *j) {
    sbuf b; sb_init(&b);
    sb_add(&b, "", 0);
    for (int i = 0; i < j->n; i++) {
        if (i) sb_adds(&b, "; ");
        sb_adds(&b, j->v[i].name); sb_adds(&b, "="); sb_adds(&b, j->v[i].value);
    }
    /* like .replace(/[; ]*$/, '') */
    while (b.len && (b.data[b.len - 1] == ';' || b.data[b.len - 1] == ' ')) b.data[--b.len] = 0;
    if (b.oom) { sb_free(&b); return NULL; }
    return b.data;
}
char *add_cookies(const char *cookie, char *const *setcookies, int n) {
    cookiejar j; jar_init(&j);
    jar_parse(&j, cookie ? cookie : "");
    for (int i = 0; i < n; i++) {
        const char *s = setcookies[i];
        if (!s) continue;
        const char *eq = strchr(s, '=');         /* ^([^=]+)=([^;]+);.*  */
        if (!eq || eq == s) continue;
        const char *semi = strchr(eq + 1, ';');
        if (!semi || semi == eq + 1) continue;
        size_t nl = (size_t)(eq - s), vl = (size_t)(semi - eq - 1);
        if (memchr(s, '\n', (size_t)(semi - s))) continue;
        char *name = (char *)malloc(nl + 1), *val = (char *)malloc(vl + 1);
        if (!name || !val) { free(name); free(val); continue; }
        memcpy(name, s, nl); name[nl] = 0;
        memcpy(val, eq + 1, vl); val[vl] = 0;
        if (!(strcmp(name, "ap-fid") == 0 && strcmp(val, "\"\"") == 0)) jar_set(&j, name, val);
        free(name); free(val);
    }
    char *r = jar_str(&j);
    jar_free(&j);
    return r;
}
char *cookie_find_csrf(const char *cookie) {
    if (!cookie) return NULL;
    const char *p = strstr(cookie, "csrf=");
    if (!p) return NULL;
    p += 5;
    size_t n = strcspn(p, ";");
    if (!n) return NULL;
    char *r = (char *)malloc(n + 1);
    if (!r) return NULL;
    memcpy(r, p, n); r[n] = 0;
    return r;
}

/* ---------- SHA-256 (FIPS 180-4) ---------- */
static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha256_block(uint32_t h[8], const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) | ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}
void sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    size_t i = 0;
    for (; i + 64 <= len; i += 64) sha256_block(h, data + i);
    uint8_t tail[128];
    size_t r = len - i;
    memset(tail, 0, sizeof tail);
    if (r) memcpy(tail, data + i, r);
    tail[r] = 0x80;
    size_t tl = (r + 9 <= 64) ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int k = 0; k < 8; k++) tail[tl - 1 - k] = (uint8_t)(bits >> (8 * k));
    sha256_block(h, tail);
    if (tl == 128) sha256_block(h, tail + 64);
    for (int k = 0; k < 8; k++) { out[4*k] = (uint8_t)(h[k] >> 24); out[4*k+1] = (uint8_t)(h[k] >> 16); out[4*k+2] = (uint8_t)(h[k] >> 8); out[4*k+3] = (uint8_t)h[k]; }
}
