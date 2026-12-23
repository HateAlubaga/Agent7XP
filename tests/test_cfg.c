/* Agent7XP — тест модуля конфигурации и шифрованного хранилища ключей. */
/* build_module.ps1 линкует тест без -I, поэтому заголовки подключаем по пути. */
#include "../src/cfg.h"
#include "../src/app.h"
#include "../src/util.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_fail = 0;
static int g_pass = 0;

static void check(int cond, const char *what)
{
    if (cond) { g_pass++; printf("  [ok]   %s\n", what); }
    else      { g_fail++; printf("  [FAIL] %s\n", what); }
}

static void check_str(const char *got, const char *want, const char *what)
{
    int ok = (got && want && strcmp(got, want) == 0);
    if (ok) { g_pass++; printf("  [ok]   %s\n", what); }
    else {
        g_fail++;
        printf("  [FAIL] %s (получено \"%s\", ожидалось \"%s\")\n",
               what, got ? got : "(null)", want ? want : "(null)");
    }
}

static void wprint(const wchar_t *w)
{
    char *u8 = w_to_u8(w);
    printf("%s", u8 ? u8 : "(null)");
    xfree(u8);
}

/* Удалить рабочие файлы, чтобы тест был детерминированным. */
static void clean_files(void)
{
    wchar_t *p;
    p = cfg_path(APP_KEYS_NAME); if (p) { file_delete_w(p); xfree(p); }
    p = cfg_path(APP_INI_NAME);  if (p) { file_delete_w(p); xfree(p); }
}

static void test_ini(void)
{
    Config a, b;

    printf("\n== cfg_defaults / cfg_save / cfg_load ==\n");

    cfg_defaults(&a);
    check_str(a.api_url, DEFAULT_API_URL, "api_url по умолчанию");
    check_str(a.models_url, DEFAULT_MODELS_URL, "models_url по умолчанию");
    check_str(a.model, DEFAULT_MODEL, "model по умолчанию");
    check_str(a.vision_model, DEFAULT_VISION_MODEL, "vision_model по умолчанию");
    check(a.temperature > 0.19 && a.temperature < 0.21, "temperature = 0.2");
    check(a.max_steps == 12, "max_steps = 12");
    check(a.confirm == 1 && a.stream == 1, "confirm = 1, stream = 1");
    check(a.proxy_mode == 0 && a.proxy[0] == 0, "proxy_mode = 0, proxy пуст");
    check(a.proxy_public_fallback == 0, "proxy_public_fallback = 0");
    check(a.last_good_proxy[0] == 0, "last_good_proxy пуст");
    check(a.allow_bad_cert == 0 && a.theme == 0, "allow_bad_cert = 0, theme = 0");
    check(a.font_size == 10 && a.auto_repair == 1, "font_size = 10, auto_repair = 1");
    check(a.keep_history == 24, "keep_history = 24");
    check(a.send_screens == 0 && a.first_run_done == 0, "send_screens = 0, first_run_done = 0");

    /* Меняем все поля, включая русские строки. */
    strcpy(a.api_url, "https://example.com/v1/chat/completions");
    strcpy(a.models_url, "https://example.com/v1/models");
    strcpy(a.model, "модель-тест");
    a.temperature = 0.75;
    a.max_steps = 7;
    a.confirm = 0;
    a.stream = 0;
    a.proxy_mode = 2;
    strcpy(a.proxy, "прокси.рф:8080");
    a.proxy_public_fallback = 1;
    strcpy(a.last_good_proxy, "1.2.3.4:3128");
    a.allow_bad_cert = 1;
    a.theme = 1;
    a.font_size = 13;
    a.auto_repair = 0;
    a.keep_history = 5;
    strcpy(a.vision_model, "зрение-модель");
    a.send_screens = 1;
    a.first_run_done = 1;
    {
        KeyEntry k = {0};
        strcpy(k.provider, "agent7xp");
        check(!strcmp(profile_model(&a,&k,0),"agent-fast"), "gateway fast");
        check(!strcmp(profile_model(&a,&k,1),"agent-normal"), "gateway normal");
        check(!strcmp(profile_model(&a,&k,2),"agent-deep"), "gateway deep");
        strcpy(k.provider, "custom");
        strcpy(k.model, "provider-specific");
        check(!strcmp(profile_model(&a,&k,0),"provider-specific"), "custom model unchanged");
    }

    check(cfg_save(&a) == 0, "cfg_save() вернул 0");

    memset(&b, 0xAA, sizeof(b));
    cfg_load(&b);
    check_str(b.api_url, a.api_url, "api_url прочитан");
    check_str(b.models_url, a.models_url, "models_url прочитан");
    check_str(b.model, a.model, "model прочитан (русский)");
    check(b.temperature > 0.74 && b.temperature < 0.76, "temperature прочитана");
    check(b.max_steps == 7, "max_steps прочитан");
    check(b.confirm == 0 && b.stream == 0, "confirm/stream прочитаны");
    check(b.proxy_mode == 2, "proxy_mode прочитан");
    check_str(b.proxy, a.proxy, "proxy прочитан (русский)");
    check(b.proxy_public_fallback == 1, "proxy_public_fallback прочитан");
    check_str(b.last_good_proxy, a.last_good_proxy, "last_good_proxy прочитан");
    check(b.allow_bad_cert == 1 && b.theme == 1, "allow_bad_cert/theme прочитаны");
    check(b.font_size == 13 && b.auto_repair == 0, "font_size/auto_repair прочитаны");
    check(b.keep_history == 5, "keep_history прочитан");
    check_str(b.vision_model, a.vision_model, "vision_model прочитан (русский)");
    check(b.send_screens == 1 && b.first_run_done == 1, "send_screens/first_run_done прочитаны");

    /* Ошибка чтения не должна ронять: файла нет -> значения по умолчанию. */
    {
        wchar_t *p = cfg_path(APP_INI_NAME);
        if (p) { file_delete_w(p); xfree(p); }
    }
    memset(&b, 0xAA, sizeof(b));
    cfg_load(&b);
    check_str(b.api_url, DEFAULT_API_URL, "нет файла -> значения по умолчанию");
}

