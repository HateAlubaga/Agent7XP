/* Agent7XP — сеть: собственный TLS (mbedTLS), HTTP/1.1, «лестница» подключений,
 * публичные прокси и диагностика. Только API Windows XP SP2. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "net.h"
#include "routes.h"
#include "util.h"
#include "crypto_rand.h"
#include "ca_bundle.h"

#include <string.h>
#include <stdlib.h>

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"

#define A7_MAX_ADDRS       16
#define A7_MAX_HDRS        64
#define A7_MAX_HDR_BYTES   (64 * 1024)
#define A7_MAX_BODY_BYTES  ((size_t)300 * 1024 * 1024)
#define A7_CONNECT_MS      8000
#define A7_DNS_MS          2000
#define A7_PROXY_TRY_MS    4000
#define A7_MAX_PUB_PROXIES 64
#define A7_PUB_TRY_LIMIT   12

/* ================= мелкие помощники ================= */

static void s_copy(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void s_copy_str(char *dst, size_t cap, Str *t)
{
    s_copy(dst, cap, t->data ? t->data : "");
    str_free(t);
}

static void secret_free(char *p)
{
    if (!p) return;
    secure_zero(p, strlen(p));
    xfree(p);
}

static void secret_str_free(Str *s)
{
    if (!s) return;
    if (s->data) secure_zero(s->data, s->cap);
    str_free(s);
}

/* Форматирование в фиксированный буфер — только через str_addf (правило §3). */
#define BUFF(dst, cap, ...) \
    do { Str t_; str_init(&t_); str_addf(&t_, __VA_ARGS__); s_copy_str((dst), (cap), &t_); } while (0)

#define ERRF(err, errlen, ...) \
    do { Str t_; str_init(&t_); str_addf(&t_, __VA_ARGS__); s_copy_str((err), (errlen), &t_); } while (0)

#define PROGF(fn, ud, ...) \
    do { \
        Str t_; \
        str_init(&t_); \
        str_addf(&t_, __VA_ARGS__); \
        if (fn) { fn(t_.data ? t_.data : "", (ud)); } \
        str_free(&t_); \
    } while (0)

static void prog(NetProgressFn fn, void *ud, const char *stage)
{
    if (fn && stage) fn(stage, ud);
}

static void port_str(int port, char *out, size_t cap)
{
    BUFF(out, cap, "%d", port);
}

/* Поиск подстроки в буфере с двоичными данными (strstr не годится). */
static size_t buf_find(const char *hay, size_t haylen, const char *pat, size_t patlen)
{
    size_t i;
    if (!hay || patlen == 0 || haylen < patlen) return (size_t)-1;
    for (i = 0; i + patlen <= haylen; i++) {
        if (hay[i] == pat[0] && memcmp(hay + i, pat, patlen) == 0) return i;
    }
    return (size_t)-1;
}

static void trim_inplace(char *s)
{
    size_t a = 0, b;
    if (!s) return;
    b = strlen(s);
    while (a < b && (unsigned char)s[a] <= ' ') a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    if (a > 0) memmove(s, s + a, b - a);
    s[b - a] = 0;
}

static int is_digits(const char *s)
{
    if (!s || !*s) return 0;
    while (*s) {
        if (*s < '0' || *s > '9') return 0;
        s++;
    }
    return 1;
}

/* ================= глобальное состояние ================= */

static int               g_wsa_ok = 0;
static CRITICAL_SECTION  g_lock;
static int               g_lock_ok = 0;
static mbedtls_x509_crt  g_ca;
static int               g_ca_state = 0;      /* 0 = не загружен, 1 = ок, -1 = пусто */
static char              g_pub_proxy[128];    /* кэш последнего рабочего публичного прокси */
static int               g_pub_proxy_set = 0;
static char              g_last_ctype[128];  /* Content-Type последнего ответа */

static void ensure_lock(void)
{
    if (!g_lock_ok) {
        InitializeCriticalSection(&g_lock);
        g_lock_ok = 1;
    }
}

/* Загружает все корневые сертификаты из вшитого бандла (один раз). */
static int ca_chain_get(mbedtls_x509_crt **out)
{
    ensure_lock();
    EnterCriticalSection(&g_lock);
    if (g_ca_state == 0) {
        unsigned i;
        int failed = 0;
        mbedtls_x509_crt_init(&g_ca);
        for (i = 0; i < a7_ca_cert_count; i++) {
            int r = mbedtls_x509_crt_parse_der(&g_ca,
                                               a7_ca_bundle + a7_ca_certs[i].off,
                                               a7_ca_certs[i].len);
            if (r != 0) failed++;
        }
        g_ca_state = (a7_ca_cert_count == 0) ? -1 : 1;
        log_msg("Сеть: корневых сертификатов загружено %u, ошибок %d",
                (unsigned)a7_ca_cert_count, failed);
    }
    LeaveCriticalSection(&g_lock);
    if (out) *out = (g_ca_state == 1) ? &g_ca : NULL;
    return g_ca_state;
}

static void pub_cache_get(char *out, size_t cap, int *have)
{
    ensure_lock();
    EnterCriticalSection(&g_lock);
    *have = g_pub_proxy_set;
    if (g_pub_proxy_set) s_copy(out, cap, g_pub_proxy);
    LeaveCriticalSection(&g_lock);
}

static void pub_cache_set(const char *spec)
{
    ensure_lock();
    EnterCriticalSection(&g_lock);
    s_copy(g_pub_proxy, sizeof g_pub_proxy, spec);
    g_pub_proxy_set = 1;
    LeaveCriticalSection(&g_lock);
}

static void pub_cache_clear(void)
{
    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_pub_proxy[0] = 0;
    g_pub_proxy_set = 0;
    LeaveCriticalSection(&g_lock);
}

void net_global_init(void)
{
    WSADATA wsa;
    ensure_lock();
    if (!g_wsa_ok) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            g_wsa_ok = 1;
        } else {
            log_msg("Сеть: WSAStartup не удался");
        }
    }
    ca_chain_get(NULL);
}

void net_global_free(void)
{
    if (g_lock_ok) {
        EnterCriticalSection(&g_lock);
        if (g_ca_state != 0) {
            mbedtls_x509_crt_free(&g_ca);
            g_ca_state = 0;
        }
        LeaveCriticalSection(&g_lock);
    }
    if (g_wsa_ok) {
        WSACleanup();
        g_wsa_ok = 0;
    }
}

void net_response_free(NetResponse *r)
{
    if (!r) return;
    if (r->body) {
        secure_zero(r->body, r->body_len);
        xfree(r->body);
    }
    r->body = NULL;
    r->body_len = 0;
}

/* Расширение контракта (в net.h заголовки ответа не хранятся):
 * тип содержимого последнего полученного ответа. 1 = известен. */
int net_last_content_type(char *out, size_t outcap)
{
    int have;
    ensure_lock();
    EnterCriticalSection(&g_lock);
    have = (g_last_ctype[0] != 0);
    if (out && outcap) s_copy(out, outcap, g_last_ctype);
    LeaveCriticalSection(&g_lock);
    return have;
}

static void last_ctype_set(const char *v)
{
    ensure_lock();
    EnterCriticalSection(&g_lock);
    s_copy(g_last_ctype, sizeof g_last_ctype, v ? v : "");
    LeaveCriticalSection(&g_lock);
}

/* ================= разбор URL ================= */

typedef struct {
    int   https;
    char  host[256];     /* без квадратных скобок */
    int   ipv6;          /* host задан как [::1] */
    int   port;
    char *path;          /* путь + запрос, malloc */
} A7Url;

static void url_free(A7Url *u)
{
    if (u && u->path) { secret_free(u->path); u->path = NULL; }
}

static int url_parse(const char *url, A7Url *u, char *err, size_t errlen)
{
    const char *p, *auth_end;
    char authority[300];
    size_t alen;
    char *at, *colon;

    memset(u, 0, sizeof *u);
    if (!url) { s_copy(err, errlen, "Не задан URL."); return -1; }

    p = url;
    while (*p == ' ' || *p == '\t') p++;

    if (str_ineq_n(p, "https://", 8)) { u->https = 1; u->port = 443; p += 8; }
    else if (str_ineq_n(p, "http://", 7)) { u->https = 0; u->port = 80; p += 7; }
    else {
        s_copy(err, errlen, "Поддерживаются только схемы http:// и https://.");
        return -1;
    }

    auth_end = p;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') auth_end++;
    alen = (size_t)(auth_end - p);
    if (alen == 0) { s_copy(err, errlen, "В URL не указано имя узла."); return -1; }
    if (alen >= sizeof authority) { s_copy(err, errlen, "Слишком длинное имя узла в URL."); return -1; }
    memcpy(authority, p, alen);
    authority[alen] = 0;

    /* user:pass@host — отбрасываем */
    at = strrchr(authority, '@');
    if (at) {
        char tmp[300];
        s_copy(tmp, sizeof tmp, at + 1);
        s_copy(authority, sizeof authority, tmp);
    }

    if (authority[0] == '[') {
        char *rb = strchr(authority, ']');
        if (!rb) { s_copy(err, errlen, "Некорректный IPv6-адрес в URL."); return -1; }
        *rb = 0;
        s_copy(u->host, sizeof u->host, authority + 1);
        u->ipv6 = 1;
        if (rb[1] == ':') {
            if (!is_digits(rb + 2)) { s_copy(err, errlen, "Некорректный порт в URL."); return -1; }
            u->port = atoi(rb + 2);
        }
    } else {
        colon = strrchr(authority, ':');
        if (colon && strchr(colon + 1, ':') == NULL) {
            if (!is_digits(colon + 1)) { s_copy(err, errlen, "Некорректный порт в URL."); return -1; }
            *colon = 0;
            u->port = atoi(colon + 1);
        }
        s_copy(u->host, sizeof u->host, authority);
    }

    if (u->host[0] == 0) { s_copy(err, errlen, "В URL не указано имя узла."); return -1; }
    if (u->port <= 0 || u->port > 65535) { s_copy(err, errlen, "Некорректный порт в URL."); return -1; }

    /* путь + запрос, без якоря */
    {
        const char *hash = strchr(auth_end, '#');
        size_t plen = hash ? (size_t)(hash - auth_end) : strlen(auth_end);
        if (plen == 0) {
            u->path = xstrdup("/");
        } else {
            u->path = xstrndup(auth_end, plen);
        }
    }
    return 0;
}

