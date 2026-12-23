/* Agent7XP — конфигурация (INI) и шифрованное хранилище API-ключей.
 *
 * Хранилище: AES-256-GCM, ключ = PBKDF2-HMAC-SHA256 (200000 итераций) от
 * пароля пользователя либо от «отпечатка ПК» (MachineGuid + серийный номер
 * тома C: + имя компьютера). Формат файла (little-endian):
 *   "A7K1" | u32 version=1 | u32 mode | salt[16] | nonce[12] | ct | tag[16]
 * В качестве AAD используется заголовок (первые 40 байт).
 *
 * Секреты никогда не попадают в лог и в сообщения об ошибках.
 * Только API Windows XP SP2. */
#include "cfg.h"
#include "app.h"
#include "json.h"
#include "builtin_key.h"
#include "crypto_rand.h"

#include <windows.h>
#include <shlobj.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>

#include "mbedtls/gcm.h"
#include "mbedtls/aes.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/sha256.h"

/* ================= синхронизация ================= */

static CRITICAL_SECTION g_cfg_cs;
static volatile LONG   g_cfg_cs_state = 0;   /* 0 = нет, 1 = инициализация, 2 = готов */

static void cfg_lock(void)
{
    LONG st = InterlockedCompareExchange(&g_cfg_cs_state, 1, 0);
    if (st == 0) {
        InitializeCriticalSection(&g_cfg_cs);
        InterlockedExchange(&g_cfg_cs_state, 2);
    } else {
        while (InterlockedCompareExchange(&g_cfg_cs_state, 2, 2) != 2) Sleep(1);
    }
    EnterCriticalSection(&g_cfg_cs);
}

static void cfg_unlock(void)
{
    LeaveCriticalSection(&g_cfg_cs);
}

/* ================= рабочий каталог ================= */

static wchar_t g_dir_buf[MAX_PATH * 2];
static int     g_dir_ready = 0;

/* Проверка «каталог доступен для записи»: создаём и сразу удаляем файл. */
static int dir_writable_w(const wchar_t *dir)
{
    wchar_t *tmp;
    HANDLE h;
    int ok = 0;

    if (!dir || !*dir) return 0;
    tmp = path_join_w(dir, L"a7_wr_test.tmp");
    if (!tmp) return 0;

    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        ok = WriteFile(h, "x", 1, &written, NULL) ? 1 : 0;
        CloseHandle(h);
    }
    DeleteFileW(tmp);
    xfree(tmp);
    return ok;
}

const wchar_t *cfg_dir(void)
{
    wchar_t *exedir;
    wchar_t appdata[MAX_PATH * 2];

    cfg_lock();
    if (g_dir_ready) {
        cfg_unlock();
        return g_dir_buf;
    }

    g_dir_buf[0] = 0;
    exedir = exe_dir_w();
    if (exedir && dir_writable_w(exedir)) {
        wcsncpy(g_dir_buf, exedir, (sizeof(g_dir_buf) / sizeof(g_dir_buf[0])) - 1);
        g_dir_buf[(sizeof(g_dir_buf) / sizeof(g_dir_buf[0])) - 1] = 0;
    }
    xfree(exedir);

    if (!g_dir_buf[0]) {
        appdata[0] = 0;
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, appdata)) &&
            appdata[0]) {
            wchar_t *d = path_join_w(appdata, L"Agent7XP");
            if (d) {
                if (mkdirs_w(d)) {
                    wcsncpy(g_dir_buf, d, (sizeof(g_dir_buf) / sizeof(g_dir_buf[0])) - 1);
                    g_dir_buf[(sizeof(g_dir_buf) / sizeof(g_dir_buf[0])) - 1] = 0;
                }
                xfree(d);
            }
        }
    }

    if (!g_dir_buf[0]) {
        /* Крайний случай — текущий каталог. */
        wcsncpy(g_dir_buf, L".", (sizeof(g_dir_buf) / sizeof(g_dir_buf[0])) - 1);
        g_dir_buf[(sizeof(g_dir_buf) / sizeof(g_dir_buf[0])) - 1] = 0;
        log_msg("ВНИМАНИЕ: рабочий каталог не определён, используется текущий");
    }
    g_dir_ready = 1;
    cfg_unlock();
    return g_dir_buf;
}

wchar_t *cfg_path(const wchar_t *name)
{
    return path_join_w(cfg_dir(), name ? name : L"");
}

/* ================= INI ================= */

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

const char *profile_model(const Config *cfg, const KeyEntry *entry, int tier)
{
    static const char *modes[] = {"agent-fast", "agent-normal", "agent-deep"};
    const Tier *t = tier >= 0 && tier < TIER_COUNT ? &cfg->tiers[tier] : NULL;
    if (entry && !_stricmp(entry->provider, "agent7xp"))
        return modes[t && t->enabled ? tier : 1];
    if (t && t->enabled && t->model[0]) return t->model;
    return entry && entry->model[0] ? entry->model : cfg->model;
}

