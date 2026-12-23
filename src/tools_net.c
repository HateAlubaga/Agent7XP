/* Agent7XP — модуль действий «Сеть»: диагностика, проверка, лечение.
 * Только API Windows XP SP2; длинные операции проверяют ctx->stop_flag. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <setupapi.h>
#include <devguid.h>
#include <string.h>
#include <stdlib.h>

#include "tools.h"
#include "util.h"
#include "net.h"
#include "json.h"

/* Расширение контракта net.h: тип содержимого последнего ответа. */
int net_last_content_type(char *out, size_t outcap);

/* Типы интерфейсов (часть появилась в Vista — задаём сами). */
#define A7_IF_ETHERNET   6
#define A7_IF_WIFI       71
#define A7_IF_PPP        23
#define A7_IF_LOOPBACK   24
#define A7_IF_TUNNEL     131

#define A7_INET_SETTINGS_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"
#define A7_MAX_DOWNLOAD ((size_t)300 * 1024 * 1024)

/* ================= помощники ================= */

#define TPROG(ctx, ...) \
    do { \
        Str t_; \
        str_init(&t_); \
        str_addf(&t_, __VA_ARGS__); \
        if ((ctx) && (ctx)->progress) { (ctx)->progress(t_.data ? t_.data : "", (ctx)->ud); } \
        str_free(&t_); \
    } while (0)

static int stopped(ToolCtx *ctx)
{
    return (ctx && ctx->stop_flag && *ctx->stop_flag) ? 1 : 0;
}

static char *declined(void)
{
    return xstrdup("Пользователь отклонил действие.");
}

static int ask(ToolCtx *ctx, const char *title, const char *text)
{
    if (!ctx || !ctx->confirm) return 0;
    return ctx->confirm(title, text, ctx->ud) ? 1 : 0;
}

static const char *arg_str(const JVal *args, const char *key)
{
    const char *v = json_get_str(args, key, NULL);
    if (v && *v) return v;
    return NULL;
}

/* Защита от подстановки в командную строку. */
static int safe_token(const char *s)
{
    size_t i;
    if (!s || !*s) return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20) return 0;
        if (c == '"' || c == '\'' || c == '&' || c == '|' || c == '<' || c == '>' ||
            c == '^' || c == '%' || c == '`')
            return 0;
    }
    return 1;
}

static int safe_host(const char *s)
{
    size_t i;
    if (!s || !*s) return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            continue;
        if (c == '.' || c == '-' || c == '_' || c == ':' || c == '[' || c == ']' || c == '/')
            continue;
        return 0;
    }
    return 1;
}