static void test_keys_basic(void)
{
    const KeyEntry *e;

    printf("\n== keys_init / keys_add / keys_remove ==\n");

    clean_files();
    check(keys_init() == 0, "keys_init() на чистом каталоге = 0");
    check(keys_count() == 0, "хранилище пустое");
    check(keys_locked() == 0, "не заблокировано");
    check(keys_needs_reentry() == 0, "повторный ввод не нужен");
    check(keys_has_passphrase() == 0, "привязка к ПК");

    check(keys_add("Groq основной", "groq", "https://api.groq.com/openai/v1/chat/completions",
                   "llama-3.3-70b-versatile", "secret-groq-AAA111") == 0,
          "keys_add #1");
    check(keys_add("OpenAI запасной", "openai", "https://api.openai.com/v1/chat/completions",
                   NULL, "secret-openai-BBB222") == 0,
          "keys_add #2 (model = NULL)");
    check(keys_count() == 2, "keys_count() == 2");

    e = keys_at(0);
    check(e != NULL, "keys_at(0) не NULL");
    if (e) {
        check_str(e->label, "Groq основной", "label #1 (русский)");
        check_str(e->provider, "groq", "provider #1");
        check_str(e->url, "https://api.groq.com/openai/v1/chat/completions", "url #1");
        check_str(e->model, "llama-3.3-70b-versatile", "model #1");
        check_str(e->secret, "secret-groq-AAA111", "secret #1");
    }
    e = keys_at(1);
    if (e) {
        check_str(e->model, "", "model #2 пустой (NULL при добавлении)");
        check_str(e->secret, "secret-openai-BBB222", "secret #2");
    }
    check(keys_at(2) == NULL, "keys_at(2) == NULL (выход за границы)");

    check(keys_add("плохой", "x", "", "", "") == -1, "keys_add с пустым секретом = -1");
    check(keys_count() == 2, "счётчик не изменился");

    check(keys_remove(0) == 0, "keys_remove(0) = 0");
    check(keys_count() == 1, "после удаления 1 запись");
    e = keys_at(0);
    check(e && strcmp(e->secret, "secret-openai-BBB222") == 0, "осталась запись #2");
    check(keys_remove(5) == -1, "keys_remove(5) = -1");
}