void cfg_defaults(Config *c)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    copy_str(c->api_url, sizeof(c->api_url), DEFAULT_API_URL);
    copy_str(c->models_url, sizeof(c->models_url), DEFAULT_MODELS_URL);
    copy_str(c->model, sizeof(c->model), DEFAULT_MODEL);
    c->temperature = 0.2;
    c->max_steps = 12;
    c->confirm = 1;
    c->stream = 1;
    c->proxy_mode = 0;
    c->proxy[0] = 0;
    c->proxy_public_fallback = 0;
    c->last_good_proxy[0] = 0;
    c->allow_bad_cert = 0;
    c->theme = 0;
    c->font_size = 10;
    c->auto_repair = 1;
    c->keep_history = 24;
    copy_str(c->vision_model, sizeof(c->vision_model), DEFAULT_VISION_MODEL);
    c->send_screens = 0;
    c->first_run_done = 0;

    /* Режимы маршрутизации (пользователь видит только их). */
    c->active_tier = 1;
    {
        static const char *names[TIER_COUNT] = { "Быстро", "Обычно", "Тщательно" };
        int i;
        for (i = 0; i < TIER_COUNT; i++) {
            memset(&c->tiers[i], 0, sizeof(c->tiers[i]));
            copy_str(c->tiers[i].name, sizeof(c->tiers[i].name), names[i]);
            c->tiers[i].enabled = 1;
            c->tiers[i].profile = TIER_PROFILE_AUTO;
            c->tiers[i].model[0] = 0;
            c->tiers[i].retries = (i == 0) ? 3 : 2;
            c->tiers[i].max_steps = (i == 0) ? 12 : ((i == 1) ? 16 : 24);
        }
    }
}

static char *trim_ws(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        e--;
    *e = 0;
    /* снимаем парные кавычки */
    if (e - s >= 2 && ((s[0] == '"' && e[-1] == '"') || (s[0] == '\'' && e[-1] == '\''))) {
        s++;
        e[-1] = 0;
    }
    return s;
}

static void ini_apply(Config *c, const char *key, const char *val)
{
    if (!key || !val) return;

    if (strcmp(key, "api_url") == 0) copy_str(c->api_url, sizeof(c->api_url), val);
    else if (strcmp(key, "models_url") == 0) copy_str(c->models_url, sizeof(c->models_url), val);
    else if (strcmp(key, "model") == 0) copy_str(c->model, sizeof(c->model), val);
    else if (strcmp(key, "temperature") == 0) c->temperature = atof(val);
    else if (strcmp(key, "max_steps") == 0) c->max_steps = atoi(val);
    else if (strcmp(key, "confirm") == 0) c->confirm = atoi(val);
    else if (strcmp(key, "stream") == 0) c->stream = atoi(val);
    else if (strcmp(key, "proxy_mode") == 0) c->proxy_mode = atoi(val);
    else if (strcmp(key, "proxy") == 0) copy_str(c->proxy, sizeof(c->proxy), val);
    else if (strcmp(key, "proxy_public_fallback") == 0) c->proxy_public_fallback = atoi(val);
    else if (strcmp(key, "last_good_proxy") == 0) copy_str(c->last_good_proxy, sizeof(c->last_good_proxy), val);
    else if (strcmp(key, "allow_bad_cert") == 0) c->allow_bad_cert = atoi(val);
    else if (strcmp(key, "theme") == 0) c->theme = atoi(val);
    else if (strcmp(key, "font_size") == 0) c->font_size = atoi(val);
    else if (strcmp(key, "auto_repair") == 0) c->auto_repair = atoi(val);
    else if (strcmp(key, "keep_history") == 0) c->keep_history = atoi(val);
    else if (strcmp(key, "vision_model") == 0) copy_str(c->vision_model, sizeof(c->vision_model), val);
    else if (strcmp(key, "send_screens") == 0) c->send_screens = atoi(val);
    else if (strcmp(key, "first_run_done") == 0) c->first_run_done = atoi(val);
    else if (strncmp(key, "tier", 4) == 0) {
        int idx = atoi(key + 4);
        if (idx >= 0 && idx < TIER_COUNT) {
            char sub[32];
            const char *dot = strchr(key, '.');
            if (dot) {
                copy_str(sub, sizeof(sub), dot + 1);
                if (strcmp(sub, "name") == 0) copy_str(c->tiers[idx].name, sizeof(c->tiers[idx].name), val);
                else if (strcmp(sub, "enabled") == 0) c->tiers[idx].enabled = atoi(val);
                else if (strcmp(sub, "profile") == 0) c->tiers[idx].profile = atoi(val);
                else if (strcmp(sub, "model") == 0) copy_str(c->tiers[idx].model, sizeof(c->tiers[idx].model), val);
                else if (strcmp(sub, "retries") == 0) c->tiers[idx].retries = atoi(val);
                else if (strcmp(sub, "max_steps") == 0) c->tiers[idx].max_steps = atoi(val);
            }
        }
    }
    else if (strcmp(key, "active_tier") == 0) c->active_tier = atoi(val);
}