static void s_copy_local(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* ---------------- версия ОС ---------------- */

typedef struct {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
} A7OsVersionW;

typedef LONG (WINAPI *A7RtlGetVersionFn)(A7OsVersionW *);

static int os_is_xp(void)
{
    HMODULE ntdll;
    A7RtlGetVersionFn fn;
    A7OsVersionW vi;

    ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) ntdll = LoadLibraryW(L"ntdll.dll");
    if (!ntdll) return 1;
    fn = (A7RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion");
    if (!fn) return 1;                       /* XP без RtlGetVersion — считаем XP */

    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = (ULONG)sizeof vi;
    if (fn(&vi) != 0) return 1;
    return (vi.dwMajorVersion < 6) ? 1 : 0;
}

static void os_describe(Str *out)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    A7RtlGetVersionFn fn;
    A7OsVersionW vi;

    if (!ntdll) ntdll = LoadLibraryW(L"ntdll.dll");
    fn = ntdll ? (A7RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion") : NULL;
    if (!fn) return;
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = (ULONG)sizeof vi;
    if (fn(&vi) != 0) return;
    str_addline(out, "ОС: Windows %lu.%lu (сборка %lu)%s",
                (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion,
                (unsigned long)vi.dwBuildNumber,
                vi.dwMajorVersion < 6 ? " — синтаксис netsh как в XP" : "");
}

/* ---------------- реестр: прокси ---------------- */

static int reg_read_dword(HKEY root, const wchar_t *name, DWORD *out)
{
    HKEY k = NULL;
    DWORD type = 0, val = 0, cb = (DWORD)sizeof val;
    int ok = 0;
    if (RegOpenKeyExW(root, A7_INET_SETTINGS_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        *out = val;
        ok = 1;
    }
    RegCloseKey(k);
    return ok;
}

static int reg_read_str(HKEY root, const wchar_t *name, char *out, size_t outcap)
{
    HKEY k = NULL;
    wchar_t wbuf[1024];
    DWORD type = 0, cb = (DWORD)sizeof wbuf;
    int ok = 0;

    if (out && outcap) out[0] = 0;
    if (RegOpenKeyExW(root, A7_INET_SETTINGS_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)wbuf, &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        wbuf[(sizeof wbuf / sizeof wbuf[0]) - 1] = 0;
        {
            char *u8 = w_to_u8(wbuf);
            if (u8) {
                s_copy_local(out, outcap, u8);
                xfree(u8);
                ok = 1;
            }
        }
    }
    RegCloseKey(k);
    return ok;
}

static void append_proxy_info(Str *out)
{
    static const HKEY roots[2] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    static const char *rnames[2] = { "HKCU", "HKLM" };
    int i;

    str_addline(out, "Прокси (WinINET):");
    for (i = 0; i < 2; i++) {
        DWORD en = 0;
        char srv[512], ovr[1024];
        int has_en = reg_read_dword(roots[i], L"ProxyEnable", &en);
        reg_read_str(roots[i], L"ProxyServer", srv, sizeof srv);
        reg_read_str(roots[i], L"ProxyOverride", ovr, sizeof ovr);
        if (!has_en && srv[0] == 0) continue;
        str_addline(out, "  %s: включён=%s, сервер=%s%s%s",
                    rnames[i],
                    (has_en && en) ? "да" : "нет",
                    srv[0] ? srv : "(не задан)",
                    ovr[0] ? ", исключения=" : "",
                    ovr[0] ? ovr : "");
    }
}

/* ---------------- адаптеры ---------------- */

static const char *if_type_name(ULONG type)
{
    switch (type) {
    case A7_IF_ETHERNET: return "Ethernet";
    case A7_IF_WIFI:     return "Wi-Fi";
    case A7_IF_PPP:      return "PPP/модем";
    case A7_IF_LOOPBACK: return "петля";
    case A7_IF_TUNNEL:   return "туннель";
    default:             return "прочий";
    }
}

static void mac_text(const BYTE *addr, ULONG len, char *out, size_t cap)
{
    Str t;
    ULONG i;
    str_init(&t);
    for (i = 0; i < len && i < 8; i++) {
        if (i) str_addch(&t, '-');
        str_addf(&t, "%02X", (unsigned)addr[i]);
    }
    s_copy_local(out, cap, t.data ? t.data : "");
    str_free(&t);
}

/* Собирает список адаптеров. Возвращает 1, если удалось. */
static int append_adapters(Str *out)
{
    IP_ADAPTER_INFO *buf = NULL;
    ULONG len = 0;
    ULONG rc;
    IP_ADAPTER_INFO *p;

    if (GetAdaptersInfo(NULL, &len) != ERROR_BUFFER_OVERFLOW || len == 0) {
        str_addline(out, "Не удалось получить список адаптеров (GetAdaptersInfo).");
        return 0;
    }
    buf = (IP_ADAPTER_INFO *)xmalloc((size_t)len);
    rc = GetAdaptersInfo(buf, &len);
    if (rc != NO_ERROR) {
        xfree(buf);
        str_addline(out, "Не удалось получить список адаптеров (код %lu).", (unsigned long)rc);
        return 0;
    }

    for (p = buf; p; p = p->Next) {
        char mac[64];
        IP_ADDR_STRING *ip;
        MIB_IFROW row;

        str_addline(out, "Адаптер: %s", p->Description[0] ? p->Description : "(без имени)");
        str_addline(out, "  Имя (GUID): %s", p->AdapterName);
        mac_text(p->Address, p->AddressLength, mac, sizeof mac);
        str_addline(out, "  MAC: %s", mac[0] ? mac : "(нет)");
        str_addline(out, "  Тип: %s", if_type_name(p->Type));

        memset(&row, 0, sizeof row);
        row.dwIndex = p->Index;
        if (GetIfEntry(&row) == NO_ERROR) {
            const char *st = "неизвестно";
            switch (row.dwOperStatus) {
            case MIB_IF_OPER_STATUS_NON_OPERATIONAL: st = "не работает"; break;
            case MIB_IF_OPER_STATUS_UNREACHABLE: st = "недоступен"; break;
            case MIB_IF_OPER_STATUS_DISCONNECTED: st = "нет подключения"; break;
            case MIB_IF_OPER_STATUS_CONNECTING: st = "подключается"; break;
            case MIB_IF_OPER_STATUS_CONNECTED: st = "подключён"; break;
            case MIB_IF_OPER_STATUS_OPERATIONAL: st = "работает"; break;
            }
            str_addline(out, "  Статус: %s (oper=%lu)", st, (unsigned long)row.dwOperStatus);
        } else {
            str_addline(out, "  Статус: определить не удалось");
        }

        for (ip = &p->IpAddressList; ip; ip = ip->Next) {
            if (ip->IpAddress.String[0] == 0) continue;
            str_addline(out, "  IP: %s / маска %s", ip->IpAddress.String, ip->IpMask.String);
        }
        for (ip = &p->GatewayList; ip; ip = ip->Next) {
            if (ip->IpAddress.String[0] == 0 || strcmp(ip->IpAddress.String, "0.0.0.0") == 0) continue;
            str_addline(out, "  Шлюз: %s", ip->IpAddress.String);
        }
        str_addline(out, "  DHCP: %s%s%s", p->DhcpEnabled ? "включён" : "выключен",
                    p->DhcpEnabled && p->DhcpServer.IpAddress.String[0] ? ", сервер " : "",
                    p->DhcpEnabled && p->DhcpServer.IpAddress.String[0] ? p->DhcpServer.IpAddress.String : "");

        {
            ULONG plen = 0;
            IP_PER_ADAPTER_INFO *pai = NULL;
            if (GetPerAdapterInfo(p->Index, NULL, &plen) == ERROR_BUFFER_OVERFLOW &&
                plen >= sizeof(*pai) && plen <= 65536)
                pai = (IP_PER_ADAPTER_INFO *)xmalloc(plen);
            if (pai && GetPerAdapterInfo(p->Index, pai, &plen) == NO_ERROR) {
                for (ip = &pai->DnsServerList; ip; ip = ip->Next) {
                    if (ip->IpAddress.String[0] == 0) continue;
                    str_addline(out, "  DNS: %s", ip->IpAddress.String);
                }
            } else str_addline(out, "  DNS: настройки недоступны.");
            xfree(pai);
        }
        str_addline(out, "");
    }

    xfree(buf);
    return 1;
}

/* ---------------- ping ---------------- */

static int icmp_ping(const char *host, int count, Str *out, ToolCtx *ctx)
{
    struct addrinfo hints, *res = NULL, *ai;
    unsigned long addr = INADDR_NONE;
    HANDLE h;
    char payload[32];
    char *reply;
    int sent = 0, received = 0;
    unsigned long total_ms = 0, min_ms = 0, max_ms = 0;
    int i;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        if (res) freeaddrinfo(res);
        return 0;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET) {
            addr = ((struct sockaddr_in *)ai->ai_addr)->sin_addr.s_addr;
            break;
        }
    }
    freeaddrinfo(res);
    if (addr == INADDR_NONE) return 0;

    h = IcmpCreateFile();
    if (h == INVALID_HANDLE_VALUE) return 0;

    reply = (char *)xmalloc(sizeof(ICMP_ECHO_REPLY) + sizeof payload + 8);
    memset(payload, 'A', sizeof payload);

    for (i = 0; i < count; i++) {
        DWORD n;
        if (stopped(ctx)) break;
        n = IcmpSendEcho(h, addr, payload, (WORD)sizeof payload, NULL,
                         reply, (DWORD)(sizeof(ICMP_ECHO_REPLY) + sizeof payload + 8), 2000);
        sent++;
        if (n > 0) {
            ICMP_ECHO_REPLY *er = (ICMP_ECHO_REPLY *)reply;
            received++;
            total_ms += er->RoundTripTime;
            if (received == 1 || er->RoundTripTime < min_ms) min_ms = er->RoundTripTime;
            if (er->RoundTripTime > max_ms) max_ms = er->RoundTripTime;
            str_addline(out, "  ответ от %s: %lu мс",
                        inet_ntoa(*(struct in_addr *)&addr), (unsigned long)er->RoundTripTime);
        } else {
            str_addline(out, "  нет ответа (таймаут 2000 мс)");
        }
        Sleep(200);
    }

    IcmpCloseHandle(h);
    xfree(reply);

    str_addline(out, "Отправлено: %d, получено: %d, потери: %d%%",
                sent, received, sent ? (sent - received) * 100 / sent : 0);
    if (received > 0) {
        str_addline(out, "Задержка: мин %lu мс, макс %lu мс, средняя %lu мс",
                    (unsigned long)min_ms, (unsigned long)max_ms,
                    (unsigned long)(total_ms / (unsigned long)received));
    }
    return received > 0;
}

/* ================= действия ================= */

static char *t_network(const JVal *args, ToolCtx *ctx)
{
    Str out;
    (void)args;

    str_init(&out);
    str_addline(&out, "Сетевые адаптеры и настройки:");
    os_describe(&out);
    str_addline(&out, "");
    append_adapters(&out);
    append_proxy_info(&out);
    (void)ctx;
    return str_take(&out);
}

static char *t_ping(const JVal *args, ToolCtx *ctx)
{
    const char *host = arg_str(args, "host");
    int count = (int)json_get_int(args, "count", 4);
    Str out;
    int ok = 0;

    if (!host) return xstrdup("Укажите параметр host.");
    if (!safe_host(host)) return xstrdup("Недопустимое имя узла.");
    if (count <= 0 || count > 20) count = 4;

    str_init(&out);
    str_addline(&out, "Проверка связи с %s (ICMP, %d запросов):", host, count);
    TPROG(ctx, "Пингую %s ...", host);
    ok = icmp_ping(host, count, &out, ctx);

    if (!ok) {
        char cmd[512];
        char *res;
        int code = -1;
        Str t;
        str_init(&t);
        str_addf(&t, "ping -n %d %s", count, host);
        s_copy_local(cmd, sizeof cmd, t.data ? t.data : "");
        str_free(&t);
        str_addline(&out, "ICMP не сработал (возможно, узел блокирует пинг) — "
                          "пробую системную команду:");
        res = tools_run_cmd(cmd, 60000, &code, ctx ? ctx->stop_flag : NULL);
        if (res) {
            str_addz(&out, res);
            xfree(res);
        }
    }
    return str_take(&out);
}

static char *t_traceroute(const JVal *args, ToolCtx *ctx)
{
    const char *host = arg_str(args, "host");
    char cmd[512];
    char *res;
    int code = -1;
    Str t;

    if (!host) return xstrdup("Укажите параметр host.");
    if (!safe_host(host)) return xstrdup("Недопустимое имя узла.");

    str_init(&t);
    str_addf(&t, "tracert -d -h 15 %s", host);
    s_copy_local(cmd, sizeof cmd, t.data ? t.data : "");
    str_free(&t);

    TPROG(ctx, "Трассировка маршрута до %s ...", host);
    res = tools_run_cmd(cmd, 180000, &code, ctx ? ctx->stop_flag : NULL);
    return res ? res : xstrdup("Не удалось выполнить трассировку.");
}

static char *t_dns_test(const JVal *args, ToolCtx *ctx)
{
    const char *host = arg_str(args, "host");
    Str out;
    struct addrinfo hints, *res = NULL, *ai;
    static const char *servers[2] = { "8.8.8.8", "1.1.1.1" };
    int i;

    if (!host) return xstrdup("Укажите параметр host.");
    if (!safe_host(host)) return xstrdup("Недопустимое имя узла.");

    str_init(&out);
    str_addline(&out, "Проверка DNS для %s:", host);

    /* системный резолвер */
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    TPROG(ctx, "Системный резолвер: %s ...", host);
    if (getaddrinfo(host, NULL, &hints, &res) == 0 && res) {
        int n = 0;
        for (ai = res; ai; ai = ai->ai_next) {
            char text[64] = "?";
            DWORD tl = (DWORD)sizeof text;
            if (WSAAddressToStringA(ai->ai_addr, (DWORD)ai->ai_addrlen, NULL, text, &tl) == 0) {
                str_addline(&out, "  системный DNS: %s", text);
                n++;
            }
        }
        if (n == 0) str_addline(&out, "  системный DNS: адресов нет");
        freeaddrinfo(res);
    } else {
        str_addline(&out, "  системный DNS: не удалось разрешить имя");
    }

    if (!_stricmp(host, "localhost") || !_stricmp(host, "localhost.") || stopped(ctx))
        return str_take(&out);
    /* прямые запросы */
    for (i = 0; i < 2; i++) {
        char ips[4][64];
        char err[256];
        int n;
        err[0] = 0;
        TPROG(ctx, "Прямой DNS-запрос к %s ...", servers[i]);
        n = net_dns_query(host, servers[i], ips, 4, err, sizeof err);
        if (n > 0) {
            int k;
            for (k = 0; k < n; k++) str_addline(&out, "  %s: %s", servers[i], ips[k]);
        } else {
            str_addline(&out, "  %s: %s", servers[i], err[0] ? err : "нет ответа");
        }
    }

    str_addline(&out, "Итог: сравните списки выше — если публичные DNS отвечают, "
                      "а системный нет, проблема в локальном резолвере.");
    return str_take(&out);
}

static char *t_http_check(const JVal *args, ToolCtx *ctx)
{
    const char *url = arg_str(args, "url");
    NetRequest r;
    NetResponse resp;
    Str out;

    if (!url) return xstrdup("Укажите параметр url.");

    memset(&r, 0, sizeof r);
    memset(&resp, 0, sizeof resp);
    r.url = url;
    r.method = "GET";
    r.timeout_ms = 30000;
    r.proxy_mode = 0;
    r.follow_redirects = 3;
    r.progress = (NetProgressFn)(ctx ? (void *)ctx->progress : NULL);
    r.ud = ctx ? ctx->ud : NULL;
    r.stop_flag = ctx ? ctx->stop_flag : NULL;
    /* Публичный прокси — только явный opt-in пользователя (настройка), а не
     * молчаливая подмена соединения для диагностического запроса. */
    r.public_proxy_fallback = 0;

    TPROG(ctx, "Проверяю %s ...", url);
    str_init(&out);
    if (net_request(&r, &resp)) {
        str_addline(&out, "URL: %s", url);
        str_addline(&out, "Статус HTTP: %d", resp.status);
        str_addline(&out, "TLS: %s",
                    resp.tls_version == 13 ? "TLS 1.3"
                    : resp.tls_version == 12 ? "TLS 1.2"
                    : (resp.tls_version ? "TLS" : "нет TLS (обычный HTTP)"));
        str_addline(&out, "Способ подключения: %s", resp.used[0] ? resp.used : "неизвестно");
        str_addline(&out, "Время: %d мс", resp.elapsed_ms);
        str_addline(&out, "Размер тела: %lu байт", (unsigned long)resp.body_len);
        {
            char ct[128];
            if (net_last_content_type(ct, sizeof ct))
                str_addline(&out, "Тип содержимого: %s", ct);
        }
        if (resp.body && resp.body_len > 0) {
            size_t n = resp.body_len < 500 ? resp.body_len : 500;
            str_addline(&out, "Первые %lu байт тела:", (unsigned long)n);
            str_add(&out, resp.body, n);
            str_addline(&out, "");
        }
    } else {
        str_addline(&out, "Не удалось получить ответ: %s", resp.error);
        if (resp.used[0]) str_addline(&out, "Способ подключения: %s", resp.used);
    }
    net_response_free(&resp);
    return str_take(&out);
}

static char *t_wifi(const JVal *args, ToolCtx *ctx)
{
    char *res;
    int code = -1;
    Str out;
    (void)args;

    str_init(&out);
    if (os_is_xp()) {
        str_addline(&out, "На Windows XP список беспроводных сетей через netsh недоступен "
                          "(интерфейс wlan появился только в Windows Vista/7).");
        str_addline(&out, "Используйте оснастку «Сетевые подключения» или утилиту производителя адаптера.");
        return str_take(&out);
    }
    TPROG(ctx, "Запрашиваю список беспроводных сетей ...");
    res = tools_run_cmd("netsh wlan show networks mode=bssid", 30000, &code,
                        ctx ? ctx->stop_flag : NULL);
    str_addline(&out, "Беспроводные сети (netsh wlan show networks mode=bssid):");
    if (res) {
        str_addz(&out, res);
        xfree(res);
    } else {
        str_addline(&out, "Не удалось получить список.");
    }
    return str_take(&out);
}

static char *t_download(const JVal *args, ToolCtx *ctx)
{
    const char *url = arg_str(args, "url");
    const char *path = arg_str(args, "path");
    NetRequest r;
    NetResponse resp;
    Str out;
    wchar_t *wpath = NULL;
    char *res = NULL;

    if (!url || !path) return xstrdup("Укажите параметры url и path.");

    wpath = u8_to_w(path);
    if (!wpath) return xstrdup("Не удалось преобразовать путь.");

    {
        Str q;
        str_init(&q);
        str_addf(&q, "Скачать из сети:\n%s\n\nи записать файл (с заменой, если он существует):\n%s",
                 url, path);
        if (!ask(ctx, "Скачивание файла", q.data ? q.data : path)) {
            str_free(&q);
            xfree(wpath);
            return declined();
        }
        str_free(&q);
    }

    /* создаём родительские каталоги */
    {
        wchar_t *dir = (wchar_t *)xmalloc((wcslen(wpath) + 1) * sizeof(wchar_t));
        wchar_t *slash;
        wcscpy(dir, wpath);
        slash = wcsrchr(dir, L'\\');
        if (!slash) slash = wcsrchr(dir, L'/');
        if (slash) {
            *slash = 0;
            if (dir[0]) mkdirs_w(dir);
        }
        xfree(dir);
    }

    memset(&r, 0, sizeof r);
    memset(&resp, 0, sizeof resp);
    r.url = url;
    r.method = "GET";
    r.timeout_ms = 180000;
    r.proxy_mode = 0;
    r.follow_redirects = 5;
    r.progress = (NetProgressFn)(ctx ? (void *)ctx->progress : NULL);
    r.ud = ctx ? ctx->ud : NULL;
    r.stop_flag = ctx ? ctx->stop_flag : NULL;
    r.public_proxy_fallback = 0;

    TPROG(ctx, "Скачиваю %s ...", url);
    str_init(&out);

    if (!net_request(&r, &resp)) {
        str_addline(&out, "Не удалось скачать файл: %s", resp.error);
        net_response_free(&resp);
        xfree(wpath);
        return str_take(&out);
    }
    if (resp.status < 200 || resp.status >= 300) {
        str_addline(&out, "Сервер вернул HTTP %d — файл не сохранён.", resp.status);
        net_response_free(&resp);
        xfree(wpath);
        return str_take(&out);
    }
    if (resp.body_len > A7_MAX_DOWNLOAD) {
        str_addline(&out, "Файл больше 300 МБ — скачивание отменено.");
        net_response_free(&resp);
        xfree(wpath);
        return str_take(&out);
    }
    if (stopped(ctx)) {
        str_addline(&out, "Остановлено пользователем.");
        net_response_free(&resp);
        xfree(wpath);
        return str_take(&out);
    }

    if (!file_write_w(wpath, resp.body, resp.body_len, 0)) {
        str_addline(&out, "Не удалось записать файл: %s", path);
        net_response_free(&resp);
        xfree(wpath);
        return str_take(&out);
    }

    {
        char ct[128];
        str_addline(&out, "Файл сохранён: %s", path);
        str_addline(&out, "Размер: %lu байт", (unsigned long)resp.body_len);
        if (net_last_content_type(ct, sizeof ct))
            str_addline(&out, "Тип содержимого: %s", ct);
        str_addline(&out, "Способ подключения: %s", resp.used);
        str_addline(&out, "Время: %d мс", resp.elapsed_ms);
    }
    net_response_free(&resp);
    xfree(wpath);
    res = str_take(&out);
    return res;
}

static char *t_net_diagnose(const JVal *args, ToolCtx *ctx)
{
    Str out;
    (void)args;

    str_init(&out);
    str_addline(&out, "=== Диагностика сети ===");
    os_describe(&out);
    str_addline(&out, "");

    str_addline(&out, "--- Адаптеры ---");
    append_adapters(&out);
    append_proxy_info(&out);
    str_addline(&out, "");

    str_addline(&out, "--- Шлюз по умолчанию ---");
    {
        /* пингуем первый найденный шлюз */
        IP_ADAPTER_INFO *buf = NULL;
        ULONG len = 0;
        if (GetAdaptersInfo(NULL, &len) == ERROR_BUFFER_OVERFLOW && len) {
            buf = (IP_ADAPTER_INFO *)xmalloc((size_t)len);
            if (GetAdaptersInfo(buf, &len) == NO_ERROR) {
                IP_ADAPTER_INFO *p;
                int done = 0;
                for (p = buf; p && !done; p = p->Next) {
                    if (p->GatewayList.IpAddress.String[0] &&
                        strcmp(p->GatewayList.IpAddress.String, "0.0.0.0") != 0) {
                        char e[256];
                        str_addline(&out, "Шлюз: %s", p->GatewayList.IpAddress.String);
                        if (net_tcp_probe(p->GatewayList.IpAddress.String, 80, 2000, e, sizeof e))
                            str_addline(&out, "  узел отвечает (TCP 80 открыт)");
                        else
                            str_addline(&out, "  TCP 80 недоступен (%s) — это нормально, "
                                              "если шлюз не раздаёт веб", e);
                        done = 1;
                    }
                }
                if (!done) str_addline(&out, "Шлюз по умолчанию не найден.");
            }
            xfree(buf);
        }
    }
    str_addline(&out, "");

    str_addline(&out, "--- DNS ---");
    {
        char ips[4][64];
        char err[256];
        int n;
        err[0] = 0;
        TPROG(ctx, "Проверяю DNS ...");
        n = net_dns_query("api.github.com", "8.8.8.8", ips, 4, err, sizeof err);
        if (n > 0) str_addline(&out, "Публичный DNS 8.8.8.8: api.github.com -> %s", ips[0]);
        else str_addline(&out, "Публичный DNS 8.8.8.8 не ответил: %s", err);
    }
    str_addline(&out, "");

    str_addline(&out, "--- HTTPS ---");
    {
        Str rep;
        int ok = 0;
        str_init(&rep);
        TPROG(ctx, "Проверяю HTTPS-доступность ...");
        net_probe("https://api.github.com/zen", &rep, &ok);
        str_addz(&out, rep.data ? rep.data : "");
        str_free(&rep);
        str_addline(&out, "Итог HTTPS: %s", ok ? "доступен" : "недоступен");
    }

    return str_take(&out);
}

static char *t_net_flush_dns(const JVal *args, ToolCtx *ctx)
{
    char *res;
    (void)args;

    if (!ask(ctx, "Очистка кэша DNS", "Выполнить ipconfig /flushdns?")) return declined();
    TPROG(ctx, "Очищаю кэш DNS ...");
    res = tools_run_cmd("ipconfig /flushdns", 60000, NULL, ctx ? ctx->stop_flag : NULL);
    return res ? res : xstrdup("Не удалось выполнить ipconfig /flushdns.");
}

static char *t_net_renew_ip(const JVal *args, ToolCtx *ctx)
{
    const char *adapter = arg_str(args, "adapter");
    Str out;
    char cmd[512];
    char *res;

    if (adapter && !safe_token(adapter)) return xstrdup("Недопустимое имя адаптера.");
    if (!ask(ctx, "Сброс и получение IP",
             "Сетевое соединение будет кратковременно прервано. Продолжить?")) return declined();

    str_init(&out);
    {
        Str t;
        str_init(&t);
        if (adapter) str_addf(&t, "ipconfig /release \"%s\"", adapter);
        else str_addz(&t, "ipconfig /release");
        s_copy_local(cmd, sizeof cmd, t.data ? t.data : "");
        str_free(&t);
    }
    TPROG(ctx, "Освобождаю IP-адрес ...");
    res = tools_run_cmd(cmd, 60000, NULL, ctx ? ctx->stop_flag : NULL);
    if (res) { str_addz(&out, res); xfree(res); }

    {
        Str t;
        str_init(&t);
        if (adapter) str_addf(&t, "ipconfig /renew \"%s\"", adapter);
        else str_addz(&t, "ipconfig /renew");
        s_copy_local(cmd, sizeof cmd, t.data ? t.data : "");
        str_free(&t);
    }
    TPROG(ctx, "Получаю новый IP-адрес ...");
    res = tools_run_cmd(cmd, 90000, NULL, ctx ? ctx->stop_flag : NULL);
    if (res) { str_addz(&out, res); xfree(res); }

    return str_take(&out);
}

static char *t_net_reset_winsock(const JVal *args, ToolCtx *ctx)
{
    char *res;
    int code = -1;
    (void)args;

    if (!ask(ctx, "Сброс Winsock",
             "Будет сброшен каталог Winsock. После этого обычно требуется перезагрузка. "
             "Продолжить?")) return declined();
    TPROG(ctx, "Сбрасываю Winsock ...");
    res = tools_run_cmd("netsh winsock reset", 120000, &code, ctx ? ctx->stop_flag : NULL);
    {
        Str out;
        str_init(&out);
        if (res) str_addz(&out, res);
        if (code == 0)
            str_addline(&out, "Сброс Winsock выполнен. Рекомендуется перезагрузить компьютер.");
        else
            str_addline(&out, "Сброс Winsock НЕ выполнен (код %d). Проверьте права администратора.", code);
        if (res) xfree(res);
        return str_take(&out);
    }
}

static char *t_net_reset_tcpip(const JVal *args, ToolCtx *ctx)
{
    char cmd[512];
    char *res;
    Str out;
    int xp = os_is_xp();
    int code = -1;
    (void)args;

    if (!ask(ctx, "Сброс стека TCP/IP",
             "Сетевые настройки будут сброшены к значениям по умолчанию, "
             "потребуется перезагрузка. Продолжить?")) return declined();

    str_init(&out);
    if (xp) {
        str_addline(&out, "Windows XP: netsh int ip reset c:\\a7_reset.log");
        s_copy_local(cmd, sizeof cmd, "netsh int ip reset c:\\a7_reset.log");
    } else {
        str_addline(&out, "Windows 7+: netsh int ip reset");
        s_copy_local(cmd, sizeof cmd, "netsh int ip reset");
    }
    TPROG(ctx, "Сбрасываю стек TCP/IP ...");
    res = tools_run_cmd(cmd, 180000, &code, ctx ? ctx->stop_flag : NULL);
    if (res) { str_addz(&out, res); xfree(res); }
    if (code == 0)
        str_addline(&out, "Сброс TCP/IP выполнен. Рекомендуется перезагрузить компьютер.");
    else
        str_addline(&out, "Сброс TCP/IP НЕ выполнен (код %d). Проверьте права администратора.", code);
    return str_take(&out);
}

static char *t_net_set_dns(const JVal *args, ToolCtx *ctx)
{
    const char *adapter = arg_str(args, "adapter");
    const char *dns1 = arg_str(args, "dns1");
    const char *dns2 = arg_str(args, "dns2");
    Str out;
    char cmd[512];
    char *res;
    int xp = os_is_xp();

    if (!adapter || !dns1) return xstrdup("Укажите параметры adapter и dns1.");
    if (!safe_token(adapter) || !safe_host(dns1) || (dns2 && !safe_host(dns2)))
        return xstrdup("Недопустимые значения параметров.");
    if (!ask(ctx, "Смена DNS-серверов",
             "Будут изменены настройки DNS адаптера. Продолжить?")) return declined();

    str_init(&out);
    if (!is_admin()) str_addline(&out, "ВНИМАНИЕ: нет прав администратора — "
                                       "команда может не сработать.");

    /* основной DNS */
    {
        Str t;
        str_init(&t);
        if (xp) str_addf(&t, "netsh interface ip set dns name=\"%s\" source=static addr=%s",
                         adapter, dns1);
        else str_addf(&t, "netsh interface ip set dns name=\"%s\" static %s primary",
                      adapter, dns1);
        s_copy_local(cmd, sizeof cmd, t.data ? t.data : "");
        str_free(&t);
    }
    TPROG(ctx, "Задаю основной DNS %s ...", dns1);
    res = tools_run_cmd(cmd, 60000, NULL, ctx ? ctx->stop_flag : NULL);
    if (res) { str_addz(&out, res); xfree(res); }

    if (dns2) {
        Str t;
        str_init(&t);
        str_addf(&t, "netsh interface ip add dns name=\"%s\" addr=%s index=2", adapter, dns2);
        s_copy_local(cmd, sizeof cmd, t.data ? t.data : "");
        str_free(&t);
        TPROG(ctx, "Добавляю дополнительный DNS %s ...", dns2);
        res = tools_run_cmd(cmd, 60000, NULL, ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, res); xfree(res); }
    }
    return str_take(&out);
}