static void test_keys_reload(void)
{
    const KeyEntry *e;

    printf("\n== перезапуск: привязка к ПК ==\n");

    keys_wipe();
    check(keys_count() == 0, "после keys_wipe() записей нет");

    check(keys_init() == 0, "keys_init() после wipe = 0 (расшифровка отпечатком ПК)");
    check(keys_locked() == 0, "не заблокировано");
    check(keys_count() == 1, "запись на месте");
    e = keys_at(0);
    check(e && strcmp(e->secret, "secret-openai-BBB222") == 0, "секрет расшифрован");
    check(e && strcmp(e->model, "") == 0, "model пустой после перезагрузки");

    /* Добавим запись с моделью и проверим, что она тоже переживает перезапуск. */
    check(keys_add_ex("Профиль с моделью", "custom", "http://127.0.0.1:8123/v1/chat/completions",
                      "qwen2.5-coder", 2, "127.0.0.1:9090",
                      "secret-custom-CCC333") == 0, "keys_add_ex с моделью и прокси");
    keys_wipe();
    check(keys_init() == 0, "keys_init() = 0");
    check(keys_count() == 2, "две записи");
    e = keys_at(1);
    check(e && strcmp(e->model, "qwen2.5-coder") == 0, "model прочитан обратно");
    check(e && strcmp(e->secret, "secret-custom-CCC333") == 0, "секрет прочитан обратно");
    check(e && e->proxy_mode == 2, "per-profile proxy_mode прочитан обратно");
    check(e && strcmp(e->proxy, "127.0.0.1:9090") == 0, "per-profile proxy прочитан обратно");
}

static void test_no_plaintext_on_disk(void)
{
    wchar_t *path;
    char *raw;
    size_t n = 0;

    printf("\n== на диске нет открытого текста ==\n");

    path = cfg_path(APP_KEYS_NAME);
    check(path != NULL, "путь к файлу ключей получен");
    if (!path) return;

    check(file_exists_w(path), "файл ключей существует");
    raw = file_read_raw(path, &n);
    xfree(path);
    check(raw != NULL, "файл ключей прочитан");
    if (!raw) return;

    check(n > 40, "размер файла больше заголовка");
    check(memcmp(raw, "A7K1", 4) == 0, "сигнатура A7K1");
    check(strstr(raw, "secret-openai-BBB222") == NULL, "секрет #2 не встречается в файле");
    check(strstr(raw, "secret-custom-CCC333") == NULL, "секрет #3 не встречается в файле");
    check(strstr(raw, "qwen2.5-coder") == NULL, "модель не встречается в файле");
    check(strstr(raw, "Профиль") == NULL, "label не встречается в файле");
    check(strstr(raw, "127.0.0.1:9090") == NULL, "прокси не встречается в файле открытым текстом");

    printf("  размер файла ключей: %lu байт\n", (unsigned long)n);
    xfree(raw);
}

static void test_passphrase(void)
{
    const KeyEntry *e;

    printf("\n== пароль ==\n");

    check(keys_set_passphrase("test-pass") == 0, "keys_set_passphrase(\"test-pass\") = 0");
    check(keys_has_passphrase() == 1, "keys_has_passphrase() == 1");
    check(keys_count() == 2, "записи на месте после перешифровки");

    keys_wipe();
    check(keys_init() == -1, "keys_init() без пароля = -1");
    check(keys_locked() == 1, "keys_locked() == 1");
    check(keys_count() == 0, "записи недоступны");
    check(keys_unlock("wrong-pass") == -1, "keys_unlock с неверным паролем = -1");
    check(keys_locked() == 1, "всё ещё заблокировано");
    check(keys_unlock("test-pass") == 0, "keys_unlock(\"test-pass\") = 0");
    check(keys_locked() == 0, "разблокировано");
    check(keys_count() == 2, "две записи");
    e = keys_at(0);
    check(e && strcmp(e->secret, "secret-openai-BBB222") == 0, "секрет #2 на месте");
    e = keys_at(1);
    check(e && strcmp(e->secret, "secret-custom-CCC333") == 0, "секрет #3 на месте");
    check(e && strcmp(e->model, "qwen2.5-coder") == 0, "model на месте");
    check(e && e->proxy_mode == 2 && strcmp(e->proxy, "127.0.0.1:9090") == 0,
          "прокси на месте после перешифровки");

    /* Возврат к привязке к ПК. */
    check(keys_set_passphrase(NULL) == 0, "keys_set_passphrase(NULL) = 0");
    check(keys_has_passphrase() == 0, "снова привязка к ПК");
    keys_wipe();
    check(keys_init() == 0, "keys_init() = 0 без пароля");
    check(keys_count() == 2, "записи на месте");
}

static void test_old_format_without_model(void)
{
    const KeyEntry *e;

    printf("\n== запись без поля model ==\n");

    check(keys_add("Без модели", "custom", "https://x/v1", NULL, "secret-nomodel-444") == 0,
          "keys_add с model = NULL");
    keys_wipe();
    check(keys_init() == 0, "загрузка прошла");
    e = keys_at(2);
    check(e != NULL, "запись доступна");
    if (e) {
        check_str(e->model, "", "model пустой");
        check_str(e->secret, "secret-nomodel-444", "секрет на месте");
    }
    check(keys_remove(2) == 0, "keys_remove(2) = 0");
}