void cfg_load(Config *c)
{
    wchar_t *path;
    char *text;
    size_t len = 0;
    char *p, *end;

    if (!c) return;
    /* При любой ошибке чтения остаются значения по умолчанию. */
    cfg_defaults(c);

    path = cfg_path(APP_INI_NAME);
    if (!path) return;
    text = file_read_u8(path, &len);
    xfree(path);
    if (!text) return;

    p = text;
    end = text + len;
    while (p < end) {
        char *nl = (char *)memchr(p, '\n', (size_t)(end - p));
        char *line = p;
        char *eq;
        size_t ll;
        if (nl) { *nl = 0; p = nl + 1; } else { p = end; }
        ll = strlen(line);
        if (ll == 0) continue;
        if (line[0] == '#' || line[0] == ';') continue;
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        ini_apply(c, trim_ws(line), trim_ws(eq + 1));
    }
    xfree(text);
}

/* Атомарная запись: временный файл + MoveFileExW. */
static int write_atomic_w(const wchar_t *path, const void *data, size_t len)
{
    wchar_t *tmp;
    HANDLE h;
    DWORD written = 0;
    int ok = 0;

    if (!path) return 0;
    {
        size_t n = wcslen(path);
        tmp = (wchar_t *)xmalloc((n + 4) * sizeof(wchar_t));
        wcscpy(tmp, path);
        wcscat(tmp, L"tmp");     /* <path>tmp — без разделителя */
    }

    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        if (len == 0 || (data && WriteFile(h, data, (DWORD)len, &written, NULL) &&
                         written == (DWORD)len)) {
            ok = 1;
        }
        CloseHandle(h);
    }
    if (ok) {
        if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            ok = 0;
    }
    if (!ok) DeleteFileW(tmp);
    xfree(tmp);
    return ok;
}

int cfg_save(const Config *c)
{
    Str s;
    wchar_t *path;
    int ok;

    if (!c) return -1;
    str_init(&s);
    str_addline(&s, "# Agent7XP — файл настроек (UTF-8). Строки вида key=value.");
    str_addline(&s, "# Комментарии начинаются с # или ;");
    str_addf(&s, "api_url=%s\n", c->api_url);
    str_addf(&s, "models_url=%s\n", c->models_url);
    str_addf(&s, "model=%s\n", c->model);
    str_addf(&s, "temperature=%.6g\n", c->temperature);
    str_addf(&s, "max_steps=%d\n", c->max_steps);
    str_addf(&s, "confirm=%d\n", c->confirm);
    str_addf(&s, "stream=%d\n", c->stream);
    str_addf(&s, "proxy_mode=%d\n", c->proxy_mode);
    str_addf(&s, "proxy=%s\n", c->proxy);
    str_addf(&s, "proxy_public_fallback=%d\n", c->proxy_public_fallback);
    str_addf(&s, "last_good_proxy=%s\n", c->last_good_proxy);
    str_addf(&s, "allow_bad_cert=%d\n", c->allow_bad_cert);
    str_addf(&s, "theme=%d\n", c->theme);
    str_addf(&s, "font_size=%d\n", c->font_size);
    str_addf(&s, "auto_repair=%d\n", c->auto_repair);
    str_addf(&s, "keep_history=%d\n", c->keep_history);
    str_addf(&s, "vision_model=%s\n", c->vision_model);
    str_addf(&s, "send_screens=%d\n", c->send_screens);
    str_addf(&s, "first_run_done=%d\n", c->first_run_done);
    {
        int i;
        for (i = 0; i < TIER_COUNT; i++) {
            str_addf(&s, "tier%d.name=%s\n", i, c->tiers[i].name);
            str_addf(&s, "tier%d.enabled=%d\n", i, c->tiers[i].enabled);
            str_addf(&s, "tier%d.profile=%d\n", i, c->tiers[i].profile);
            str_addf(&s, "tier%d.model=%s\n", i, c->tiers[i].model);
            str_addf(&s, "tier%d.retries=%d\n", i, c->tiers[i].retries);
            str_addf(&s, "tier%d.max_steps=%d\n", i, c->tiers[i].max_steps);
        }
    }
    str_addf(&s, "active_tier=%d\n", c->active_tier);

    path = cfg_path(APP_INI_NAME);
    ok = write_atomic_w(path, s.data ? s.data : "", s.len);
    xfree(path);
    str_free(&s);

    if (!ok) {
        log_msg("Не удалось сохранить файл настроек");
        return -1;
    }
    return 0;
}

/* ================= отпечаток ПК ================= */

static void lower_ascii_str(char *s)
{
    if (!s) return;
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
}

static int read_machine_guid(wchar_t *out, size_t cap)
{
    HKEY h = NULL;
    DWORD cb = (DWORD)(cap * sizeof(wchar_t));
    DWORD type = 0;
    static const DWORD flags[3] = { KEY_READ,
                                    KEY_READ | KEY_WOW64_64KEY,
                                    KEY_READ | KEY_WOW64_32KEY };
    int i;

    out[0] = 0;
    for (i = 0; i < 3; i++) {
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography",
                          0, flags[i], &h) != ERROR_SUCCESS)
            continue;
        cb = (DWORD)(cap * sizeof(wchar_t));
        if (RegQueryValueExW(h, L"MachineGuid", NULL, &type, (LPBYTE)out, &cb) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ) && out[0]) {
            RegCloseKey(h);
            return 1;
        }
        RegCloseKey(h);
        h = NULL;
    }
    out[0] = 0;
    return 0;
}