static char *t_net_reset_proxy(const JVal *args, ToolCtx *ctx)
{
    Str out;
    HKEY k = NULL;
    DWORD zero = 0;
    (void)args;

    if (!ask(ctx, "Сброс настроек прокси",
             "Прокси будет отключён в настройках WinINET. Продолжить?")) return declined();

    str_init(&out);
    str_addline(&out, "Сброс настроек прокси:");
    append_proxy_info(&out);

    if (RegOpenKeyExW(HKEY_CURRENT_USER, A7_INET_SETTINGS_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        if (RegSetValueExW(k, L"ProxyEnable", 0, REG_DWORD, (const BYTE *)&zero, (DWORD)sizeof zero) == ERROR_SUCCESS)
            str_addline(&out, "  HKCU: ProxyEnable = 0");
        else
            str_addline(&out, "  HKCU: не удалось изменить ProxyEnable");
        RegCloseKey(k);
    } else {
        str_addline(&out, "  HKCU: не удалось открыть раздел реестра");
    }

    /* сообщаем WinINET, что настройки изменились */
    {
        HMODULE wi = LoadLibraryW(L"wininet.dll");
        if (wi) {
            typedef BOOL (WINAPI *InternetSetOptionFn)(HANDLE, DWORD, LPVOID, DWORD);
            InternetSetOptionFn fn = (InternetSetOptionFn)(void *)GetProcAddress(wi, "InternetSetOptionW");
            if (fn) {
                fn(NULL, 39 /* INTERNET_OPTION_SETTINGS_CHANGED */, NULL, 0);
                fn(NULL, 37 /* INTERNET_OPTION_REFRESH */, NULL, 0);
                str_addline(&out, "  WinINET: настройки обновлены");
            }
            FreeLibrary(wi);
        }
    }
    str_addline(&out, "Прокси отключён. Если прокси задавался политикой (HKLM), "
                      "его может восстановить администратор.");
    return str_take(&out);
}

/* Включение/выключение адаптера через SetupDi (DIF_PROPERTYCHANGE). */
static int adapter_set_state(const char *name, int enable)
{
    HDEVINFO info;
    SP_DEVINFO_DATA data;
    DWORD i;
    int done = 0;

    info = SetupDiGetClassDevsW(&GUID_DEVCLASS_NET, NULL, NULL, DIGCF_PRESENT);
    if (info == INVALID_HANDLE_VALUE) return 0;

    memset(&data, 0, sizeof data);
    data.cbSize = (DWORD)sizeof data;

    for (i = 0; !done && SetupDiEnumDeviceInfo(info, i, &data); i++) {
        wchar_t wname[512];
        DWORD len = 0;
        char *u8;
        int match = 0;

        if (!SetupDiGetDeviceRegistryPropertyW(info, &data, SPDRP_FRIENDLYNAME, NULL,
                                               (PBYTE)wname, (DWORD)sizeof wname, &len)) {
            len = 0;
            if (!SetupDiGetDeviceRegistryPropertyW(info, &data, SPDRP_DEVICEDESC, NULL,
                                                   (PBYTE)wname, (DWORD)sizeof wname, &len))
                continue;
        }
        wname[(sizeof wname / sizeof wname[0]) - 1] = 0;
        u8 = w_to_u8(wname);
        if (u8) {
            if (str_ieq(u8, name) || str_ifind(u8, name)) match = 1;
            xfree(u8);
        }
        if (!match) continue;

        {
            SP_PROPCHANGE_PARAMS pcp;
            memset(&pcp, 0, sizeof pcp);
            pcp.ClassInstallHeader.cbSize = (DWORD)sizeof(SP_CLASSINSTALL_HEADER);
            pcp.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
            pcp.StateChange = enable ? DICS_ENABLE : DICS_DISABLE;
            pcp.Scope = DICS_FLAG_GLOBAL;
            pcp.HwProfile = 0;

            if (SetupDiSetClassInstallParamsW(info, &data,
                                              (SP_CLASSINSTALL_HEADER *)&pcp,
                                              (DWORD)sizeof pcp)) {
                if (SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, info, &data)) done = 1;
            }
        }
    }

    SetupDiDestroyDeviceInfoList(info);
    return done;
}