/* Абсолютный или относительный URL редиректа -> полный URL (malloc). */
static char *url_resolve(const A7Url *base, const char *loc)
{
    Str out;
    const char *p = loc;

    str_init(&out);
    while (*p == ' ' || *p == '\t') p++;
    if (str_ineq_n(p, "http://", 7) || str_ineq_n(p, "https://", 8)) {
        str_addz(&out, p);
        return str_take(&out);
    }
    if (p[0] == '/' && p[1] == '/') {
        str_addf(&out, "%s:", base->https ? "https" : "http");
        str_addz(&out, p);
        return str_take(&out);
    }
    str_addf(&out, "%s://", base->https ? "https" : "http");
    if (base->ipv6) str_addf(&out, "[%s]", base->host);
    else str_addz(&out, base->host);
    if (base->port != (base->https ? 443 : 80)) str_addf(&out, ":%d", base->port);

    if (p[0] == '/') {
        str_addz(&out, p);
        return str_take(&out);
    }
    /* относительный путь */
    {
        const char *slash = base->path ? strrchr(base->path, '/') : NULL;
        size_t keep = slash ? (size_t)(slash - base->path) + 1 : 1;
        if (base->path) str_add(&out, base->path, keep);
        else str_addch(&out, '/');
        str_addz(&out, p);
    }
    return str_take(&out);
}

static int is_ip_literal(const char *host)
{
    if (!host || !*host) return 0;
    if (strchr(host, ':')) return 1;                    /* IPv6 */
    if (inet_addr(host) != INADDR_NONE) return 1;       /* IPv4 */
    return 0;
}

static int host_is_local(const char *host)
{
    if (!host) return 0;
    if (str_ieq(host, "localhost") || str_ieq(host, "127.0.0.1") ||
        str_ieq(host, "::1") || str_ieq(host, "[::1]")) return 1;
    if (str_ineq_n(host, "127.", 4)) return 1;
    return 0;
}

/* ================= адреса и DNS ================= */

typedef struct {
    struct sockaddr_storage sa;
    int  salen;
    int  family;
    char text[64];
} A7Addr;

typedef struct {
    A7Addr a[A7_MAX_ADDRS];
    int    count;
    char   how[128];
} A7AddrList;

static void addr_text(A7Addr *d)
{
    DWORD len = (DWORD)sizeof d->text;
    if (WSAAddressToStringA((struct sockaddr *)&d->sa, d->salen, NULL, d->text, &len) != 0)
        s_copy(d->text, sizeof d->text, "?");
}

static void addr_add_ai(A7AddrList *l, struct addrinfo *ai)
{
    A7Addr *d;
    if (l->count >= A7_MAX_ADDRS) return;
    if (!ai->ai_addr || (size_t)ai->ai_addrlen > sizeof l->a[0].sa) return;
    d = &l->a[l->count];
    memset(d, 0, sizeof *d);
    memcpy(&d->sa, ai->ai_addr, ai->ai_addrlen);
    d->salen = (int)ai->ai_addrlen;
    d->family = ai->ai_family;
    addr_text(d);
    l->count++;
}

static void addr_add_ip4(A7AddrList *l, const unsigned char *b, int port)
{
    A7Addr *d;
    struct sockaddr_in *sin;
    if (l->count >= A7_MAX_ADDRS) return;
    d = &l->a[l->count];
    memset(d, 0, sizeof *d);
    sin = (struct sockaddr_in *)&d->sa;
    sin->sin_family = AF_INET;
    sin->sin_port = htons((unsigned short)port);
    memcpy(&sin->sin_addr, b, 4);
    d->salen = (int)sizeof(struct sockaddr_in);
    d->family = AF_INET;
    addr_text(d);
    l->count++;
}

static int resolve_getaddrinfo(const char *host, int port, A7AddrList *l, int numeric_only)
{
    struct addrinfo hints, *res = NULL, *ai;
    char portbuf[16];
    int rc;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (numeric_only) hints.ai_flags = AI_NUMERICHOST;
    port_str(port, portbuf, sizeof portbuf);

    rc = getaddrinfo(host, portbuf, &hints, &res);
    if (rc != 0 || !res) {
        if (res) freeaddrinfo(res);
        return 0;
    }
    /* IPv4 первыми */
    for (ai = res; ai; ai = ai->ai_next)
        if (ai->ai_family == AF_INET) addr_add_ai(l, ai);
    for (ai = res; ai; ai = ai->ai_next)
        if (ai->ai_family != AF_INET) addr_add_ai(l, ai);
    freeaddrinfo(res);
    return l->count;
}

/* ---------- собственный DNS по UDP ---------- */

typedef struct {
    char ips[8][64];
    int  count;
    char cname[256];
    int  rcode;
} A7Dns;

static int dns_encode_name(const char *name, unsigned char *out, size_t cap, size_t *outlen)
{
    size_t i = 0, o = 0;
    while (name[i]) {
        size_t start = i, l;
        while (name[i] && name[i] != '.') i++;
        l = i - start;
        if (l == 0 || l > 63) return -1;
        if (o + l + 1 > cap) return -1;
        out[o++] = (unsigned char)l;
        memcpy(out + o, name + start, l);
        o += l;
        if (name[i] == '.') i++;
    }
    if (o + 1 > cap) return -1;
    out[o++] = 0;
    *outlen = o;
    return 0;
}

static int dns_decode_name(const unsigned char *msg, size_t msglen, size_t off,
                           char *out, size_t outcap, size_t *next_off)
{
    size_t o = 0, cur = off;
    int jumps = 0, jumped = 0;

    while (cur < msglen) {
        unsigned char l = msg[cur];
        if ((l & 0xC0) == 0xC0) {
            size_t ptr;
            if (cur + 1 >= msglen) return -1;
            ptr = ((size_t)(l & 0x3F) << 8) | msg[cur + 1];
            if (!jumped) { *next_off = cur + 2; jumped = 1; }
            if (++jumps > 16) return -1;
            if (ptr >= msglen) return -1;
            cur = ptr;
            continue;
        }
        if (l == 0) {
            if (!jumped) *next_off = cur + 1;
            if (outcap) out[o < outcap ? o : outcap - 1] = 0;
            return 0;
        }
        if (l > 63) return -1;
        if (cur + 1 + l > msglen) return -1;
        if (o + l + 2 > outcap) return -1;
        if (o) out[o++] = '.';
        memcpy(out + o, msg + cur + 1, l);
        o += l;
        cur += 1 + l;
    }
    return -1;
}

static void ip4_text(const unsigned char *b, char *out, size_t cap)
{
    BUFF(out, cap, "%u.%u.%u.%u", (unsigned)b[0], (unsigned)b[1], (unsigned)b[2], (unsigned)b[3]);
}

static int dns_query_once(const char *host, const char *server, int timeout_ms,
                          A7Dns *res, char *err, size_t errlen)
{
    SOCKET s = INVALID_SOCKET;
    struct sockaddr_in to;
    unsigned char q[512], r[2048];
    unsigned short id = 0;
    size_t qlen = 0;
    double deadline;
    int attempt;
    unsigned long srv;
    u_long nb = 1;

    memset(res, 0, sizeof *res);
    if (!host || !*host) { s_copy(err, errlen, "Пустое имя узла."); return 0; }
    if (!server || !*server) { s_copy(err, errlen, "Не задан DNS-сервер."); return 0; }

    srv = inet_addr(server);
    if (srv == INADDR_NONE) {
        s_copy(err, errlen, "DNS-сервер должен быть IPv4-адресом.");
        return 0;
    }

    /* сборка запроса */
    {
        size_t nl = 0;
        unsigned char rnd[2];
        a7_random(rnd, sizeof rnd);
        id = (unsigned short)(((unsigned)rnd[0] << 8) | rnd[1]);
        memset(q, 0, 12);
        q[0] = (unsigned char)(id >> 8);
        q[1] = (unsigned char)(id & 0xFF);
        q[2] = 0x01;             /* RD */
        q[5] = 1;                /* QDCOUNT = 1 */
        if (dns_encode_name(host, q + 12, sizeof q - 16, &nl) != 0) {
            s_copy(err, errlen, "Некорректное имя узла для DNS-запроса.");
            return 0;
        }
        qlen = 12 + nl;
        q[qlen++] = 0; q[qlen++] = 1;   /* A */
        q[qlen++] = 0; q[qlen++] = 1;   /* IN */
    }

    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        s_copy(err, errlen, "Не удалось создать UDP-сокет для DNS.");
        return 0;
    }
    ioctlsocket(s, FIONBIO, &nb);

    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr.s_addr = srv;

    if (timeout_ms <= 0) timeout_ms = A7_DNS_MS;
    deadline = now_ms() + (double)timeout_ms;

    for (attempt = 0; attempt < 2; attempt++) {
        double left = deadline - now_ms();
        if (left <= 0) break;
        if (sendto(s, (const char *)q, (int)qlen, 0,
                   (struct sockaddr *)&to, (int)sizeof to) <= 0)
            continue;

        for (;;) {
            fd_set rd;
            struct timeval tv;
            int n;
            struct sockaddr_in from;
            int fromlen = (int)sizeof from;
            int rn;

            left = deadline - now_ms();
            if (left <= 0) break;

            FD_ZERO(&rd);
            FD_SET(s, &rd);
            tv.tv_sec = (long)(left / 1000.0);
            tv.tv_usec = (long)((left - (double)tv.tv_sec * 1000.0) * 1000.0);
            if (tv.tv_usec < 0) tv.tv_usec = 0;

            n = select(0, &rd, NULL, NULL, &tv);
            if (n <= 0) break;

            rn = recvfrom(s, (char *)r, (int)sizeof r, 0,
                          (struct sockaddr *)&from, &fromlen);
            if (rn <= 0) {
                if (WSAGetLastError() == WSAEWOULDBLOCK) continue;
                break;
            }
            if (rn < 12) continue;
            if ((((unsigned)r[0] << 8) | r[1]) != (unsigned)id) continue;
            if ((r[2] & 0x80) == 0) continue;   /* не ответ */

            res->rcode = r[3] & 0x0F;
            {
                unsigned qd = ((unsigned)r[4] << 8) | r[5];
                unsigned an = ((unsigned)r[6] << 8) | r[7];
                size_t off = 12;
                unsigned i;

                for (i = 0; i < qd; i++) {
                    char tmp[256];
                    if (dns_decode_name(r, (size_t)rn, off, tmp, sizeof tmp, &off) != 0) {
                        closesocket(s);
                        s_copy(err, errlen, "Некорректный ответ DNS-сервера.");
                        return 0;
                    }
                    if (off + 4 > (size_t)rn) {
                        closesocket(s);
                        s_copy(err, errlen, "Некорректный ответ DNS-сервера.");
                        return 0;
                    }
                    off += 4;
                }
                for (i = 0; i < an; i++) {
                    char nm[256];
                    unsigned type, rdlen;
                    if (dns_decode_name(r, (size_t)rn, off, nm, sizeof nm, &off) != 0) break;
                    if (off + 10 > (size_t)rn) break;
                    type = ((unsigned)r[off] << 8) | r[off + 1];
                    off += 8;   /* type(2) class(2) ttl(4) */
                    rdlen = ((unsigned)r[off] << 8) | r[off + 1];
                    off += 2;
                    if (off + rdlen > (size_t)rn) break;
                    if (type == 1 && rdlen == 4 && res->count < 8) {
                        ip4_text(r + off, res->ips[res->count], sizeof res->ips[0]);
                        res->count++;
                    } else if (type == 5 && res->cname[0] == 0) {
                        size_t nx = 0;
                        dns_decode_name(r, (size_t)rn, off, res->cname, sizeof res->cname, &nx);
                    }
                    off += rdlen;
                }
            }
            closesocket(s);
            if (res->rcode != 0) {
                ERRF(err, errlen, "DNS-сервер %s вернул код ошибки %d.", server, res->rcode);
                return 0;
            }
            if (res->count == 0 && res->cname[0] == 0)
                s_copy(err, errlen, "DNS-сервер не вернул A-записей.");
            return res->count;
        }
    }

    closesocket(s);
    ERRF(err, errlen, "Нет ответа от DNS-сервера %s.", server);
    return 0;
}