/* Склеивает MachineGuid + серийный номер тома C: + имя компьютера, в нижнем регистре.
 * Возвращает malloc-строку UTF-8 (освобождается через xfree). */
static char *machine_fingerprint(void)
{
    Str s;
    wchar_t wbuf[256];
    wchar_t cname[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD cn = (DWORD)(sizeof(cname) / sizeof(cname[0]));
    DWORD serial = 0;
    char *u8;

    str_init(&s);

    if (read_machine_guid(wbuf, sizeof(wbuf) / sizeof(wbuf[0]))) {
        u8 = w_to_u8(wbuf);
        if (u8) { lower_ascii_str(u8); str_addz(&s, u8); xfree(u8); }
    } else {
        str_addz(&s, "no-guid");
    }
    str_addch(&s, '|');

    if (GetVolumeInformationW(L"C:\\", NULL, 0, &serial, NULL, NULL, NULL, 0))
        str_addf(&s, "%08lx", (unsigned long)serial);
    else
        str_addz(&s, "no-vol");
    str_addch(&s, '|');

    if (GetComputerNameW(cname, &cn)) {
        u8 = w_to_u8(cname);
        if (u8) { lower_ascii_str(u8); str_addz(&s, u8); xfree(u8); }
    } else {
        str_addz(&s, "no-name");
    }

    return str_take(&s);
}

/* ================= крипто-обвязка ================= */

#define KS_SIG        "A7K1"
#define KS_VERSION    1u
#define KS_MODE_PC    0u
#define KS_MODE_PASS  1u
#define KS_SALT_LEN   16
#define KS_NONCE_LEN  12
#define KS_TAG_LEN    16
#define KS_HDR_LEN    (4 + 4 + 4 + KS_SALT_LEN + KS_NONCE_LEN)   /* 40 */
#define KS_PBKDF2_ITERS 200000u

typedef struct {
    unsigned int   version;
    unsigned int   mode;
    unsigned char  salt[KS_SALT_LEN];
    unsigned char  nonce[KS_NONCE_LEN];
    unsigned char  hdr[KS_HDR_LEN];
    unsigned char *ct;        /* malloc */
    size_t         ct_len;
    unsigned char  tag[KS_TAG_LEN];
} KsBlob;

static void put_u32_le(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static unsigned int get_u32_le(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static void ks_blob_free(KsBlob *b)
{
    if (!b) return;
    if (b->ct) { secure_zero(b->ct, b->ct_len); xfree(b->ct); }
    secure_zero(b->salt, sizeof(b->salt));
    secure_zero(b->nonce, sizeof(b->nonce));
    secure_zero(b->tag, sizeof(b->tag));
    b->ct = NULL;
    b->ct_len = 0;
}

static int derive_key(const char *password, const unsigned char *salt,
                      unsigned char key[32])
{
    int rc;
    if (!password) return -1;
    rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                       (const unsigned char *)password, strlen(password),
                                       salt, KS_SALT_LEN, KS_PBKDF2_ITERS, 32, key);
    return (rc == 0) ? 0 : -1;
}

/* Зашифровать и записать хранилище. */
static int ks_write(const unsigned char *plain, size_t len, unsigned int mode,
                    const char *password)
{
    unsigned char key[32];
    unsigned char hdr[KS_HDR_LEN];
    unsigned char *out = NULL;
    wchar_t *path = NULL;
    mbedtls_gcm_context gcm;
    int rc = -1;
    int gcm_inited = 0;

    if (!plain || !password) return -1;

    memcpy(hdr, KS_SIG, 4);
    put_u32_le(hdr + 4, KS_VERSION);
    put_u32_le(hdr + 8, mode);
    if (a7_random(hdr + 12, KS_SALT_LEN) != 0) return -1;
    if (a7_random(hdr + 28, KS_NONCE_LEN) != 0) return -1;

    out = (unsigned char *)xmalloc(KS_HDR_LEN + len + KS_TAG_LEN);

    if (derive_key(password, hdr + 12, key) != 0) goto done;

    mbedtls_gcm_init(&gcm);
    gcm_inited = 1;
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) != 0) goto done;
    if (mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, len,
                                  hdr + 28, KS_NONCE_LEN,
                                  hdr, KS_HDR_LEN,
                                  plain, out + KS_HDR_LEN,
                                  KS_TAG_LEN, out + KS_HDR_LEN + len) != 0)
        goto done;

    memcpy(out, hdr, KS_HDR_LEN);

    path = cfg_path(APP_KEYS_NAME);
    if (!path) goto done;
    if (!write_atomic_w(path, out, KS_HDR_LEN + len + KS_TAG_LEN)) {
        log_msg("Не удалось записать хранилище ключей");
        goto done;
    }
    rc = 0;

done:
    if (gcm_inited) mbedtls_gcm_free(&gcm);
    if (out) { secure_zero(out, KS_HDR_LEN + len + KS_TAG_LEN); xfree(out); }
    secure_zero(key, sizeof(key));
    secure_zero(hdr, sizeof(hdr));
    xfree(path);
    return rc;
}