static char *adapter_toggle(const JVal *args, ToolCtx *ctx, int enable)
{
    const char *name = arg_str(args, "name");
    Str out;
    char cmd[512];
    int xp = os_is_xp();

    if (!name) return xstrdup("Укажите параметр name (имя или описание адаптера).");
    if (!safe_token(name)) return xstrdup("Недопустимое имя адаптера.");

    if (!ask(ctx, enable ? "Включение адаптера" : "Отключение адаптера",
             enable ? "Сетевой адаптер будет включён. Продолжить?"
                    : "Сетевой адаптер будет отключён — сеть пропадёт. Продолжить?"))
        return declined();

    str_init(&out);
    if (!is_admin())
        str_addline(&out, "ВНИМАНИЕ: нет прав администратора — операция может не сработать.");

    TPROG(ctx, "%s адаптер %s ...", enable ? "Включаю" : "Отключаю", name);

    if (adapter_set_state(name, enable)) {
        str_addline(&out, "Адаптер «%s» %s (через SetupDi).", name,
                    enable ? "включён" : "отключён");
        return str_take(&out);
    }

    str_addline(&out, "Через SetupDi не получилось — пробую netsh.");
    {
        Str t;
        str_init(&t);
        if (xp)
            str_addf(&t, "netsh interface set interface name=\"%s\" admin=%s",
                     name, enable ? "enabled" : "disabled");
        else
            str_addf(&t, "netsh interface set interface name=\"%s\" %s",
                     name, enable ? "enable" : "disable");
        s_copy_local(cmd, sizeof cmd, t.data ? t.data : "");
        str_free(&t);
    }
    {
        char *res = tools_run_cmd(cmd, 60000, NULL, ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, res); xfree(res); }
    }
    return str_take(&out);
}