static int dns_query(const char *host, const char *server, int timeout_ms,
                     A7Dns *res, char *err, size_t errlen)
{
    int n;
    memset(res, 0, sizeof *res);
    n = dns_query_once(host, server, timeout_ms, res, err, errlen);
    if (n <= 0 && res->cname[0]) {
        /* один повторный запрос по цели CNAME */
        A7Dns sub;
        char e2[256];
        char cname[256];
        s_copy(cname, sizeof cname, res->cname);
        memset(&sub, 0, sizeof sub);
        if (dns_query_once(cname, server, timeout_ms, &sub, e2, sizeof e2) > 0) {
            *res = sub;
            return res->count;
        }
    }
    return res->count;
}

int net_dns_query(const char *host, const char *server, char ips[][64], int max_ips,
                  char *err, size_t errlen)
{
    A7Dns d;
    int i, k = 0;

    if (err && errlen) err[0] = 0;
    if (!host || !server || !ips || max_ips <= 0) {
        s_copy(err, errlen, "Некорректные параметры DNS-запроса.");
        return 0;
    }
    dns_query(host, server, A7_DNS_MS, &d, err, errlen);
    for (i = 0; i < d.count && k < max_ips; i++) {
        s_copy(ips[k], 64, d.ips[i]);
        k++;
    }
    if (k == 0 && err && errlen && err[0] == 0)
        s_copy(err, errlen, "A-записи не найдены.");
    return k;
}

/* «Лестница» определения адресов. */
static int a7_resolve(const char *host, int port, A7AddrList *l,
                      NetProgressFn progress, void *ud,
                      double deadline, char *err, size_t errlen)
{
    static const char *dns_servers[] = { "8.8.8.8", "1.1.1.1", "9.9.9.9" };
    int i;

    memset(l, 0, sizeof *l);
    if (err && errlen) err[0] = 0;

    PROGF(progress, ud, "Определяю адрес узла %s ...", host);

    if (is_ip_literal(host)) {
        if (resolve_getaddrinfo(host, port, l, 1) > 0) {
            s_copy(l->how, sizeof l->how, "IP-литерал, DNS не требовался");
            return l->count;
        }
    }

    PROGF(progress, ud, "DNS: системный резолвер для %s ...", host);
    if (resolve_getaddrinfo(host, port, l, 0) > 0) {
        s_copy(l->how, sizeof l->how, "системный DNS");
        return l->count;
    }

    for (i = 0; i < 3; i++) {
        A7Dns d;
        char e2[256];
        double left = deadline - now_ms();
        int tmo;
        if (left <= 0) break;
        tmo = (int)(left < (double)A7_DNS_MS ? left : (double)A7_DNS_MS);
        PROGF(progress, ud, "Системный DNS не ответил — прямой запрос к %s ...", dns_servers[i]);
        if (dns_query(host, dns_servers[i], tmo, &d, e2, sizeof e2) > 0) {
            int k;
            for (k = 0; k < d.count; k++) {
                unsigned long a = inet_addr(d.ips[k]);
                if (a == INADDR_NONE) continue;
                addr_add_ip4(l, (const unsigned char *)&a, port);
            }
            if (l->count > 0) {
                BUFF(l->how, sizeof l->how, "собственный DNS-запрос к %s", dns_servers[i]);
                return l->count;
            }
        }
    }

    if (err && errlen && err[0] == 0)
        s_copy(err, errlen,
               "Не удалось определить IP-адрес узла: системный DNS и публичные серверы не ответили.");
    return 0;
}

/* ================= сокеты ================= */

static int wait_sock(SOCKET s, int for_write, double deadline,
                     volatile LONG *stop, char *err, size_t errlen)
{
    for (;;) {
        fd_set fds;
        struct timeval tv;
        double left;
        double slice;
        int n;

        if (stop && *stop) { s_copy(err, errlen, "Остановлено пользователем."); return -1; }
        left = deadline - now_ms();
        if (left <= 0) { s_copy(err, errlen, "Превышено время ожидания."); return -1; }

        /* Не ждём весь deadline одним select: Stop должен работать и без пакетов. */
        slice = left < 200.0 ? left : 200.0;
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        tv.tv_sec = (long)(slice / 1000.0);
        tv.tv_usec = (long)((slice - (double)tv.tv_sec * 1000.0) * 1000.0);
        if (tv.tv_usec < 0) tv.tv_usec = 0;

        n = for_write ? select(0, NULL, &fds, NULL, &tv)
                      : select(0, &fds, NULL, NULL, &tv);
        if (n > 0) return 0;
        if (n < 0 && WSAGetLastError() != WSAEINTR) {
            s_copy(err, errlen, "Ошибка ожидания сокета.");
            return -1;
        }
    }
}

static int connect_one(const A7Addr *a, double deadline, int timeout_ms,
                       volatile LONG *stop, SOCKET *out, char *err, size_t errlen)
{
    SOCKET s;
    u_long nb = 1;
    double dl = now_ms() + (double)timeout_ms;
    int wsaerr;

    if (dl > deadline) dl = deadline;

    s = socket(a->family, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        s_copy(err, errlen, "Не удалось создать сокет.");
        return -1;
    }
    ioctlsocket(s, FIONBIO, &nb);

    if (connect(s, (const struct sockaddr *)&a->sa, a->salen) == 0) {
        *out = s;
        return 0;
    }
    wsaerr = WSAGetLastError();
    if (wsaerr != WSAEWOULDBLOCK && wsaerr != WSAEINPROGRESS) {
        ERRF(err, errlen, "Не удалось подключиться к %s (код %d).", a->text, wsaerr);
        closesocket(s);
        return -1;
    }
    if (wait_sock(s, 1, dl, stop, err, errlen) != 0) {
        closesocket(s);
        return -1;
    }
    {
        int so_err = 0;
        int optlen = (int)sizeof so_err;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &optlen) != 0 || so_err != 0) {
            ERRF(err, errlen, "Не удалось подключиться к %s (код %d).", a->text, so_err);
            closesocket(s);
            return -1;
        }
    }
    *out = s;
    return 0;
}

/* ================= соединение (TCP + TLS) ================= */

typedef struct {
    SOCKET sock;
    int    tls;
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context drbg;
    double deadline;
    volatile LONG *stop;
} A7Conn;

static void conn_init(A7Conn *c)
{
    memset(c, 0, sizeof *c);
    c->sock = INVALID_SOCKET;
    c->deadline = now_ms() + 60000.0;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_entropy_init(&c->entropy);
    mbedtls_ctr_drbg_init(&c->drbg);
}

static void conn_close(A7Conn *c)
{
    if (c->tls) {
        mbedtls_ssl_close_notify(&c->ssl);
        c->tls = 0;
    }
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_ctr_drbg_free(&c->drbg);
    mbedtls_entropy_free(&c->entropy);
    if (c->sock != INVALID_SOCKET) {
        closesocket(c->sock);
        c->sock = INVALID_SOCKET;
    }
}

static int a7_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    SOCKET s = *(SOCKET *)ctx;
    int n = send(s, (const char *)buf, (int)len, 0);
    if (n < 0) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return n;
}

static int a7_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    SOCKET s = *(SOCKET *)ctx;
    int n = recv(s, (char *)buf, (int)len, 0);
    if (n < 0) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINTR) return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    if (n == 0) return MBEDTLS_ERR_NET_CONN_RESET;
    return n;
}

static int tls_setup(A7Conn *c, const char *host, int allow_bad_cert,
                     char *err, size_t errlen)
{
    static const char *alpn[] = { "http/1.1", NULL };
    mbedtls_x509_crt *ca = NULL;
    int r;

    if (a7_entropy_setup(&c->entropy) != 0) {
        s_copy(err, errlen, "Не удалось подключить источник энтропии.");
        return -1;
    }
    r = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                              (const unsigned char *)"agent7xp-net", 12);
    if (r != 0) {
        s_copy(err, errlen, "Не удалось инициализировать генератор случайных чисел (TLS).");
        return -1;
    }
    r = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
    if (r != 0) {
        s_copy(err, errlen, "Не удалось настроить TLS (конфигурация по умолчанию).");
        return -1;
    }
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);
    mbedtls_ssl_conf_min_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_alpn_protocols(&c->conf, alpn);

    if (allow_bad_cert) {
        mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);
    } else {
        ca_chain_get(&ca);
        if (ca) mbedtls_ssl_conf_ca_chain(&c->conf, ca, NULL);
        mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    }

    r = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (r != 0) {
        s_copy(err, errlen, "Не удалось создать TLS-сессию.");
        return -1;
    }
    if (!is_ip_literal(host)) {
        if (mbedtls_ssl_set_hostname(&c->ssl, host) != 0) {
            s_copy(err, errlen, "Некорректное имя узла для SNI.");
            return -1;
        }
    }
    mbedtls_ssl_set_bio(&c->ssl, &c->sock, a7_bio_send, a7_bio_recv, NULL);
    c->tls = 1;
    return 0;
}