/* Прочитать файл хранилища. 0 = ок, -1 = файла нет, -2 = файл повреждён. */
static int ks_read(KsBlob *b)
{
    wchar_t *path;
    char *raw;
    size_t n = 0;
    int rc = -2;

    memset(b, 0, sizeof(*b));
    path = cfg_path(APP_KEYS_NAME);
    if (!path) return -2;
    if (!file_exists_w(path)) { xfree(path); return -1; }
    raw = file_read_raw(path, &n);
    xfree(path);
    if (!raw) return -2;

    if (n < (size_t)(KS_HDR_LEN + KS_TAG_LEN)) goto done;
    if (memcmp(raw, KS_SIG, 4) != 0) goto done;
    b->version = get_u32_le((const unsigned char *)raw + 4);
    b->mode = get_u32_le((const unsigned char *)raw + 8);
    if (b->version != KS_VERSION) goto done;
    if (b->mode != KS_MODE_PC && b->mode != KS_MODE_PASS) goto done;

    memcpy(b->hdr, raw, KS_HDR_LEN);
    memcpy(b->salt, raw + 12, KS_SALT_LEN);
    memcpy(b->nonce, raw + 28, KS_NONCE_LEN);
    b->ct_len = n - KS_HDR_LEN - KS_TAG_LEN;
    b->ct = (unsigned char *)xmalloc(b->ct_len ? b->ct_len : 1);
    if (b->ct_len) memcpy(b->ct, raw + KS_HDR_LEN, b->ct_len);
    memcpy(b->tag, raw + KS_HDR_LEN + b->ct_len, KS_TAG_LEN);
    rc = 0;

done:
    secure_zero(raw, n);
    xfree(raw);
    if (rc != 0) ks_blob_free(b);
    return rc;
}

/* Расшифровать блоб паролем. plain — malloc, длина в *plen. */
static int ks_decrypt(const KsBlob *b, const char *password, char **plain, size_t *plen)
{
    unsigned char key[32];
    unsigned char *out = NULL;
    mbedtls_gcm_context gcm;
    int rc = -1;
    int gcm_inited = 0;

    if (!b || !b->ct || !password) return -1;

    out = (unsigned char *)xmalloc(b->ct_len + 1);
    if (derive_key(password, b->salt, key) != 0) goto done;

    mbedtls_gcm_init(&gcm);
    gcm_inited = 1;
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) != 0) goto done;
    if (mbedtls_gcm_auth_decrypt(&gcm, b->ct_len,
                                 b->nonce, KS_NONCE_LEN,
                                 b->hdr, KS_HDR_LEN,
                                 b->tag, KS_TAG_LEN,
                                 b->ct, out) != 0)
        goto done;

    out[b->ct_len] = 0;
    *plain = (char *)out;
    *plen = b->ct_len;
    out = NULL;
    rc = 0;

done:
    if (gcm_inited) mbedtls_gcm_free(&gcm);
    if (out) { secure_zero(out, b->ct_len + 1); xfree(out); }
    secure_zero(key, sizeof(key));
    return rc;
}

/* ================= состояние хранилища ================= */

static KeyEntry g_keys[KEYSTORE_MAX];
static int      g_key_count = 0;
static int      g_ks_locked = 0;
static int      g_ks_reentry = 0;
static unsigned int g_ks_mode = KS_MODE_PC;
static char    *g_ks_pass = NULL;      /* текущий пароль (только в памяти) */
static int      g_ks_loaded = 0;

static void keys_clear_entries(void)
{
    int i;
    for (i = 0; i < g_key_count; i++) {
        if (g_keys[i].secret) {
            secure_zero(g_keys[i].secret, strlen(g_keys[i].secret));
            xfree(g_keys[i].secret);
            g_keys[i].secret = NULL;
        }
        secure_zero(g_keys[i].label, sizeof(g_keys[i].label));
        secure_zero(g_keys[i].provider, sizeof(g_keys[i].provider));
        secure_zero(g_keys[i].url, sizeof(g_keys[i].url));
        secure_zero(g_keys[i].model, sizeof(g_keys[i].model));
        secure_zero(g_keys[i].proxy, sizeof(g_keys[i].proxy));
        g_keys[i].proxy_mode = 0;
    }
    g_key_count = 0;
}

static void ks_set_pass(const char *pass)
{
    if (g_ks_pass) { secure_zero(g_ks_pass, strlen(g_ks_pass)); xfree(g_ks_pass); }
    g_ks_pass = NULL;
    if (pass && *pass) {
        g_ks_pass = xstrdup(pass);
    }
}

/* Текущий пароль для перешифровки (malloc). */
static char *ks_current_password(void)
{
    if (g_ks_mode == KS_MODE_PASS) {
        if (!g_ks_pass) return NULL;
        return xstrdup(g_ks_pass);
    }
    return machine_fingerprint();
}