static char *t_net_enable_adapter(const JVal *args, ToolCtx *ctx)
{
    return adapter_toggle(args, ctx, 1);
}

static char *t_net_disable_adapter(const JVal *args, ToolCtx *ctx)
{
    return adapter_toggle(args, ctx, 0);
}

static char *t_net_fix_auto(const JVal *args, ToolCtx *ctx)
{
    Str out;
    char err[256];
    int fixed = 0;
    (void)args;

    if (!ask(ctx, "Автоматическое лечение сети",
             "Будут выполнены: очистка DNS, сброс IP, сброс прокси, а при необходимости — "
             "сброс Winsock и TCP/IP (потребуется перезагрузка). Продолжить?"))
        return declined();

    str_init(&out);
    str_addline(&out, "=== Автоматическое лечение сети ===");
    if (!is_admin())
        str_addline(&out, "ВНИМАНИЕ: нет прав администратора — часть шагов не сработает.");

    /* 1. очистка DNS */
    TPROG(ctx, "Шаг 1: очистка кэша DNS ...");
    {
        char *res = tools_run_cmd("ipconfig /flushdns", 60000, NULL, ctx ? ctx->stop_flag : NULL);
        str_addline(&out, "Шаг 1 — очистка кэша DNS:");
        if (res) { str_addz(&out, res); xfree(res); }
    }
    if (stopped(ctx)) { str_addline(&out, "Остановлено пользователем."); return str_take(&out); }

    /* 2. проверка после шага 1 */
    err[0] = 0;
    if (net_tcp_probe("1.1.1.1", 443, 4000, err, sizeof err)) {
        str_addline(&out, "Связь появилась уже после очистки DNS — остальные шаги не нужны.");
        return str_take(&out);
    }

    /* 3. сброс и получение IP */
    TPROG(ctx, "Шаг 2: сброс и получение IP ...");
    {
        char *res = tools_run_cmd("ipconfig /release", 60000, NULL, ctx ? ctx->stop_flag : NULL);
        str_addline(&out, "Шаг 2 — освобождение IP:");
        if (res) { str_addz(&out, res); xfree(res); }
        res = tools_run_cmd("ipconfig /renew", 90000, NULL, ctx ? ctx->stop_flag : NULL);
        str_addline(&out, "Шаг 2 — получение IP:");
        if (res) { str_addz(&out, res); xfree(res); }
    }
    if (stopped(ctx)) { str_addline(&out, "Остановлено пользователем."); return str_take(&out); }

    err[0] = 0;
    if (net_tcp_probe("1.1.1.1", 443, 4000, err, sizeof err)) {
        str_addline(&out, "Связь восстановилась после получения нового IP.");
        fixed = 1;
    }

    /* 4. сброс прокси */
    if (!fixed) {
        HKEY k = NULL;
        DWORD zero = 0;
        TPROG(ctx, "Шаг 3: сброс прокси ...");
        str_addline(&out, "Шаг 3 — сброс прокси:");
        if (RegOpenKeyExW(HKEY_CURRENT_USER, A7_INET_SETTINGS_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            RegSetValueExW(k, L"ProxyEnable", 0, REG_DWORD, (const BYTE *)&zero, (DWORD)sizeof zero);
            RegCloseKey(k);
            str_addline(&out, "  ProxyEnable = 0");
        } else {
            str_addline(&out, "  не удалось изменить реестр");
        }
        err[0] = 0;
        if (net_tcp_probe("1.1.1.1", 443, 4000, err, sizeof err)) {
            str_addline(&out, "Связь восстановилась после сброса прокси.");
            fixed = 1;
        }
    }
    if (stopped(ctx)) { str_addline(&out, "Остановлено пользователем."); return str_take(&out); }

    /* 5. сброс Winsock и TCP/IP — только если ничего не помогло */
    if (!fixed) {
        char *res;
        TPROG(ctx, "Шаг 4: сброс Winsock и TCP/IP ...");
        str_addline(&out, "Шаг 4 — сброс Winsock и TCP/IP (ничего не помогло):");
        res = tools_run_cmd("netsh winsock reset", 120000, NULL, ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, res); xfree(res); }
        if (os_is_xp())
            res = tools_run_cmd("netsh int ip reset c:\\a7_reset.log", 180000, NULL,
                                ctx ? ctx->stop_flag : NULL);
        else
            res = tools_run_cmd("netsh int ip reset", 180000, NULL, ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, res); xfree(res); }
        str_addline(&out, "ТРЕБУЕТСЯ ПЕРЕЗАГРУЗКА компьютера.");
    }

    /* 6. итоговая проверка */
    {
        NetRequest r;
        NetResponse resp;
        memset(&r, 0, sizeof r);
        memset(&resp, 0, sizeof resp);
        r.url = "https://api.github.com/zen";
        r.method = "GET";
        r.timeout_ms = 20000;
        r.follow_redirects = 2;
        r.public_proxy_fallback = 0;
        r.stop_flag = ctx ? ctx->stop_flag : NULL;
        str_addline(&out, "Проверка HTTPS после лечения:");
        if (net_request(&r, &resp))
            str_addline(&out, "  ответ получен: статус %d (способ: %s)", resp.status, resp.used);
        else
            str_addline(&out, "  ответа нет: %s", resp.error);
        net_response_free(&resp);
    }

    return str_take(&out);
}

