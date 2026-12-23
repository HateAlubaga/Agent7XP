/* Agent7XP — конфигурация и шифрованное хранилище API-ключей. */
#ifndef A7_CFG_H
#define A7_CFG_H

#include "util.h"

/* ---------------- режимы маршрутизации ----------------
 * Пользователь видит только 2–3 понятных режима («Быстро», «Обычно»,
 * «Тщательно»), а администратор один раз привязывает к каждому режиму
 * профиль подключения (ключ + URL + модель) и число попыток. */

#define TIER_COUNT 3
#define TIER_PROFILE_AUTO (-1)

typedef struct {
    char name[64];      /* как видит пользователь: "Быстро" */
    int  enabled;       /* 0 — режим скрыт */
    int  profile;       /* индекс профиля в хранилище ключей; -1 = авто */
    char model[128];    /* модель для режима; пусто = модель профиля */
    int  retries;       /* сколько раз пробовать этот профиль до перехода к следующему */
    int  max_steps;     /* лимит шагов агента; 0 = общий из настроек */
} Tier;

typedef struct {
    char   api_url[512];        /* полный URL chat/completions */
    char   models_url[512];     /* URL списка моделей (GET) */
    char   model[128];
    double temperature;
    int    max_steps;           /* лимит шагов агента за один запрос */
    int    confirm;             /* спрашивать подтверждение перед опасными действиями */
    int    stream;              /* потоковый вывод ответа */
    int    proxy_mode;          /* 0 = авто (системный прокси), 1 = прямое, 2 = вручную */
    char   proxy[256];          /* "host:port" для режима 2 */
    int    proxy_public_fallback; /* 1 = если прямое соединение не работает,
                                   * пробовать публичные бесплатные прокси */
    char   last_good_proxy[128];/* последний сработавший публичный прокси (кэш) */
    int    allow_bad_cert;      /* не проверять сертификат (только для диагностики!) */
    int    theme;               /* 0 = светлая, 1 = тёмная */
    int    font_size;           /* размер шрифта чата, пт */
    int    auto_repair;         /* разрешить агенту самому чинить сеть */
    int    keep_history;        /* сколько сообщений держать в контексте */
    char   vision_model[128];   /* модель для анализа скриншотов */
    int    send_screens;        /* разрешить отправлять скриншоты в модель */
    int    first_run_done;      /* приветствие показано */
    Tier   tiers[TIER_COUNT];   /* режимы маршрутизации */
    int    active_tier;         /* выбранный пользователем режим, 0..TIER_COUNT-1 */
} Config;

void cfg_defaults(Config *c);
void cfg_load(Config *c);                /* читает agent7xp.ini; ошибки не фатальны */
int  cfg_save(const Config *c);
const wchar_t *cfg_dir(void);            /* рабочий каталог: рядом с EXE, иначе %APPDATA%\Agent7XP */
wchar_t *cfg_path(const wchar_t *name);  /* полный путь к файлу в рабочем каталоге, malloc */

/* ---------------- хранилище ключей ----------------
 * Ключи на диске — только в зашифрованном виде (AES-256-GCM, PBKDF2-HMAC-SHA256).
 * Ключ шифрования: пароль пользователя (если задан) либо «отпечаток» этого ПК
 * (MachineGuid + серийный номер тома + имя компьютера). В памяти секреты живут
 * только в расшифрованном виде и зачищаются при keys_wipe(). */

#define KEYSTORE_MAX 32

typedef struct {
    char  label[64];      /* как назвал пользователь: "Groq основной" */
    char  provider[32];   /* groq / openai / custom */
    char  url[512];       /* URL chat/completions для этого профиля; пусто = общий из настроек */
    char  model[128];     /* модель для этого профиля; пусто = общая из настроек */
    int   proxy_mode;     /* 0 = общие настройки, 1 = прямое, 2 = вручную */
    char  proxy[256];     /* "host:port" для режима 2 (например, для Gemini) */
    char *secret;         /* расшифрованный ключ, только в памяти */
} KeyEntry;

const char *profile_model(const Config *cfg, const KeyEntry *entry, int tier);

/* Параметры для добавления/изменения профиля. */
typedef struct {
    const char *label;
    const char *provider;
    const char *url;
    const char *model;
    int         proxy_mode;
    const char *proxy;
    const char *secret;   /* NULL при изменении — оставить прежний */
} KeyInput;

int   keys_init(void);        /* загрузка и расшифровка; 0 = ок, -1 = хранилище недоступно */
int   keys_unlock(const char *passphrase); /* расшифровать хранилище паролем; 0 = ок */
int   keys_count(void);
const KeyEntry *keys_at(int i);
int   keys_add(const char *label, const char *provider, const char *url,
               const char *model, const char *secret);
/* Расширенное добавление профиля с собственным прокси (proxy_mode: 0=общий,1=прямое,2=вручную). */
int   keys_add_ex(const char *label, const char *provider, const char *url,
                  const char *model, int proxy_mode, const char *proxy, const char *secret);
/* Изменение записи по индексу (secret == NULL — оставить прежний; proxy == NULL — не менять). */
int   keys_update(int idx, const char *label, const char *provider, const char *url,
                   const char *model, int proxy_mode, const char *proxy, const char *secret);
int   keys_remove(int idx);     /* удалить профиль; при ошибке записи состояние не меняется */
void  keys_wipe(void);        /* зачистить секреты в памяти */
int   keys_set_passphrase(const char *pass);  /* NULL или "" — сбросить пароль (привязка к ПК) */
int   keys_has_passphrase(void);
int   keys_locked(void);      /* 1 = не расшифровано: нужен пароль или повторный ввод ключей */
int   keys_needs_reentry(void);/* 1 = файл ключей есть, но расшифровать не удалось (другой ПК) */

/* Встроенный ключ (вшит в EXE в обфусцированном виде). Это НЕ криптозащита,
 * а лишь защита от случайного просмотра — см. README. */
const char *builtin_key(void);            /* NULL, если не встроен */
const char *builtin_key_provider(void);
const char *builtin_key_url(void);

#endif /* A7_CFG_H */