static void test_builtin(void)
{
    printf("\n== встроенный ключ ==\n");
    check(builtin_key() == NULL, "тестовый empty_builtin не содержит ключа");
    check(builtin_key_provider() != NULL, "builtin_key_provider() не NULL");
    check(builtin_key_url() != NULL, "builtin_key_url() не NULL");
    check_str(builtin_key_url(), "", "тестовый built-in URL пуст: внешнего fallback нет");
    printf("  provider: %s\n", builtin_key_provider());
    printf("  url: %s\n", builtin_key_url());
}

static void test_write_failure_rollback(void)
{
    const KeyEntry *e;
    wchar_t *path = NULL;
    wchar_t *backup = NULL;
    int blocked = 0;
    int restored = 0;

    printf("\n== откат keys_update/remove при ошибке записи ==\n");

    path = cfg_path(APP_KEYS_NAME);
    backup = cfg_path(L"agent7xp.keys.rollback-backup");
    check(path != NULL && backup != NULL, "пути для rollback-теста получены");
    if (!path || !backup) goto done;

    file_delete_w(backup);
    if (!MoveFileExW(path, backup, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        check(0, "файл ключей временно перемещён в backup");
        goto done;
    }
    if (!CreateDirectoryW(path, NULL)) {
        check(0, "создана искусственная ошибка замены файла ключей");
        MoveFileExW(backup, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        goto done;
    }
    blocked = 1;

    /* Каталог по пути назначения нельзя заменить через MoveFileExW: tmp-файл
     * создаётся, но атомарная замена гарантированно завершается ошибкой. */
    check(keys_update(0, "ИЗМЕНЕНО", "changed", "http://127.0.0.1:1/",
                      "changed-model", 2, "127.0.0.1:9999",
                      "changed-secret") == -1,
          "keys_update возвращает -1 при ошибке записи");
    check(keys_count() == 2, "keys_update не меняет счётчик при ошибке");
    e = keys_at(0);
    check(e && strcmp(e->label, "OpenAI запасной") == 0, "label откачен после keys_update");
    check(e && strcmp(e->provider, "openai") == 0, "provider откачен после keys_update");
    check(e && strcmp(e->model, "") == 0, "model откачена после keys_update");
    check(e && e->proxy_mode == 0 && e->proxy[0] == 0, "proxy откачен после keys_update");
    check(e && strcmp(e->secret, "secret-openai-BBB222") == 0,
          "secret откачен после keys_update");

    check(keys_remove(0) == -1, "keys_remove возвращает -1 при ошибке записи");
    check(keys_count() == 2, "keys_remove не меняет счётчик при ошибке");
    e = keys_at(0);
    check(e && strcmp(e->secret, "secret-openai-BBB222") == 0,
          "удалённая запись восстановлена после keys_remove");
    e = keys_at(1);
    check(e && strcmp(e->secret, "secret-custom-CCC333") == 0 &&
          e->proxy_mode == 2 && strcmp(e->proxy, "127.0.0.1:9090") == 0,
          "соседняя запись и её proxy сохранены после keys_remove");

done:
    if (blocked) {
        if (!RemoveDirectoryW(path)) {
            check(0, "каталог-блокировщик удалён");
        } else if (!MoveFileExW(backup, path,
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            check(0, "исходный файл ключей восстановлен");
        } else {
            restored = 1;
        }
    }
    xfree(path);
    xfree(backup);

    if (restored) {
        keys_wipe();
        check(keys_init() == 0, "файл после rollback-теста читается");
        check(keys_count() == 2, "на диске остались обе исходные записи");
        e = keys_at(0);
        check(e && strcmp(e->secret, "secret-openai-BBB222") == 0,
              "содержимое на диске не изменилось");
    }
}

int main(void)
{
    const wchar_t *dir;

    printf("Agent7XP — тест cfg\n");
    dir = cfg_dir();
    printf("рабочий каталог: ");
    wprint(dir);
    printf("\n");

    test_ini();
    test_keys_basic();
    test_keys_reload();
    test_no_plaintext_on_disk();
    test_passphrase();
    test_old_format_without_model();
    test_write_failure_rollback();
    test_builtin();

    keys_wipe();
    clean_files();

    printf("\nИТОГО: успешно %d, ошибок %d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