/* ================= описания для чата ================= */

static char *d_fixed(const char *text)
{
    return xstrdup(text);
}

static char *d_arg(const char *prefix, const JVal *args, const char *key)
{
    const char *v = arg_str(args, key);
    Str t;
    str_init(&t);
    if (v) str_addf(&t, "%s: %s", prefix, v);
    else str_addz(&t, prefix);
    return str_take(&t);
}

static char *d_network(const JVal *a)       { (void)a; return d_fixed("Смотрю сетевые адаптеры, IP, шлюзы, DNS и прокси"); }
static char *d_net_diagnose(const JVal *a)  { (void)a; return d_fixed("Запускаю полную диагностику сети"); }
static char *d_ping(const JVal *a)          { return d_arg("Пингую узел", a, "host"); }
static char *d_traceroute(const JVal *a)    { return d_arg("Трассирую маршрут до узла", a, "host"); }
static char *d_dns_test(const JVal *a)      { return d_arg("Проверяю DNS для узла", a, "host"); }
static char *d_http_check(const JVal *a)    { return d_arg("Проверяю доступность URL", a, "url"); }
static char *d_wifi(const JVal *a)          { (void)a; return d_fixed("Показываю список беспроводных сетей"); }
static char *d_download(const JVal *a)      { return d_arg("Скачиваю файл", a, "url"); }
static char *d_flush_dns(const JVal *a)     { (void)a; return d_fixed("Очищаю кэш DNS"); }
static char *d_renew_ip(const JVal *a)      { return d_arg("Сбрасываю и получаю IP заново", a, "adapter"); }
static char *d_reset_winsock(const JVal *a) { (void)a; return d_fixed("Сбрасываю Winsock (потребуется перезагрузка)"); }
static char *d_reset_tcpip(const JVal *a)   { (void)a; return d_fixed("Сбрасываю стек TCP/IP (потребуется перезагрузка)"); }
static char *d_set_dns(const JVal *a)       { return d_arg("Задаю DNS-серверы для адаптера", a, "adapter"); }
static char *d_reset_proxy(const JVal *a)   { (void)a; return d_fixed("Сбрасываю настройки прокси"); }
static char *d_enable_adapter(const JVal *a){ return d_arg("Включаю сетевой адаптер", a, "name"); }
static char *d_disable_adapter(const JVal *a){ return d_arg("Отключаю сетевой адаптер", a, "name"); }
static char *d_fix_auto(const JVal *a)      { (void)a; return d_fixed("Запускаю автоматическое лечение сети"); }