static void tls_fail_text(int r, mbedtls_ssl_context *ssl, char *err, size_t errlen)
{
    uint32_t flags = mbedtls_ssl_get_verify_result(ssl);
    char es[256];
    Str t;

    mbedtls_strerror(r, es, sizeof es);
    str_init(&t);

    if (flags != 0 || r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
        char info[1024];
        info[0] = 0;
        mbedtls_x509_crt_verify_info(info, sizeof info, "  ", flags);
        str_addline(&t, "Ошибка проверки сертификата сервера.");
        if (flags & MBEDTLS_X509_BADCERT_EXPIRED)
            str_addline(&t, "Срок действия сертификата истёк или ещё не наступил — "
                            "проверьте системное время: возможно, на ПК сбились часы.");
        if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED)
            str_addline(&t, "Сертификат выпущен центром, которого нет в нашем наборе корней.");
        if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH)
            str_addline(&t, "Имя узла в сертификате не совпадает с запрошенным.");
        if (flags & MBEDTLS_X509_BADCERT_REVOKED)
            str_addline(&t, "Сертификат отозван.");
        if (flags & MBEDTLS_X509_BADCERT_FUTURE)
            str_addline(&t, "Сертификат ещё не действителен — проверьте системное время: "
                            "возможно, на ПК сбились часы.");
        if (info[0]) str_addline(&t, "Подробности: %s", info);
        s_copy_str(err, errlen, &t);
        return;
    }
    str_addf(&t, "Ошибка TLS-рукопожатия: %s (код -0x%04X).", es, (unsigned)(-r));
    s_copy_str(err, errlen, &t);
}

static int tls_handshake(A7Conn *c, char *err, size_t errlen)
{
    for (;;) {
        int r = mbedtls_ssl_handshake(&c->ssl);
        if (r == 0) return 0;
        if (r == MBEDTLS_ERR_SSL_WANT_READ) {
            if (wait_sock(c->sock, 0, c->deadline, c->stop, err, errlen) != 0) return -1;
            continue;
        }
        if (r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (wait_sock(c->sock, 1, c->deadline, c->stop, err, errlen) != 0) return -1;
            continue;
        }
        tls_fail_text(r, &c->ssl, err, errlen);
        return -1;
    }
}

static int tls_version_of(A7Conn *c)
{
    const char *v;
    if (!c->tls) return 0;
    v = mbedtls_ssl_get_version(&c->ssl);
    if (!v) return 0;
    if (strstr(v, "1.3")) return 13;
    if (strstr(v, "1.2")) return 12;
    return 0;
}

/* ================= ввод-вывод ================= */

static int conn_write(A7Conn *c, const char *data, size_t len, char *err, size_t errlen)
{
    size_t off = 0;
    while (off < len) {
        int r;
        if (c->tls) {
            r = mbedtls_ssl_write(&c->ssl, (const unsigned char *)data + off, len - off);
            if (r == MBEDTLS_ERR_SSL_WANT_READ) {
                if (wait_sock(c->sock, 0, c->deadline, c->stop, err, errlen) != 0) return -1;
                continue;
            }
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (wait_sock(c->sock, 1, c->deadline, c->stop, err, errlen) != 0) return -1;
                continue;
            }
            if (r <= 0) {
                ERRF(err, errlen, "Ошибка отправки запроса (TLS, код -0x%04X).", (unsigned)(-r));
                return -1;
            }
        } else {
            r = send(c->sock, data + off, (int)(len - off), 0);
            if (r <= 0) {
                int e = WSAGetLastError();
                if (e == WSAEWOULDBLOCK || e == WSAEINTR) {
                    if (wait_sock(c->sock, 1, c->deadline, c->stop, err, errlen) != 0) return -1;
                    continue;
                }
                ERRF(err, errlen, "Ошибка отправки запроса (код %d).", e);
                return -1;
            }
        }
        off += (size_t)r;
    }
    return 0;
}

/* >0 — байты, 0 — конец соединения, -1 — ошибка */
static int conn_read(A7Conn *c, char *buf, size_t cap, char *err, size_t errlen)
{
    for (;;) {
        if (c->stop && *c->stop) { s_copy(err, errlen, "Остановлено пользователем."); return -1; }
        if (c->tls) {
            int r = mbedtls_ssl_read(&c->ssl, (unsigned char *)buf, cap);
            if (r == MBEDTLS_ERR_SSL_WANT_READ) {
                if (wait_sock(c->sock, 0, c->deadline, c->stop, err, errlen) != 0) return -1;
                continue;
            }
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (wait_sock(c->sock, 1, c->deadline, c->stop, err, errlen) != 0) return -1;
                continue;
            }
            if (r == MBEDTLS_ERR_SSL_CONN_EOF || r == MBEDTLS_ERR_NET_CONN_RESET) return 0;
            if (r <= 0) {
                ERRF(err, errlen, "Ошибка чтения ответа (TLS, код -0x%04X).", (unsigned)(-r));
                return -1;
            }
            return r;
        } else {
            int r = recv(c->sock, buf, (int)cap, 0);
            if (r == 0) return 0;
            if (r < 0) {
                int e = WSAGetLastError();
                if (e == WSAEWOULDBLOCK || e == WSAEINTR) {
                    if (wait_sock(c->sock, 0, c->deadline, c->stop, err, errlen) != 0) return -1;
                    continue;
                }
                ERRF(err, errlen, "Ошибка чтения ответа (код %d).", e);
                return -1;
            }
            return r;
        }
    }
}

/* ================= HTTP ================= */

typedef struct {
    char *name;
    char *value;
} A7Hdr;

typedef struct {
    int    status;
    A7Hdr  hdrs[A7_MAX_HDRS];
    int    nhdr;
} A7RespHead;

static void head_free(A7RespHead *h)
{
    int i;
    for (i = 0; i < h->nhdr; i++) {
        xfree(h->hdrs[i].name);
        xfree(h->hdrs[i].value);
        h->hdrs[i].name = NULL;
        h->hdrs[i].value = NULL;
    }
    h->nhdr = 0;
}

static const char *head_get(const A7RespHead *h, const char *name)
{
    int i;
    for (i = 0; i < h->nhdr; i++)
        if (str_ieq(h->hdrs[i].name, name)) return h->hdrs[i].value;
    return NULL;
}

typedef struct {
    A7Conn *c;
    Str     buf;
    size_t  pos;
    int     eof;
    char   *err;
    size_t  errlen;
} A7Src;

static void src_free(A7Src *s)
{
    str_free(&s->buf);
    s->pos = 0;
    s->eof = 0;
}

static int src_more(A7Src *s)
{
    char tmp[16384];
    int n;
    if (s->eof) return 0;
    n = conn_read(s->c, tmp, sizeof tmp, s->err, s->errlen);
    if (n < 0) return -1;
    if (n == 0) { s->eof = 1; return 0; }
    str_add(&s->buf, tmp, (size_t)n);
    return 1;
}

static void src_compact(A7Src *s)
{
    if (s->pos == 0) return;
    if (s->pos >= s->buf.len) {
        str_clear(&s->buf);
        s->pos = 0;
        return;
    }
    if (s->pos >= 65536) {
        memmove(s->buf.data, s->buf.data + s->pos, s->buf.len - s->pos);
        s->buf.len -= s->pos;
        s->buf.data[s->buf.len] = 0;
        s->pos = 0;
    }
}

static int src_line(A7Src *s, char *out, size_t cap)
{
    for (;;) {
        size_t avail = s->buf.len - s->pos;
        size_t idx;
        if (avail > 0) {
            idx = buf_find(s->buf.data + s->pos, avail, "\r\n", 2);
            if (idx != (size_t)-1) {
                size_t n = idx;
                if (n >= cap) n = cap - 1;
                memcpy(out, s->buf.data + s->pos, n);
                out[n] = 0;
                s->pos += idx + 2;
                src_compact(s);
                return 0;
            }
            /* одиночный \n (некоторые серверы) */
            idx = buf_find(s->buf.data + s->pos, avail, "\n", 1);
            if (idx != (size_t)-1) {
                size_t n = idx;
                if (n >= cap) n = cap - 1;
                memcpy(out, s->buf.data + s->pos, n);
                out[n] = 0;
                if (n > 0 && out[n - 1] == '\r') out[n - 1] = 0;
                s->pos += idx + 1;
                src_compact(s);
                return 0;
            }
        }
        {
            int r = src_more(s);
            if (r < 0) return -1;
            if (r == 0) {
                s_copy(s->err, s->errlen, "Неожиданный конец ответа сервера.");
                return -1;
            }
        }
    }
}

/* Читает блок заголовков (пропуская 1xx). */
static int read_head(A7Src *s, A7RespHead *h, char *err, size_t errlen)
{
    for (;;) {
        size_t avail, sep;
        char *blk;
        char *line, *next;
        int status = 0;

        for (;;) {
            avail = s->buf.len - s->pos;
            sep = (avail > 0) ? buf_find(s->buf.data + s->pos, avail, "\r\n\r\n", 4) : (size_t)-1;
            if (sep != (size_t)-1) break;
            if (avail > A7_MAX_HDR_BYTES) {
                s_copy(err, errlen, "Заголовки ответа слишком большие.");
                return -1;
            }
            {
                int r = src_more(s);
                if (r < 0) return -1;
                if (r == 0) {
                    s_copy(err, errlen, "Сервер закрыл соединение до получения заголовков ответа.");
                    return -1;
                }
            }
        }

        blk = xstrndup(s->buf.data + s->pos, sep);
        s->pos += sep + 4;
        src_compact(s);

        memset(h, 0, sizeof *h);

        /* статусная строка */
        line = blk;
        next = strstr(line, "\r\n");
        if (next) *next = 0;
        {
            char *sp;
            if (str_ineq_n(line, "HTTP/", 5) == 0) {
                xfree(blk);
                s_copy(err, errlen, "Сервер вернул не HTTP-ответ.");
                return -1;
            }
            sp = strchr(line, ' ');
            if (sp) {
                while (*sp == ' ') sp++;
                status = atoi(sp);
            }
        }
        if (status < 100 || status > 599) {
            xfree(blk);
            s_copy(err, errlen, "Некорректная строка статуса HTTP.");
            return -1;
        }
        h->status = status;

        /* заголовки */
        if (next) {
            line = next + 2;
            while (*line) {
                char *eol = strstr(line, "\r\n");
                char *colon;
                if (eol) *eol = 0;
                if (*line == 0) break;
                colon = strchr(line, ':');
                if (colon && h->nhdr < A7_MAX_HDRS) {
                    *colon = 0;
                    colon++;
                    while (*colon == ' ' || *colon == '\t') colon++;
                    trim_inplace(line);
                    h->hdrs[h->nhdr].name = xstrdup(line);
                    h->hdrs[h->nhdr].value = xstrdup(colon);
                    h->nhdr++;
                }
                if (!eol) break;
                line = eol + 2;
            }
        }
        xfree(blk);

        if (h->status >= 100 && h->status < 200) {
            /* информационные ответы пропускаем */
            head_free(h);
            continue;
        }
        return 0;
    }
}

