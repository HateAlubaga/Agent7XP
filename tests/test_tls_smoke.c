/* РУЧНАЯ диагностика TLS-стека: GET https://api.groq.com/openai/v1/models.
 * НЕ входит в автоматический локальный прогон (нужен внешний доступ и ключ в
 * A7_GROQ_KEY). Для офлайн-проверки используйте build/run_tests.ps1.
 * ВНИМАНИЕ: VERIFY_OPTIONAL — этот файл не доказывает строгую проверку
 * сертификата; production использует VERIFY_REQUIRED (см. net.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "mbedtls/ssl.h"
#include "mbedtls/debug.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"

#include "ca_bundle.h"
#include "crypto_rand.h"
#include "util.h"

static int sock_send(void *ctx, const unsigned char *buf, size_t len)
{
    SOCKET s = *(SOCKET *)ctx;
    int n = send(s, (const char *)buf, (int)len, 0);
    if (n < 0) return MBEDTLS_ERR_NET_SEND_FAILED;
    return n;
}

static int sock_recv(void *ctx, unsigned char *buf, size_t len)
{
    SOCKET s = *(SOCKET *)ctx;
    int n = recv(s, (char *)buf, (int)len, 0);
    if (n < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
    if (n == 0) return MBEDTLS_ERR_NET_CONN_RESET;
    return n;
}

static void ssl_dbg(void *ctx, int level, const char *file, int line, const char *str)
{
    (void)ctx; (void)level;
    printf("  [dbg] %s:%d: %s", file, line, str);
}

int main(void)
{
    WSADATA wsa;
    struct addrinfo hints, *res = NULL;
    SOCKET sock = INVALID_SOCKET;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cacert;
    const char *pers = "agent7xp-smoke";
    const char *host = "api.groq.com";
    const char *key = getenv("A7_GROQ_KEY");
    char req[1024];
    char buf[4096];
    int rc, ret, len;
    Str out;

    if (!key || !*key) { printf("set A7_GROQ_KEY\n"); return 2; }

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { printf("WSAStartup failed\n"); return 1; }

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, "443", &hints, &res) != 0 || !res) {
        printf("DNS failed\n");
        return 1;
    }
    {
        struct addrinfo *ai;
        for (ai = res; ai; ai = ai->ai_next) {
            sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (sock == INVALID_SOCKET) continue;
            if (connect(sock, ai->ai_addr, (int)ai->ai_addrlen) == 0) break;
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
    }
    freeaddrinfo(res);
    if (sock == INVALID_SOCKET) { printf("connect failed\n"); return 1; }
    printf("TCP connected\n");

    mbedtls_entropy_init(&entropy);
    if (a7_entropy_setup(&entropy) != 0) { printf("entropy setup failed\n"); return 1; }
    mbedtls_ctr_drbg_init(&ctr_drbg);
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_x509_crt_init(&cacert);

    ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                                (const unsigned char *)pers, strlen(pers));
    if (ret != 0) { printf("drbg seed failed: -0x%04x\n", -ret); return 1; }
    {
        unsigned i;
        int failed = 0;
        for (i = 0; i < a7_ca_cert_count; i++) {
            ret = mbedtls_x509_crt_parse_der(&cacert,
                                              a7_ca_bundle + a7_ca_certs[i].off,
                                              a7_ca_certs[i].len);
            if (ret != 0) failed++;
        }
        if (failed) printf("ca parse: %d of %u certs failed\n", failed, a7_ca_cert_count);
    }

    {
        const mbedtls_x509_crt *c;
        int n = 0, gts = 0;
        for (c = &cacert; c != NULL; c = c->next) {
            char dn[512];
            n++;
            mbedtls_x509_dn_gets(dn, sizeof(dn), &c->subject);
            if (strstr(dn, "GTS") || strstr(dn, "Google")) {
                gts++;
                printf("CA[%d]: %s\n", n, dn);
            }
        }
        printf("CA chain parsed: %d certs (google/gts: %d)\n", n, gts);
    }

    ret = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                      MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) { printf("config defaults: -0x%04x\n", -ret); return 1; }

    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &ctr_drbg);
    mbedtls_ssl_conf_ca_chain(&conf, &cacert, NULL);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_read_timeout(&conf, 30000);
    mbedtls_ssl_conf_dbg(&conf, ssl_dbg, NULL);
    mbedtls_debug_set_threshold(2);

    ret = mbedtls_ssl_setup(&ssl, &conf);
    if (ret != 0) { printf("ssl setup: -0x%04x\n", -ret); return 1; }
    mbedtls_ssl_set_hostname(&ssl, host);
    mbedtls_ssl_set_bio(&ssl, &sock, sock_send, sock_recv, NULL);

    while ((ret = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            char es[256];
            mbedtls_strerror(ret, es, sizeof(es));
            printf("handshake failed: -0x%04x (%s)\n", -ret, es);
            return 1;
        }
    }
    printf("TLS OK, version=%s cipher=%s\n",
           mbedtls_ssl_get_version(&ssl), mbedtls_ssl_get_ciphersuite(&ssl));

    {
        uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
        const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&ssl);
        char info[1024];
        SYSTEMTIME st;
        GetLocalTime(&st);
        printf("local time: %04d-%02d-%02d %02d:%02d:%02d\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        printf("verify flags: 0x%08x\n", (unsigned)flags);
        if (flags) {
            mbedtls_x509_crt_verify_info(info, sizeof(info), "  ", flags);
            printf("verify info:\n%s\n", info);
        }
        if (peer) {
            char dn[512];
            const mbedtls_x509_crt *p;
            int idx = 0;
            for (p = peer; p != NULL; p = p->next, idx++) {
                mbedtls_x509_dn_gets(dn, sizeof(dn), &p->subject);
                printf("peer chain[%d] subject: %s\n", idx, dn);
                mbedtls_x509_dn_gets(dn, sizeof(dn), &p->issuer);
                printf("peer chain[%d] issuer : %s\n", idx, dn);
            }
            mbedtls_x509_dn_gets(dn, sizeof(dn), &peer->subject);
            printf("peer subject: %s\n", dn);
            mbedtls_x509_dn_gets(dn, sizeof(dn), &peer->issuer);
            printf("peer issuer : %s\n", dn);
            printf("valid from  : %04d-%02d-%02d %02d:%02d:%02d\n",
                   peer->valid_from.year, peer->valid_from.mon, peer->valid_from.day,
                   peer->valid_from.hour, peer->valid_from.min, peer->valid_from.sec);
            printf("valid to    : %04d-%02d-%02d %02d:%02d:%02d\n",
                   peer->valid_to.year, peer->valid_to.mon, peer->valid_to.day,
                   peer->valid_to.hour, peer->valid_to.min, peer->valid_to.sec);
        }
    }

    _snprintf(req, sizeof(req),
              "GET /openai/v1/models HTTP/1.1\r\n"
              "Host: %s\r\n"
              "Authorization: Bearer %s\r\n"
              "Accept: application/json\r\n"
              "Connection: close\r\n"
              "User-Agent: Agent7XP-smoke\r\n\r\n", host, key);
    len = (int)strlen(req);
    while ((ret = mbedtls_ssl_write(&ssl, (const unsigned char *)req, len)) <= 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            printf("write failed: -0x%04x\n", -ret);
            return 1;
        }
    }

    str_init(&out);
    for (;;) {
        rc = mbedtls_ssl_read(&ssl, (unsigned char *)buf, sizeof(buf) - 1);
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (rc <= 0) break;
        str_add(&out, buf, (size_t)rc);
        if (out.len > 200000) break;
    }

    printf("response %u bytes\n", (unsigned)out.len);
    if (out.data) {
        char *hdr_end = strstr(out.data, "\r\n\r\n");
        char *body = hdr_end ? hdr_end + 4 : NULL;
        char *eol = strstr(out.data, "\r\n");
        if (eol) *eol = 0;
        printf("status line: %s\n", out.data);
        if (eol) *eol = '\r';
        if (body) printf("body: %.600s\n", body);
    }

    mbedtls_ssl_close_notify(&ssl);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_x509_crt_free(&cacert);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    closesocket(sock);
    WSACleanup();
    return 0;
}