static char *entries_to_json(size_t *out_len)
{
    Str s;
    int i;
    str_init(&s);
    str_addch(&s, '[');
    for (i = 0; i < g_key_count; i++) {
        if (i) str_addch(&s, ',');
        str_addch(&s, '{');
        json_write_key(&s, "label");
        json_write_str(&s, g_keys[i].label);
        str_addch(&s, ',');
        json_write_key(&s, "provider");
        json_write_str(&s, g_keys[i].provider);
        str_addch(&s, ',');
        json_write_key(&s, "url");
        json_write_str(&s, g_keys[i].url);
        str_addch(&s, ',');
        json_write_key(&s, "model");
        json_write_str(&s, g_keys[i].model);
        str_addch(&s, ',');
        json_write_key(&s, "proxy_mode");
        json_write_num(&s, (double)g_keys[i].proxy_mode);
        str_addch(&s, ',');
        json_write_key(&s, "proxy");
        json_write_str(&s, g_keys[i].proxy);
        str_addch(&s, ',');
        json_write_key(&s, "secret");
        json_write_str(&s, g_keys[i].secret ? g_keys[i].secret : "");
        str_addch(&s, '}');
    }
    str_addch(&s, ']');
    if (out_len) *out_len = s.len;
    return str_take(&s);
}

static int entries_from_json(const char *text, size_t len)
{
    char err[128];
    JVal *root;
    size_t i, n;

    keys_clear_entries();
    err[0] = 0;
    root = json_parse(text, len, err, sizeof(err));
    if (!root || root->type != J_ARR) {
        if (root) json_free(root);
        return -1;
    }
    n = json_count(root);
    for (i = 0; i < n && g_key_count < KEYSTORE_MAX; i++) {
        const JVal *it = json_at(root, i);
        KeyEntry *e;
        const char *sec;
        if (!it || it->type != J_OBJ) continue;
        e = &g_keys[g_key_count];
        memset(e, 0, sizeof(*e));
        copy_str(e->label, sizeof(e->label), json_get_str(it, "label", ""));
        copy_str(e->provider, sizeof(e->provider), json_get_str(it, "provider", ""));
        copy_str(e->url, sizeof(e->url), json_get_str(it, "url", ""));
        /* старые файлы без поля "model" — считаем модель пустой */
        copy_str(e->model, sizeof(e->model), json_get_str(it, "model", ""));
        e->proxy_mode = json_get_int(it, "proxy_mode", 0);
        if (e->proxy_mode < 0 || e->proxy_mode > 2) e->proxy_mode = 0;
        copy_str(e->proxy, sizeof(e->proxy), json_get_str(it, "proxy", ""));
        sec = json_get_str(it, "secret", "");
        e->secret = xstrdup(sec ? sec : "");
        g_key_count++;
    }
    json_free(root);
    return 0;
}

/* Перешифровать хранилище текущим состоянием. */
static int ks_save_current(void)
{
    char *plain;
    char *pw;
    size_t len = 0;
    int rc;

    if (g_ks_locked) return -1;
    plain = entries_to_json(&len);
    if (!plain) return -1;
    pw = ks_current_password();
    if (!pw) { secure_zero(plain, len); xfree(plain); return -1; }

    rc = ks_write((const unsigned char *)plain, len, g_ks_mode, pw);

    secure_zero(plain, len);
    xfree(plain);
    secure_zero(pw, strlen(pw));
    xfree(pw);
    return rc;
}

/* ================= публичный API хранилища ================= */

static int keys_try_passwords(const KsBlob *b, const char *pass)
{
    char *plain = NULL;
    size_t plen = 0;
    int ok = 0;

    if (pass && *pass) {
        if (ks_decrypt(b, pass, &plain, &plen) == 0) {
            ok = 1;
        }
    }
    if (!ok && b->mode == KS_MODE_PC) {
        char *fp = machine_fingerprint();
        if (fp) {
            if (ks_decrypt(b, fp, &plain, &plen) == 0) ok = 1;
            secure_zero(fp, strlen(fp));
            xfree(fp);
        }
    }
    if (!ok) return -1;

    if (entries_from_json(plain, plen) != 0) {
        secure_zero(plain, plen);
        xfree(plain);
        keys_clear_entries();
        return -1;
    }
    secure_zero(plain, plen);
    xfree(plain);
    return 0;
}

int keys_init(void)
{
    KsBlob b;
    int r;

    cfg_lock();
    keys_clear_entries();
    ks_set_pass(NULL);
    g_ks_locked = 0;
    g_ks_reentry = 0;
    g_ks_mode = KS_MODE_PC;
    g_ks_loaded = 0;

    r = ks_read(&b);
    if (r == -1) {
        /* Файла нет — пустое хранилище, это не ошибка. */
        g_ks_loaded = 1;
        cfg_unlock();
        return 0;
    }
    if (r != 0) {
        g_ks_locked = 1;
        g_ks_reentry = 1;
        cfg_unlock();
        log_msg("Хранилище ключей повреждено или неизвестного формата");
        return -1;
    }

    g_ks_mode = b.mode;
    if (b.mode == KS_MODE_PASS) {
        /* Нужен пароль пользователя. */
        g_ks_locked = 1;
        g_ks_reentry = 0;
        ks_blob_free(&b);
        cfg_unlock();
        return -1;
    }

    if (keys_try_passwords(&b, NULL) != 0) {
        keys_clear_entries();
        g_ks_locked = 1;
        g_ks_reentry = 1;
        ks_blob_free(&b);
        cfg_unlock();
        log_msg("Не удалось расшифровать хранилище ключей на этом ПК");
        return -1;
    }
    ks_blob_free(&b);
    g_ks_loaded = 1;
    cfg_unlock();
    return 0;
}