typedef struct {
    Str  body;
    size_t total;
    const NetRequest *req;
} A7Sink;

static int sink_write(A7Sink *k, const char *data, size_t n, char *err, size_t errlen)
{
    if (k->total + n > A7_MAX_BODY_BYTES) {
        s_copy(err, errlen, "Ответ сервера слишком большой (более 300 МБ).");
        return -1;
    }
    str_add(&k->body, data, n);
    k->total += n;
    if (k->req && k->req->stream && k->req->stream_cb)
        k->req->stream_cb(data, n, k->req->ud);
    return 0;
}

static int body_fixed(A7Src *s, A7Sink *k, size_t len, char *err, size_t errlen)
{
    size_t left = len;
    while (left > 0) {
        size_t avail = s->buf.len - s->pos;
        size_t take;
        if (avail == 0) {
            int r = src_more(s);
            if (r < 0) return -1;
            if (r == 0) {
                s_copy(err, errlen, "Соединение оборвано до получения всего тела ответа.");
                return -1;
            }
            avail = s->buf.len - s->pos;
            if (avail == 0) continue;
        }
        take = avail < left ? avail : left;
        if (sink_write(k, s->buf.data + s->pos, take, err, errlen) != 0) return -1;
        s->pos += take;
        left -= take;
        src_compact(s);
    }
    return 0;
}

static int body_chunked(A7Src *s, A7Sink *k, char *err, size_t errlen)
{
    char line[512];
    for (;;) {
        size_t sz;
        if (src_line(s, line, sizeof line) != 0) return -1;
        {
            char *semi = strchr(line, ';');
            if (semi) *semi = 0;
        }
        trim_inplace(line);
        if (line[0] == 0) continue;
        sz = (size_t)strtoul(line, NULL, 16);
        if (sz == 0) {
            /* трейлеры до пустой строки */
            for (;;) {
                if (src_line(s, line, sizeof line) != 0) return -1;
                if (line[0] == 0) break;
            }
            return 0;
        }
        if (body_fixed(s, k, sz, err, errlen) != 0) return -1;
        if (src_line(s, line, sizeof line) != 0) return -1;
    }
}

static int body_until_close(A7Src *s, A7Sink *k, char *err, size_t errlen)
{
    for (;;) {
        size_t avail = s->buf.len - s->pos;
        if (avail > 0) {
            if (sink_write(k, s->buf.data + s->pos, avail, err, errlen) != 0) return -1;
            s->pos += avail;
            src_compact(s);
        }
        {
            int r = src_more(s);
            if (r < 0) return -1;
            if (r == 0) return 0;
        }
    }
}

/* base64 для Proxy-Authorization */
static void base64_encode(const unsigned char *in, size_t len, char *out, size_t outcap)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i, o = 0;
    for (i = 0; i < len; i += 3) {
        unsigned v = (unsigned)in[i] << 16;
        size_t rem = len - i;
        if (rem > 1) v |= (unsigned)in[i + 1] << 8;
        if (rem > 2) v |= (unsigned)in[i + 2];
        if (o + 4 >= outcap) break;
        out[o++] = tbl[(v >> 18) & 0x3F];
        out[o++] = tbl[(v >> 12) & 0x3F];
        out[o++] = (rem > 1) ? tbl[(v >> 6) & 0x3F] : '=';
        out[o++] = (rem > 2) ? tbl[v & 0x3F] : '=';
    }
    if (outcap) out[o < outcap ? o : outcap - 1] = 0;
}

/* ================= прокси ================= */

typedef struct {
    char host[256];
    int  port;
    char user[128];
    char pass[128];
} A7Proxy;

static int proxy_parse(const char *spec, const char *scheme, A7Proxy *p,
                       char *err, size_t errlen)
{
    char buf[512];
    char *s = buf;
    char *at, *colon;
    size_t i;

    memset(p, 0, sizeof *p);
    if (!spec || !*spec) { s_copy(err, errlen, "Пустая строка прокси."); return -1; }
    s_copy(buf, sizeof buf, spec);

    trim_inplace(s);
    /* формат "http=host:port;https=host:port" */
    if (strchr(s, ';') || str_ineq_n(s, "http=", 5) || str_ineq_n(s, "https=", 6) ||
        str_ineq_n(s, "socks=", 6) || str_ineq_n(s, "ftp=", 4)) {
        char *tok = s;
        char *found = NULL;
        while (tok && *tok) {
            char *semi = strchr(tok, ';');
            char *eq = strchr(tok, '=');
            if (semi) *semi = 0;
            if (eq && (!semi || eq < semi)) {
                *eq = 0;
                trim_inplace(tok);
                if (str_ieq(tok, scheme)) {
                    found = eq + 1;
                    break;
                }
            }
            if (!semi) break;
            tok = semi + 1;
        }
        if (!found) {
            s_copy(err, errlen, "Для этой схемы прокси не задан.");
            return -1;
        }
        s = found;
        trim_inplace(s);
    }
    if (str_ineq_n(s, "http://", 7)) s += 7;
    else if (strstr(s, "://")) {
        s_copy(err, errlen, "Укажите HTTP-прокси в формате host:port.");
        return -1;
    }

    at = strrchr(s, '@');
    if (at) {
        char creds[300];
        char *pc;
        *at = 0;
        s_copy(creds, sizeof creds, s);
        pc = strchr(creds, ':');
        if (pc) {
            *pc = 0;
            s_copy(p->pass, sizeof p->pass, pc + 1);
        }
        s_copy(p->user, sizeof p->user, creds);
        s = at + 1;
    }

    if (s[0] == '[') {
        char *rb = strchr(s, ']');
        if (!rb) { s_copy(err, errlen, "Некорректный IPv6-адрес прокси."); return -1; }
        *rb = 0;
        s_copy(p->host, sizeof p->host, s + 1);
        if (rb[1] == ':' && is_digits(rb + 2)) p->port = atoi(rb + 2);
    } else {
        colon = strrchr(s, ':');
        if (colon && strchr(colon + 1, ':') == NULL) {
            if (!is_digits(colon + 1) || strlen(colon + 1) > 5 ||
                atoi(colon + 1) < 1 || atoi(colon + 1) > 65535) {
                s_copy(err, errlen, "Некорректный порт прокси.");
                return -1;
            }
            *colon = 0;
            p->port = atoi(colon + 1);
        }
        s_copy(p->host, sizeof p->host, s);
    }
    trim_inplace(p->host);
    if (p->port <= 0) p->port = 8080;
    if (p->host[0] == 0) { s_copy(err, errlen, "Не указано имя узла прокси."); return -1; }
    for (i = 0; p->host[i]; i++) {
        if ((unsigned char)p->host[i] <= ' ') {
            s_copy(err, errlen, "Некорректное имя узла прокси.");
            return -1;
        }
    }
    return 0;
}

static int reg_get_dword(HKEY root, const wchar_t *sub, const wchar_t *name, DWORD *out)
{
    HKEY k = NULL;
    DWORD type = 0, val = 0, cb = (DWORD)sizeof val;
    int ok = 0;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        *out = val;
        ok = 1;
    }
    RegCloseKey(k);
    return ok;
}

static int reg_get_str(HKEY root, const wchar_t *sub, const wchar_t *name, char *out, size_t outcap)
{
    HKEY k = NULL;
    wchar_t wbuf[1024];
    DWORD type = 0, cb = (DWORD)sizeof wbuf;
    int ok = 0;

    if (out && outcap) out[0] = 0;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)wbuf, &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        wbuf[(sizeof wbuf / sizeof wbuf[0]) - 1] = 0;
        {
            char *u8 = w_to_u8(wbuf);
            if (u8) {
                s_copy(out, outcap, u8);
                xfree(u8);
                ok = 1;
            }
        }
    }
    RegCloseKey(k);
    return ok;
}

#define A7_INET_SETTINGS_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"

static int proxy_bypass(const char *host, const char *ovr)
{
    const char *p = ovr;
    if (!host || !ovr) return 0;

    while (*p) {
        char item[256];
        size_t n = 0;
        while (*p && (*p == ';' || *p == ' ' || *p == '\t' || *p == ',')) p++;
        while (*p && *p != ';' && *p != ' ' && *p != '\t' && *p != ',' && n < sizeof item - 1)
            item[n++] = *p++;
        item[n] = 0;
        if (n == 0) continue;

        if (str_ieq(item, "<local>")) {
            if (!strchr(host, '.')) return 1;
            continue;
        }
        {
            char *c = strrchr(item, ':');
            if (c && strchr(c + 1, ':') == NULL && is_digits(c + 1)) *c = 0;
        }
        {
            char *star = strchr(item, '*');
            if (star) {
                size_t pl = (size_t)(star - item);
                size_t sl = strlen(star + 1);
                size_t hl = strlen(host);
                if (hl >= pl + sl &&
                    str_ineq_n(host, item, pl) &&
                    str_ineq_n(host + hl - sl, star + 1, sl))
                    return 1;
            } else if (str_ieq(item, host)) {
                return 1;
            }
        }
    }
    return 0;
}