/* ================= таблица действий ================= */

const ToolDef g_tools_net[] = {
    { "network",            "safe",    "{\"action\":\"network\"}",
      d_network,            t_network },
    { "net_diagnose",       "safe",    "{\"action\":\"net_diagnose\"}",
      d_net_diagnose,       t_net_diagnose },
    { "ping",               "safe",    "{\"action\":\"ping\",\"host\":\"8.8.8.8\",\"count\":4}",
      d_ping,               t_ping },
    { "traceroute",         "safe",    "{\"action\":\"traceroute\",\"host\":\"example.com\"}",
      d_traceroute,         t_traceroute },
    { "dns_test",           "safe",    "{\"action\":\"dns_test\",\"host\":\"github.com\"}",
      d_dns_test,           t_dns_test },
    { "http_check",         "safe",    "{\"action\":\"http_check\",\"url\":\"https://api.github.com/zen\"}",
      d_http_check,         t_http_check },
    { "wifi",               "safe",    "{\"action\":\"wifi\"}",
      d_wifi,               t_wifi },
    { "download",           "danger",  "{\"action\":\"download\",\"url\":\"https://example.com/f.zip\",\"path\":\"C:\\\\Temp\\\\f.zip\"}",
      d_download,           t_download },
    { "net_flush_dns",      "confirm", "{\"action\":\"net_flush_dns\"}",
      d_flush_dns,          t_net_flush_dns },
    { "net_renew_ip",       "confirm", "{\"action\":\"net_renew_ip\",\"adapter\":\"Подключение по локальной сети\"}",
      d_renew_ip,           t_net_renew_ip },
    { "net_reset_winsock",  "danger",  "{\"action\":\"net_reset_winsock\"}",
      d_reset_winsock,      t_net_reset_winsock },
    { "net_reset_tcpip",    "danger",  "{\"action\":\"net_reset_tcpip\"}",
      d_reset_tcpip,        t_net_reset_tcpip },
    { "net_set_dns",        "confirm", "{\"action\":\"net_set_dns\",\"adapter\":\"Подключение по локальной сети\",\"dns1\":\"8.8.8.8\",\"dns2\":\"1.1.1.1\"}",
      d_set_dns,            t_net_set_dns },
    { "net_reset_proxy",    "confirm", "{\"action\":\"net_reset_proxy\"}",
      d_reset_proxy,        t_net_reset_proxy },
    { "net_enable_adapter", "confirm", "{\"action\":\"net_enable_adapter\",\"name\":\"Подключение по локальной сети\"}",
      d_enable_adapter,     t_net_enable_adapter },
    { "net_disable_adapter","confirm", "{\"action\":\"net_disable_adapter\",\"name\":\"Подключение по локальной сети\"}",
      d_disable_adapter,    t_net_disable_adapter },
    { "net_fix_auto",       "danger",  "{\"action\":\"net_fix_auto\"}",
      d_fix_auto,           t_net_fix_auto }
};

const size_t g_tools_net_count = sizeof(g_tools_net) / sizeof(g_tools_net[0]);