int keys_unlock(const char *passphrase)
{
    KsBlob b;
    int rc;

    if (!passphrase || !*passphrase) return -1;

    cfg_lock();
    if (ks_read(&b) != 0) {
        keys_clear_entries();
        g_ks_locked = 1;
        g_ks_reentry = 1;
        cfg_unlock();
        return -1;
    }
    g_ks_mode = b.mode;
    rc = keys_try_passwords(&b, passphrase);
    ks_blob_free(&b);
    if (rc != 0) {
        keys_clear_entries();
        g_ks_locked = 1;
        g_ks_reentry = (g_ks_mode == KS_MODE_PC) ? 1 : 0;
        cfg_unlock();
        return -1;
    }
    if (g_ks_mode == KS_MODE_PASS) ks_set_pass(passphrase);
    g_ks_locked = 0;
    g_ks_reentry = 0;
    g_ks_loaded = 1;
    cfg_unlock();
    return 0;
}

int keys_count(void)
{
    int n;
    cfg_lock();
    n = g_ks_locked ? 0 : g_key_count;
    cfg_unlock();
    return n;
}

const KeyEntry *keys_at(int i)
{
    const KeyEntry *e = NULL;
    cfg_lock();
    if (!g_ks_locked && i >= 0 && i < g_key_count) e = &g_keys[i];
    cfg_unlock();
    return e;
}

int keys_add(const char *label, const char *provider, const char *url,
             const char *model, const char *secret)
{
    return keys_add_ex(label, provider, url, model, 0, NULL, secret);
}

int keys_add_ex(const char *label, const char *provider, const char *url,
                const char *model, int proxy_mode, const char *proxy, const char *secret)
{
    KeyEntry *e;

    if (!secret || !*secret) return -1;

    cfg_lock();
    if (g_ks_locked) { cfg_unlock(); return -1; }
    if (g_key_count >= KEYSTORE_MAX) {
        cfg_unlock();
        log_msg("Хранилище ключей заполнено (максимум %d)", KEYSTORE_MAX);
        return -1;
    }
    e = &g_keys[g_key_count];
    memset(e, 0, sizeof(*e));
    copy_str(e->label, sizeof(e->label), label ? label : "");
    copy_str(e->provider, sizeof(e->provider), provider ? provider : "");
    copy_str(e->url, sizeof(e->url), url ? url : "");
    copy_str(e->model, sizeof(e->model), model ? model : "");
    e->proxy_mode = (proxy_mode >= 0 && proxy_mode <= 2) ? proxy_mode : 0;
    copy_str(e->proxy, sizeof(e->proxy), proxy ? proxy : "");
    e->secret = xstrdup(secret);
    g_key_count++;

    if (ks_save_current() != 0) {
        /* откат */
        secure_zero(e->secret, strlen(e->secret));
        xfree(e->secret);
        memset(e, 0, sizeof(*e));
        g_key_count--;
        cfg_unlock();
        log_msg("Не удалось сохранить хранилище ключей после добавления");
        return -1;
    }
    cfg_unlock();
    return 0;
}

int keys_update(int idx, const char *label, const char *provider, const char *url,
                 const char *model, int proxy_mode, const char *proxy, const char *secret)
{
    KeyEntry *e;
    KeyEntry old_entry;
    KeyEntry new_entry;
    char *new_secret = NULL;

    cfg_lock();
    if (g_ks_locked || idx < 0 || idx >= g_key_count) { cfg_unlock(); return -1; }
    e = &g_keys[idx];
    old_entry = *e;
    new_entry = *e;

    if (label) copy_str(new_entry.label, sizeof(new_entry.label), label);
    if (provider) copy_str(new_entry.provider, sizeof(new_entry.provider), provider);
    if (url) copy_str(new_entry.url, sizeof(new_entry.url), url);
    if (model) copy_str(new_entry.model, sizeof(new_entry.model), model);
    if (proxy) {
        new_entry.proxy_mode = (proxy_mode >= 0 && proxy_mode <= 2) ? proxy_mode : 0;
        copy_str(new_entry.proxy, sizeof(new_entry.proxy), proxy);
    }
    if (secret && *secret) {
        new_secret = xstrdup(secret);
        if (!new_secret) { cfg_unlock(); return -1; }
        new_entry.secret = new_secret;
    }
    *e = new_entry;

    if (ks_save_current() != 0) {
        *e = old_entry;
        if (new_secret) {
            secure_zero(new_secret, strlen(new_secret));
            xfree(new_secret);
        }
        cfg_unlock();
        log_msg("Не удалось сохранить хранилище ключей после изменения");
        return -1;
    }
    if (new_secret && old_entry.secret) {
        secure_zero(old_entry.secret, strlen(old_entry.secret));
        xfree(old_entry.secret);
    }
    cfg_unlock();
    return 0;
}