/* 1 = системный прокси применим, 0 = прямое подключение. */
static int proxy_system_get(const A7Url *u, A7Proxy *px, char *err, size_t errlen)
{
    static const HKEY roots[2] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    int i;

    if (host_is_local(u->host)) return 0;   /* localhost — всегда прямое */

    for (i = 0; i < 2; i++) {
        DWORD en = 0;
        char srv[512], ovr[1024];
        if (!reg_get_dword(roots[i], A7_INET_SETTINGS_KEY, L"ProxyEnable", &en) || !en) continue;
        if (!reg_get_str(roots[i], A7_INET_SETTINGS_KEY, L"ProxyServer", srv, sizeof srv) || !srv[0])
            continue;
        if (reg_get_str(roots[i], A7_INET_SETTINGS_KEY, L"ProxyOverride", ovr, sizeof ovr) &&
            proxy_bypass(u->host, ovr)) {
            return 0;
        }
        if (proxy_parse(srv, u->https ? "https" : "http", px, err, errlen) == 0) return 1;
    }
    return 0;
}

/* ================= установка соединения ================= */

static int proxy_tunnel(A7Conn *c, const A7Proxy *px, const char *host, int port,
                        char *err, size_t errlen)
{
    Str req;
    A7Src src;
    A7RespHead h;
    int rc;

    str_init(&req);
    str_addf(&req, "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n"
                   "User-Agent: Agent7XP/1.0\r\n",
             host, port, host, port);
    if (px->user[0]) {
        char raw[300];
        char b64[512];
        Str t;
        str_init(&t);
        str_addf(&t, "%s:%s", px->user, px->pass);
        s_copy(raw, sizeof raw, t.data ? t.data : "");
        str_free(&t);
        base64_encode((const unsigned char *)raw, strlen(raw), b64, sizeof b64);
        str_addf(&req, "Proxy-Authorization: Basic %s\r\n", b64);
    }
    str_addz(&req, "\r\n");

    if (conn_write(c, req.data ? req.data : "", req.len, err, errlen) != 0) {
        str_free(&req);
        return -1;
    }
    str_free(&req);

    memset(&src, 0, sizeof src);
    src.c = c;
    src.err = err;
    src.errlen = errlen;
    str_init(&src.buf);

    rc = read_head(&src, &h, err, errlen);
    if (rc != 0) {
        src_free(&src);
        return -1;
    }
    if (h.status != 200) {
        ERRF(err, errlen, "Прокси %s:%d отклонил CONNECT (статус HTTP %d).",
             px->host, px->port, h.status);
        head_free(&h);
        src_free(&src);
        return -1;
    }
    head_free(&h);
    src_free(&src);
    return 0;
}

static int a7_connect(const A7Url *u, const A7Proxy *px, int allow_bad_cert,
                      NetProgressFn progress, void *ud, A7Conn *c,
                      char *used, size_t usedlen, char *err, size_t errlen)
{
    A7AddrList list;
    SOCKET s = INVALID_SOCKET;
    const char *thost = px ? px->host : u->host;
    int tport = px ? px->port : u->port;
    int connected = 0;
    int used_idx = 0;
    int i;
    Str t;

    if (a7_resolve(thost, tport, &list, progress, ud, c->deadline, err, errlen) <= 0)
        return -1;

    for (i = 0; i < list.count && !connected; i++) {
        int tmo = A7_CONNECT_MS;
        double left = c->deadline - now_ms();
        if (left <= 0) { s_copy(err, errlen, "Превышено время ожидания."); break; }
        if ((double)tmo > left) tmo = (int)left;
        PROGF(progress, ud, "TCP-подключение к %s:%d ...", list.a[i].text, tport);
        if (connect_one(&list.a[i], c->deadline, tmo, c->stop, &s, err, errlen) == 0) {
            connected = 1;
            used_idx = i;
        } else if (c->stop && *c->stop)
            break;
    }
    if (!connected) {
        if (err && errlen && err[0] == 0)
            s_copy(err, errlen, "Не удалось установить TCP-соединение.");
        return -1;
    }
    c->sock = s;

    str_init(&t);
    if (px) {
        str_addf(&t, "через прокси %s:%d", px->host, px->port);
        if (!is_ip_literal(thost)) str_addf(&t, " (%s)", thost);
    } else {
        str_addf(&t, "прямое %s:%d", list.a[used_idx].text, tport);
    }
    str_addf(&t, " [DNS: %s]", list.how);
    s_copy_str(used, usedlen, &t);

    if (px && u->https) {
        PROGF(progress, ud, "Туннель CONNECT через прокси %s:%d ...", px->host, px->port);
        if (proxy_tunnel(c, px, u->host, u->port, err, errlen) != 0) {
            conn_close(c);
            return -1;
        }
    }

    if (u->https) {
        PROGF(progress, ud, "TLS-рукопожатие с %s ...", u->host);
        if (tls_setup(c, u->host, allow_bad_cert, err, errlen) != 0) {
            conn_close(c);
            return -1;
        }
        if (tls_handshake(c, err, errlen) != 0) {
            conn_close(c);
            return -1;
        }
    }
    return 0;
}

/* ================= запрос ================= */

static int build_request(Str *out, const A7Url *u, const char *method,
                         const char *headers, const char *body, size_t body_len,
                         const A7Proxy *px)
{
    int defport = u->https ? 443 : 80;

    if (px && !u->https) {
        str_addf(out, "%s http://", method);
        if (u->ipv6) str_addf(out, "[%s]", u->host);
        else str_addz(out, u->host);
        if (u->port != 80) str_addf(out, ":%d", u->port);
        str_addf(out, "%s HTTP/1.1\r\n", u->path ? u->path : "/");
    } else {
        str_addf(out, "%s %s HTTP/1.1\r\n", method, u->path ? u->path : "/");
    }

    str_addz(out, "Host: ");
    if (u->ipv6) str_addf(out, "[%s]", u->host);
    else str_addz(out, u->host);
    if (u->port != defport) str_addf(out, ":%d", u->port);
    str_addz(out, "\r\n");

    str_addz(out, "User-Agent: Agent7XP/1.0\r\n");
    str_addz(out, "Accept: */*\r\n");
    str_addz(out, "Accept-Encoding: identity\r\n");
    str_addz(out, "Connection: close\r\n");

    if (px && !u->https && px->user[0]) {
        char raw[300];
        char b64[512];
        Str t;
        str_init(&t);
        str_addf(&t, "%s:%s", px->user, px->pass);
        s_copy(raw, sizeof raw, t.data ? t.data : "");
        str_free(&t);
        base64_encode((const unsigned char *)raw, strlen(raw), b64, sizeof b64);
        str_addf(out, "Proxy-Authorization: Basic %s\r\n", b64);
    }

    if (body && body_len > 0) str_addf(out, "Content-Length: %lu\r\n", (unsigned long)body_len);
    if (headers && *headers) str_addz(out, headers);
    str_addz(out, "\r\n");
    return 0;
}

static int pick_public(const char *host, int port, char *out_proxy, size_t outlen,
                       double deadline, volatile LONG *stop, NetProgressFn progress, void *ud);

/* Один цикл «соединение + запрос + ответ». 1 = ответ получен, -1 = сетевая ошибка. */
static int do_one(const A7Url *u, const char *method, const char *headers,
                  const char *body, size_t body_len, const NetRequest *req,
                  double deadline, NetResponse *out, char *err, size_t errlen,
                  char *redirect_loc, size_t redirect_cap)
{
    A7Conn c;
    A7Proxy px;
    A7Src src;
    A7RespHead h;
    A7Sink sink;
    Str reqbuf;
    int use_proxy = 0;
    int via_public = 0;
    int connected = 0;
    int is_head;
    char used[256];
    const char *cl;

    if (redirect_loc && redirect_cap) redirect_loc[0] = 0;

    used[0] = 0;
    if (err && errlen) err[0] = 0;

    /* Меняем маршрут только до отправки HTTP. Повторять POST после ответа
     * нельзя: провайдер уже мог принять и оплатить запрос. */
    int system_proxy = req->proxy_mode == 0 && proxy_system_get(u, &px, err, errlen) == 1;
    RoutePlan plan = route_plan(req->proxy_mode, system_proxy, req->proxy && *req->proxy,
                                req->public_proxy_fallback, u->https, host_is_local(u->host));
    for (int i = 0; i < plan.count; ++i) {
        Route route = plan.steps[i];
        double now = now_ms();
        char spec[128];
        if (req->stop_flag && *req->stop_flag) {
            s_copy(err, errlen, "Остановлено пользователем.");
            return -1;
        }
        if (now >= deadline) {
            s_copy(err, errlen, "Превышено время ожидания.");
            return -1;
        }
        via_public = route == ROUTE_PUBLIC;
        use_proxy = route != ROUTE_DIRECT;
        if (route == ROUTE_DIRECT && i)
            prog(req->progress, req->ud, "Системный прокси недоступен. Пробую напрямую…");
        if (route == ROUTE_CUSTOM) {
            if (i) prog(req->progress, req->ud, "Пробую резервный прокси из настроек…");
            if (proxy_parse(req->proxy, u->https ? "https" : "http", &px, err, errlen)) continue;
        }
        if (via_public) {
            prog(req->progress, req->ud, "Проверяю публичные прокси…");
            if (!pick_public(u->host, u->port, spec, sizeof spec, deadline, req->stop_flag,
                             req->progress, req->ud)) break;
            if (proxy_parse(spec, "https", &px, err, errlen)) break;
        }
        conn_init(&c);
        c.stop = req->stop_flag;
        c.deadline = now + (deadline - now) / (plan.count - i);
        if (a7_connect(u, use_proxy ? &px : NULL, (via_public || i) ? 0 : req->allow_bad_cert,
                       req->progress, req->ud, &c, used, sizeof used, err, errlen) == 0) {
            c.deadline = deadline;
            connected = 1;
            break;
        }
        conn_close(&c);
    }
    if (!connected) {
        if (req->stop_flag && *req->stop_flag) s_copy(err, errlen, "Остановлено пользователем.");
        return -1;
    }

    if (via_public) {
        Str t;
        str_init(&t);
        str_addf(&t, "через публичный прокси %s:%d", px.host, px.port);
        s_copy_str(used, sizeof used, &t);
    }
    s_copy(out->used, sizeof out->used, used);
    out->tls_version = tls_version_of(&c);

    /* запрос */
    str_init(&reqbuf);
    build_request(&reqbuf, u, method, headers, body, body_len, use_proxy ? &px : NULL);
    PROGF(req->progress, req->ud, "HTTP-запрос %s %s ...", method, u->host);
    if (conn_write(&c, reqbuf.data ? reqbuf.data : "", reqbuf.len, err, errlen) != 0 ||
        (body && body_len > 0 &&
         conn_write(&c, body, body_len, err, errlen) != 0)) {
        str_free(&reqbuf);
        conn_close(&c);
        return -1;
    }
    str_free(&reqbuf);

    /* ответ */
    memset(&src, 0, sizeof src);
    src.c = &c;
    src.err = err;
    src.errlen = errlen;
    str_init(&src.buf);

    if (read_head(&src, &h, err, errlen) != 0) {
        src_free(&src);
        conn_close(&c);
        return -1;
    }
    out->status = h.status;
    last_ctype_set(head_get(&h, "Content-Type"));

    if (redirect_loc && redirect_cap) {
        const char *loc = head_get(&h, "Location");
        if (loc) s_copy(redirect_loc, redirect_cap, loc);
    }

    is_head = str_ieq(method, "HEAD");
    memset(&sink, 0, sizeof sink);
    str_init(&sink.body);
    sink.req = req;

    if (!is_head && h.status != 204 && h.status != 304) {
        const char *te = head_get(&h, "Transfer-Encoding");
        int rc;
        cl = head_get(&h, "Content-Length");
        if (te && str_ifind(te, "chunked")) {
            rc = body_chunked(&src, &sink, err, errlen);
        } else if (cl) {
            long v = atol(cl);
            rc = body_fixed(&src, &sink, v > 0 ? (size_t)v : 0, err, errlen);
        } else {
            rc = body_until_close(&src, &sink, err, errlen);
        }
        if (rc != 0) {
            str_free(&sink.body);
            head_free(&h);
            src_free(&src);
            conn_close(&c);
            return -1;
        }
    }

    out->body_len = sink.body.len;
    out->body = str_take(&sink.body);
    head_free(&h);
    src_free(&src);
    conn_close(&c);
    return 1;
}

