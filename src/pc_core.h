/* Plug Control - platform-neutral helpers (strings, cookies, encoding, hashing). */
#ifndef PC_CORE_H
#define PC_CORE_H
#include <stddef.h>
#include <stdint.h>

/* growable byte/string buffer, always NUL-terminated */
typedef struct { char *data; size_t len, cap; int oom; } sbuf;
void sb_init(sbuf *b);
void sb_free(sbuf *b);
void sb_clear(sbuf *b);
void sb_add(sbuf *b, const char *s, size_t n);
void sb_adds(sbuf *b, const char *s);
void sb_addf(sbuf *b, const char *fmt, ...);
const char *sb_str(const sbuf *b); /* never NULL */

char *xstrdup(const char *s);          /* NULL-safe; returns NULL only for NULL input or no memory */
void xstrlcpy(char *dst, const char *src, size_t size); /* always terminates, NULL src -> "" */
int ci_contains(const char *hay, const char *needle);   /* ASCII case-insensitive substring */

/* Ordered cookie list with the same parsing rules as the npm "cookie" 0.7 package that the
   working Node version relied on: values are percent-decoded, quotes stripped, first name wins. */
typedef struct { char *name, *value; } ck_pair;
typedef struct { ck_pair *v; int n, cap; } cookiejar;
void jar_init(cookiejar *j);
void jar_free(cookiejar *j);
void jar_parse(cookiejar *j, const char *str);         /* appends; existing names are kept */
void jar_set(cookiejar *j, const char *name, const char *value); /* replace in place or append */
const char *jar_get(const cookiejar *j, const char *name);
char *jar_str(const cookiejar *j);                     /* "a=b; c=d" (malloc) */
/* alexa-cookie2 addCookies(): parse cookie string, apply Set-Cookie headers, rebuild (malloc) */
char *add_cookies(const char *cookie, char *const *setcookies, int n);
/* value of csrf=... inside a cookie string, like /csrf=([^;]+)/ (malloc, NULL if none) */
char *cookie_find_csrf(const char *cookie);

/* encoding helpers */
char *url_encode_component(const char *s);            /* like JS encodeURIComponent (malloc) */
int url_decode_component(const char *s, char **out);   /* like decodeURIComponent; 0 = malformed */
char *query_param(const char *url, const char *name);  /* decoded value of ?...&name=... (malloc) */
void base64url(const uint8_t *in, size_t n, char *out); /* out needs 4*ceil(n/3)+1; no padding */
void hex_encode(const uint8_t *in, size_t n, char *out, int upper); /* out needs 2n+1 */

/* SHA-256 */
void sha256(const uint8_t *data, size_t len, uint8_t out[32]);

#endif