int keys_remove(int idx)
{
    int i;
    KeyEntry removed;

    cfg_lock();
    if (g_ks_locked || idx < 0 || idx >= g_key_count) { cfg_unlock(); return -1; }

    removed = g_keys[idx];
    for (i = idx; i + 1 < g_key_count; i++)
        g_keys[i] = g_keys[i + 1];
    memset(&g_keys[g_key_count - 1], 0, sizeof(KeyEntry));
    g_key_count--;

    if (ks_save_current() != 0) {
        for (i = g_key_count; i > idx; i--)
            g_keys[i] = g_keys[i - 1];
        g_keys[idx] = removed;
        g_key_count++;
        cfg_unlock();
        log_msg("Не удалось сохранить хранилище ключей после удаления");
        return -1;
    }
    if (removed.secret) {
        secure_zero(removed.secret, strlen(removed.secret));
        xfree(removed.secret);
        removed.secret = NULL;
    }
    cfg_unlock();
    return 0;
}

int keys_set_passphrase(const char *pass)
{
    unsigned int new_mode;
    char *old_pass = NULL;
    int rc;

    cfg_lock();
    if (g_ks_locked || !g_ks_loaded) {
        cfg_unlock();
        log_msg("Нельзя сменить пароль: хранилище ключей не расшифровано");
        return -1;
    }

    new_mode = (pass && *pass) ? KS_MODE_PASS : KS_MODE_PC;

    /* Перешифровываем текущими секретами новым способом. */
    {
        char *plain;
        size_t len = 0;
        char *new_pw;

        plain = entries_to_json(&len);
        if (!plain) { cfg_unlock(); return -1; }
        if (new_mode == KS_MODE_PASS) {
            new_pw = xstrdup(pass);
        } else {
            new_pw = machine_fingerprint();
        }
        if (!new_pw) { secure_zero(plain, len); xfree(plain); cfg_unlock(); return -1; }

        rc = ks_write((const unsigned char *)plain, len, new_mode, new_pw);

        secure_zero(plain, len);
        xfree(plain);
        secure_zero(new_pw, strlen(new_pw));
        xfree(new_pw);
    }

    if (rc != 0) {
        cfg_unlock();
        log_msg("Не удалось перешифровать хранилище ключей");
        return -1;
    }

    old_pass = g_ks_pass;
    g_ks_pass = NULL;
    if (old_pass) { secure_zero(old_pass, strlen(old_pass)); xfree(old_pass); }
    g_ks_mode = new_mode;
    if (new_mode == KS_MODE_PASS) ks_set_pass(pass);

    cfg_unlock();
    return 0;
}

int keys_has_passphrase(void)
{
    int r;
    cfg_lock();
    r = (g_ks_mode == KS_MODE_PASS) ? 1 : 0;
    cfg_unlock();
    return r;
}

int keys_locked(void)
{
    int r;
    cfg_lock();
    r = g_ks_locked;
    cfg_unlock();
    return r;
}

int keys_needs_reentry(void)
{
    int r;
    cfg_lock();
    r = g_ks_reentry;
    cfg_unlock();
    return r;
}

/* ================= встроенный ключ ================= */

static char *g_builtin_key = NULL;
static int   g_builtin_ready = 0;

static char *builtin_decode(void)
{
    unsigned char h[32];
    unsigned char block[32];
    unsigned char in[32 + 4];
    unsigned char *plain;
    size_t len, i;
    unsigned int blk;

    if (a7_builtin_key_blob_len == 0) return NULL;
    len = (size_t)a7_builtin_key_blob_len;

    if (mbedtls_sha256((const unsigned char *)A7_BUILTIN_KEY_SEED,
                       strlen(A7_BUILTIN_KEY_SEED), h, 0) != 0)
        return NULL;

    plain = (unsigned char *)xmalloc(len + 1);
    memcpy(in, h, 32);

    for (i = 0; i < len; i++) {
        if (i % 32 == 0) {
            blk = (unsigned int)(i / 32);
            put_u32_le(in + 32, blk);
            if (mbedtls_sha256(in, sizeof(in), block, 0) != 0) {
                secure_zero(plain, len + 1);
                xfree(plain);
                secure_zero(h, sizeof(h));
                secure_zero(block, sizeof(block));
                secure_zero(in, sizeof(in));
                return NULL;
            }
        }
        plain[i] = (unsigned char)(a7_builtin_key_blob[i] ^ block[i % 32]);
    }
    plain[len] = 0;

    secure_zero(h, sizeof(h));
    secure_zero(block, sizeof(block));
    secure_zero(in, sizeof(in));
    return (char *)plain;
}

const char *builtin_key(void)
{
    char *k;
    cfg_lock();
    if (!g_builtin_ready) {
        g_builtin_key = builtin_decode();
        g_builtin_ready = 1;
    }
    k = g_builtin_key;
    cfg_unlock();
    return k;
}

const char *builtin_key_provider(void)
{
    return a7_builtin_key_provider;
}

const char *builtin_key_url(void)
{
    return a7_builtin_key_url;
}

/* ================= зачистка ================= */

void keys_wipe(void)
{
    cfg_lock();
    keys_clear_entries();
    ks_set_pass(NULL);
    g_ks_locked = 0;
    g_ks_reentry = 0;
    g_ks_mode = KS_MODE_PC;
    g_ks_loaded = 0;

    if (g_builtin_key) {
        secure_zero(g_builtin_key, strlen(g_builtin_key));
        xfree(g_builtin_key);
        g_builtin_key = NULL;
    }
    g_builtin_ready = 0;
    cfg_unlock();
}