int net_request(const NetRequest *req, NetResponse *out)
{
    A7Url u;
    char err[512];
    char *cur;
    const char *method;
    const char *body;
    size_t body_len;
    int follow, attempt;
    int ok = 0;
    double t0;
    double deadline;
    int timeout;

    memset(out, 0, sizeof *out);
    if (!req || !req->url || !*req->url) {
        s_copy(out->error, sizeof out->error, "Не задан URL запроса.");
        return 0;
    }

    t0 = now_ms();
    timeout = req->timeout_ms > 0 ? req->timeout_ms : 60000;
    deadline = t0 + (double)timeout;

    cur = xstrdup(req->url);
    method = (req->method && *req->method) ? req->method : "GET";
    body = req->body;
    body_len = req->body_len;
    follow = req->follow_redirects > 0 ? req->follow_redirects : 0;
    err[0] = 0;

    for (attempt = 0; attempt < 8; attempt++) {
        char loc[1024];
        int r;

        if (url_parse(cur, &u, err, sizeof err) != 0) break;

        r = do_one(&u, method, req->headers, body, body_len, req, deadline, out,
                   err, sizeof err, loc, sizeof loc);

        if (r < 0) {
            url_free(&u);
            break;
        }

        if (follow > 0 && loc[0] &&
            (out->status == 301 || out->status == 302 || out->status == 303 ||
             out->status == 307 || out->status == 308)) {
            int st = out->status;
            char *next = url_resolve(&u, loc);
            url_free(&u);
            follow--;
            net_response_free(out);
            out->status = 0;
            out->tls_version = 0;
            /* для 303 — GET без тела */
            if (st == 303) {
                method = "GET";
                body = NULL;
                body_len = 0;
            }
            xfree(cur);
            cur = next;
            continue;
        }

        url_free(&u);
        ok = 1;
        break;
    }

    xfree(cur);
    if (!ok) {
        if (err[0]) s_copy(out->error, sizeof out->error, err);
        else s_copy(out->error, sizeof out->error, "Не удалось выполнить запрос.");
        out->status = 0;
        net_response_free(out);
    }
    out->elapsed_ms = (int)(now_ms() - t0);
    return ok;
}

/* ================= публичные прокси ================= */

static int fetch_text(const char *url, Str *out, char *err, size_t errlen,
                      int timeout, volatile LONG *stop)
{
    NetRequest r;
    NetResponse resp;
    int ok = 0;

    memset(&r, 0, sizeof r);
    r.url = url;
    r.method = "GET";
    r.timeout_ms = timeout;
    r.stop_flag = stop;
    r.proxy_mode = 0;
    r.follow_redirects = 2;

    memset(&resp, 0, sizeof resp);
    if (!net_request(&r, &resp)) {
        s_copy(err, errlen, resp.error[0] ? resp.error : "Сеть недоступна.");
        net_response_free(&resp);
        return 0;
    }
    if (resp.status < 200 || resp.status >= 300) {
        ERRF(err, errlen, "Источник вернул HTTP %d.", resp.status);
        net_response_free(&resp);
        return 0;
    }
    if (resp.body && resp.body_len > 0) {
        str_add(out, resp.body, resp.body_len);
        ok = 1;
    } else {
        s_copy(err, errlen, "Источник вернул пустой список.");
    }
    net_response_free(&resp);
    return ok;
}

int proxy_list_add(char proxies[][128], int count, int max, const char *line)
{
    char item[160];
    const char *s = line;
    char *colon;
    int i;

    if (!line || !proxies || count < 0 || count >= max || strlen(line) >= sizeof item) return count;
    while (*s == ' ' || *s == '\t') s++;
    s_copy(item, sizeof item, s);
    trim_inplace(item);
    if (item[0] == 0) return count;
    if (str_ineq_n(item, "http://", 7)) {
        char tmp[160];
        s_copy(tmp, sizeof tmp, item + 7);
        s_copy(item, sizeof item, tmp);
    }
    /* комментарии и мусор */
    if (item[0] == '#' || item[0] == ';') return count;
    colon = strrchr(item, ':');
    if (!colon || colon == item || strlen(item) >= 128) return count;
    if (strspn(item, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") !=
        (size_t)(colon - item)) return count;
    if (!is_digits(colon + 1) || strlen(colon + 1) > 5) return count;
    {
        int p = atoi(colon + 1);
        if (p <= 0 || p > 65535) return count;
    }

    for (i = 0; i < count; i++)
        if (str_ieq(proxies[i], item)) return count;
    if (count >= max) return count;
    s_copy(proxies[count], 128, item);
    return count + 1;
}

static int fetch_proxies(char proxies[][128], int max, char *err, size_t errlen,
                         double deadline, volatile LONG *stop)
{
    static const char *sources[] = {
        "https://api.proxyscrape.com/v2/?request=getproxies&protocol=http&timeout=10000&country=all&ssl=all&anonymity=all",
        "https://raw.githubusercontent.com/proxifly/free-proxy-list/main/proxies/protocols/http/data.txt",
        "https://www.proxy-list.download/api/v1/get?type=http"
    };
    int count = 0;
    int i;
    char last_err[512];

    if (err && errlen) err[0] = 0;
    if (!proxies || max <= 0) {
        s_copy(err, errlen, "Некорректные параметры.");
        return 0;
    }
    if (max > A7_MAX_PUB_PROXIES) max = A7_MAX_PUB_PROXIES;
    last_err[0] = 0;

    for (i = 0; i < 3 && count < max; i++) {
        Str body;
        size_t p = 0;
        str_init(&body);
        int left = (int)(deadline - now_ms());
        if (left <= 0 || (stop && *stop)) break;
        if (fetch_text(sources[i], &body, last_err, sizeof last_err,
                       left > 5000 ? 5000 : left, stop) && body.data) {
            while (p < body.len && count < max) {
                size_t e = p;
                char line[256];
                size_t n;
                while (e < body.len && body.data[e] != '\n' && body.data[e] != '\r') e++;
                n = e - p;
                if (n >= sizeof line) n = sizeof line - 1;
                memcpy(line, body.data + p, n);
                line[n] = 0;
                count = proxy_list_add(proxies, count, max, line);
                while (e < body.len && (body.data[e] == '\n' || body.data[e] == '\r')) e++;
                p = e;
            }
        }
        str_free(&body);
    }

    if (count == 0) {
        if (last_err[0]) s_copy(err, errlen, last_err);
        else s_copy(err, errlen, "Не удалось получить список публичных прокси.");
    }
    return count;
}

int net_public_proxies_fetch(char proxies[][128], int max, char *err, size_t errlen)
{
    return fetch_proxies(proxies, max, err, errlen, now_ms() + 15000, NULL);
}

static int proxy_try(const char *spec, const char *host, int port, double deadline,
                     volatile LONG *stop, NetProgressFn progress, void *ud)
{
    A7Proxy px;
    A7Url u;
    A7Conn c;
    char err[512];
    char used[256];
    int ok = 0;

    memset(&u, 0, sizeof u);
    u.https = 1;
    u.port = port;
    s_copy(u.host, sizeof u.host, host);
    u.path = xstrdup("/");

    if (proxy_parse(spec, "https", &px, err, sizeof err) != 0) {
        url_free(&u);
        return 0;
    }

    conn_init(&c);
    c.deadline = now_ms() + 6000;
    if (c.deadline > deadline) c.deadline = deadline;
    c.stop = stop;

    PROGF(progress, ud, "Проверяю публичный прокси %s:%d ...", px.host, px.port);

    if (a7_connect(&u, &px, 0 /* всегда полная проверка сертификата */,
                   NULL, NULL, &c, used, sizeof used, err, sizeof err) == 0) {
        ok = 1;
    }
    conn_close(&c);
    url_free(&u);
    return ok;
}

int net_public_proxy_pick(const char *host, int port, char *out_proxy, size_t outlen,
                          int timeout_ms, NetProgressFn progress, void *ud)
{
    return pick_public(host, port, out_proxy, outlen, now_ms() + (timeout_ms > 0 ? timeout_ms : 6000),
                       NULL, progress, ud);
}

static int pick_public(const char *host, int port, char *out_proxy, size_t outlen,
                       double deadline, volatile LONG *stop, NetProgressFn progress, void *ud)
{
    char cands[A7_MAX_PUB_PROXIES][128];
    char cached[128];
    char err[512];
    int have_cached = 0;
    int n, i, tried = 0;

    if (out_proxy && outlen) out_proxy[0] = 0;
    if (!host || !*host || port <= 0) return 0;
    if (host_is_local(host) || now_ms() >= deadline || (stop && *stop)) return 0;

    cached[0] = 0;
    pub_cache_get(cached, sizeof cached, &have_cached);
    if (have_cached) {
        if (proxy_try(cached, host, port, deadline, stop, progress, ud) == 1) {
            s_copy(out_proxy, outlen, cached);
            return 1;
        }
        if (stop && *stop) return 0;
        pub_cache_clear();
    }

    n = fetch_proxies(cands, A7_PUB_TRY_LIMIT, err, sizeof err, deadline, stop);
    if (n <= 0) {
        prog(progress, ud, "Список публичных прокси получить не удалось.");
        return 0;
    }

    for (i = 0; i < n && tried < A7_PUB_TRY_LIMIT; i++) {
        if (now_ms() >= deadline || (stop && *stop)) return 0;
        if (have_cached && str_ieq(cands[i], cached)) continue;
        tried++;
        if (proxy_try(cands[i], host, port, deadline, stop, progress, ud) == 1) {
            s_copy(out_proxy, outlen, cands[i]);
            pub_cache_set(cands[i]);
            return 1;
        }
    }
    prog(progress, ud, "Ни один публичный прокси не подошёл.");
    return 0;
}

/* ================= диагностика ================= */

int net_tcp_probe(const char *host, int port, int timeout_ms, char *err, size_t errlen)
{
    A7AddrList list;
    SOCKET s = INVALID_SOCKET;
    double deadline;
    int i;

    if (err && errlen) err[0] = 0;
    if (!host || !*host || port <= 0) {
        s_copy(err, errlen, "Некорректные параметры проверки порта.");
        return 0;
    }
    if (timeout_ms <= 0) timeout_ms = 5000;
    deadline = now_ms() + (double)timeout_ms;

    if (a7_resolve(host, port, &list, NULL, NULL, deadline, err, errlen) <= 0) return 0;

    for (i = 0; i < list.count; i++) {
        int tmo = (int)(deadline - now_ms());
        if (tmo <= 0) break;
        if (tmo > A7_CONNECT_MS) tmo = A7_CONNECT_MS;
        if (connect_one(&list.a[i], deadline, tmo, NULL, &s, err, errlen) == 0) {
            closesocket(s);
            if (err && errlen) err[0] = 0;
            return 1;
        }
    }
    if (err && errlen && err[0] == 0)
        s_copy(err, errlen, "Порт закрыт или узел недоступен.");
    return 0;
}

static int parse_http_date(const char *s, SYSTEMTIME *st)
{
    static const char *months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    const char *p = s;
    int vals[6];
    int idx = 0;
    int i;

    if (!s) return -1;
    {
        const char *comma = strchr(p, ',');
        if (comma) p = comma + 1;
    }
    while (*p && idx < 6) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (idx == 1) {
            int m = -1;
            for (i = 0; i < 12; i++) {
                if (str_ineq_n(p, months[i], 3)) { m = i + 1; break; }
            }
            if (m < 0) return -1;
            vals[idx++] = m;
            p += 3;
            continue;
        }
        if (*p < '0' || *p > '9') return -1;
        {
            int v = 0;
            while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
            vals[idx++] = v;
        }
        if (*p == ':') p++;
    }
    if (idx < 6) return -1;

    memset(st, 0, sizeof *st);
    st->wYear = (WORD)vals[2];
    st->wMonth = (WORD)vals[1];
    st->wDay = (WORD)vals[0];
    st->wHour = (WORD)vals[3];
    st->wMinute = (WORD)vals[4];
    st->wSecond = (WORD)vals[5];
    st->wMilliseconds = 0;
    return 0;
}

static double st_to_unix(const SYSTEMTIME *st)
{
    FILETIME ft;
    ULARGE_INTEGER ul;
    if (!SystemTimeToFileTime(st, &ft)) return 0.0;
    ul.LowPart = ft.dwLowDateTime;
    ul.HighPart = ft.dwHighDateTime;
    return (double)(ul.QuadPart / 10000000ULL) - 11644473600.0;
}

int net_check_clock_skew(const char *host, long *skew_seconds)
{
    A7Url u;
    A7Conn c;
    A7Src src;
    A7RespHead h;
    Str req;
    char err[512];
    char used[256];
    char url[320];
    const char *date;
    SYSTEMTIME st;

    if (!host || !*host) return 0;
    BUFF(url, sizeof url, "https://%s/", host);
    if (url_parse(url, &u, err, sizeof err) != 0) return 0;

    conn_init(&c);
    c.deadline = now_ms() + 20000.0;
    c.stop = NULL;

    if (a7_connect(&u, NULL, 1 /* без проверки сертификата */, NULL, NULL,
                   &c, used, sizeof used, err, sizeof err) != 0) {
        conn_close(&c);
        url_free(&u);
        return 0;
    }

    str_init(&req);
    str_addf(&req, "HEAD / HTTP/1.1\r\nHost: %s\r\nUser-Agent: Agent7XP/1.0\r\n"
                   "Connection: close\r\n\r\n", host);
    if (conn_write(&c, req.data, req.len, err, sizeof err) != 0) {
        str_free(&req);
        conn_close(&c);
        url_free(&u);
        return 0;
    }
    str_free(&req);

    memset(&src, 0, sizeof src);
    src.c = &c;
    src.err = err;
    src.errlen = sizeof err;
    str_init(&src.buf);

    if (read_head(&src, &h, err, sizeof err) != 0) {
        src_free(&src);
        conn_close(&c);
        url_free(&u);
        return 0;
    }

    date = head_get(&h, "Date");
    if (!date || parse_http_date(date, &st) != 0) {
        head_free(&h);
        src_free(&src);
        conn_close(&c);
        url_free(&u);
        return 0;
    }

    {
        SYSTEMTIME now;
        double server_t = st_to_unix(&st);
        double local_t;
        GetSystemTime(&now);
        local_t = st_to_unix(&now);
        if (skew_seconds) *skew_seconds = (long)(server_t - local_t);
    }

    head_free(&h);
    src_free(&src);
    conn_close(&c);
    url_free(&u);
    return 1;
}

void net_probe(const char *url, Str *report, int *ok)
{
    A7Url u;
    A7AddrList list;
    A7Conn c;
    char err[512];
    int i;
    int connected = 0;
    int tls_ok = 0;

    if (ok) *ok = 0;
    if (!report) return;

    str_addline(report, "=== Диагностика подключения: %s ===", url ? url : "(нет URL)");

    if (!url || url_parse(url, &u, err, sizeof err) != 0) {
        str_addline(report, "  Ошибка разбора URL: %s", url ? err : "URL не задан");
        return;
    }
    str_addline(report, "  Схема: %s, узел: %s, порт: %d",
                u.https ? "https" : "http", u.host, u.port);

    /* --- DNS --- */
    memset(&list, 0, sizeof list);
    err[0] = 0;
    if (a7_resolve(u.host, u.port, &list, NULL, NULL, now_ms() + 15000.0, err, sizeof err) > 0) {
        str_addline(report, "  DNS: успешно (%s), адресов: %d", list.how, list.count);
        for (i = 0; i < list.count; i++)
            str_addline(report, "    адрес[%d]: %s", i + 1, list.a[i].text);
    } else {
        str_addline(report, "  DNS: не удалось — %s", err);
    }

    /* --- TCP + TLS --- */
    if (list.count > 0) {
        for (i = 0; i < list.count && !connected; i++) {
            SOCKET s = INVALID_SOCKET;
            int tmo = A7_CONNECT_MS;
            err[0] = 0;
            if (connect_one(&list.a[i], now_ms() + 20000.0, tmo, NULL, &s, err, sizeof err) == 0) {
                str_addline(report, "  TCP: подключение к %s:%d успешно", list.a[i].text, u.port);
                conn_init(&c);
                c.sock = s;
                c.deadline = now_ms() + 20000.0;
                c.stop = NULL;
                connected = 1;
            } else {
                str_addline(report, "  TCP: %s:%d — %s", list.a[i].text, u.port, err);
            }
        }
    }
    if (!connected)
        str_addline(report, "  TCP: ни один адрес не ответил");

    if (connected && u.https) {
        err[0] = 0;
        if (tls_setup(&c, u.host, 0, err, sizeof err) != 0) {
            str_addline(report, "  TLS: %s", err);
        } else if (tls_handshake(&c, err, sizeof err) != 0) {
            str_addline(report, "  TLS: %s", err);
            if (strstr(err, "сертификат")) {
                long skew = 0;
                if (net_check_clock_skew(u.host, &skew))
                    str_addline(report, "  Часы: расхождение с сервером %ld сек "
                                       "(сервер - локальное время)", skew);
                else
                    str_addline(report, "  Часы: определить расхождение не удалось");
            }
        } else {
            tls_ok = 1;
            str_addline(report, "  TLS: рукопожатие успешно, версия TLS 1.%d",
                        tls_version_of(&c) == 13 ? 3 : 2);
        }
        conn_close(&c);
    } else if (connected) {
        tls_ok = 1;
        conn_close(&c);
    }

    /* --- HTTP --- */
    {
        NetRequest r;
        NetResponse resp;
        memset(&r, 0, sizeof r);
        r.url = url;
        r.method = "GET";
        r.timeout_ms = 25000;
        r.proxy_mode = 0;
        r.follow_redirects = 0;
        memset(&resp, 0, sizeof resp);
        if (net_request(&r, &resp)) {
            str_addline(report, "  HTTP: ответ получен, статус %d (способ: %s)",
                        resp.status, resp.used[0] ? resp.used : "неизвестно");
            if (resp.body && resp.body_len > 0) {
                size_t n = resp.body_len < 200 ? resp.body_len : 200;
                str_addline(report, "  Начало тела (%lu байт из %lu):",
                            (unsigned long)n, (unsigned long)resp.body_len);
                str_add(report, "    ", 4);
                str_add(report, resp.body, n);
                str_addline(report, "");
            }
            if (ok) *ok = 1;
            net_response_free(&resp);
            url_free(&u);
            return;
        }
        str_addline(report, "  HTTP: %s", resp.error[0] ? resp.error : "ответ не получен");
        net_response_free(&resp);
    }

    (void)tls_ok;
    url_free(&u);
}
