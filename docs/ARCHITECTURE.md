# Agent7XP — архитектура и контракты

Нативный ИИ-агент для Windows XP SP2+ / 7 / 8 / 10 / 11.
Один 32-битный EXE, без установки, без внешних зависимостей.

## 1. Ключевые решения

| Решение | Почему |
|---|---|
| Чистый C (C99), Win32 API, MinGW-w64 i686 (msvcrt) | Единственный способ получить один EXE, работающий на XP и Win11 |
| Собственный TLS (mbedTLS 3.6 LTS, статически) | У XP нет TLS 1.2/1.3 в системе; Schannel не подходит |
| `_WIN32_WINNT=0x0501` | Компилятор не даёт случайно вызвать API новее XP |
| Подсистема PE 5.1 | Иначе XP откажется запускать файл |
| RichEdit для чата | Есть на всех Windows, умеет цвета и форматирование |
| Весь текст внутри — UTF-8, UI — UTF-16 | Единообразие с API и JSON |

## 2. Структура проекта

```
agent7xp/
  src/            исходники приложения
  third_party/    mbedtls (include + library), без правок кроме mbedtls_config.h
  certs/          cacert.pem — источник для src/ca_bundle.c
  res/            app.rc, иконки, манифест
  build/          build.ps1, объектные файлы
  tests/          консольные тесты (tests/test_<имя>.c -> build/test_<имя>.exe)
  tools/          gen_ca.py, dl.ps1 — вспомогательные скрипты
  dist/           Agent7XP.exe
  docs/           этот документ
```

## 3. Правила кода (обязательны для всех модулей)

1. **Только API, доступный в Windows XP SP2.** Запрещены: `FlsAlloc`, `FlsFree`,
   `InitializeCriticalSectionEx`, `GetTickCount64`, `CreateFile2`, `GetDpiForWindow`,
   `SetProcessDPIAware`, `GetFileInformationByHandleEx`, `SetFileInformationByHandle`,
   `PathCch*`, `BCrypt*`, `GetFinalPathNameByHandleW`, `RegGetValueW` (есть в XP, но
   осторожно), любые API из Vista+. Если сомневаешься — грузи DLL динамически
   (`LoadLibraryW` + `GetProcAddress`) и проверяй наличие функции.
2. **Никакого C++**, никаких исключений, никакого STL. Только C99 + Win32.
3. **Память**: `xmalloc/xcalloc/xrealloc/xstrdup/xfree` из `util.h`. Не вызывать
   `free()` напрямую на строках из `str_take()` — только `xfree()`.
4. **Строки**: внутри модулей UTF-8 (`char*`), для Win32 — `u8_to_w()` / `w_to_u8()`.
5. **Строковые буферы**: использовать `Str` из `util.h`; `printf`-семейство только
   через `str_addf`/`str_addline` (внутри — `_vsnprintf`, есть в msvcrt на XP).
6. **Потоки**: только `CreateThread` (не pthread, не `_beginthreadex`).
   Общие данные — через `CRITICAL_SECTION` или `Interlocked*`.
7. **Никаких глобальных изменяемых буферов** без синхронизации.
8. **Возврат ошибок**: функции возвращают `int` (0 = успех) или `char*` (результат,
   освобождается через `xfree`) — как указано в контракте.
9. **Все сообщения пользователю — по-русски**, UTF-8.
10. **Логирование**: `log_msg()` для значимых событий и ошибок. Секреты (ключи,
    пароли) в лог не писать никогда.
11. **Длинные операции** обязаны проверять `ctx->stop_flag` и вызывать
    `ctx->progress(...)`, если он не NULL.
12. **Код должен компилироваться без предупреждений** при флагах сборки
    (`-Wall -Wextra`).

## 4. Контракты модулей

Источник истины — заголовки в `src/`. Кратко:

- `util.h` — память, `Str`, UTF-8/UTF-16, файлы, лог, `is_admin()`.
- `json.h` — парсер/запись JSON. Уже реализован (`src/json.c`).
- `crypto_rand.h` — `a7_random()`, `a7_entropy_setup()`,
  реализация `mbedtls_platform_entropy_poll` (CryptGenRandom, XP-совместимо).
- `ca_bundle.h` — вшитые корневые сертификаты: `a7_ca_bundle[]` + таблица
  `a7_ca_certs[]` (границы каждого DER-сертификата).
- `net.h` — TLS + HTTP + «лестница» подключений + диагностика.
- `cfg.h` — конфигурация и шифрованное хранилище ключей.
- `tools.h` — каталог действий агента и их выполнение.
- `app.h` — константы (имя, версия, URL по умолчанию).

### Кто что реализует

| Файл | Владелец | Содержание |
|---|---|---|
| `src/util.c`, `src/json.c`, `src/crypto_rand.c`, `src/ca_bundle.c` | готовы | база |
| `src/net.c` + `src/tools_net.c` | модуль «Сеть» | TLS/HTTP/лестница/диагностика сети и её лечение |
| `src/tools_sys.c` | модуль «Система» | диагностика и лечение ОС, драйверы, службы |
| `src/cfg.c` | модуль «Конфиг» | ini-конфиг + шифрованное хранилище ключей |
| `src/tools_fs.c` | модуль «Файлы и ввод» | файлы, реестр, команды, скриншот, ввод |
| `src/tools.c` | интегратор | диспетчер действий, каталог, текст для промпта |
| `src/agent.c`, `src/ui.c`, `src/main.c` | интегратор | агентский цикл, окно чата, точка входа |

## 5. Каталог действий агента

Формат вызова модели: `{"action":"имя","параметр":"значение"}`.
Пометки: `safe` — выполняется сразу, `confirm` — спрашивает пользователя,
`danger` — спрашивает и помечается в чате как опасное.

### Модуль «Система» (`tools_sys.c`)

| Действие | Опасность | Параметры | Что делает |
|---|---|---|---|
| `sysinfo` | safe | — | ОС, CPU, RAM, диски, имя ПК, права администратора |
| `profile` | safe | — | подробный профиль: плата, видео, звук, сеть, BIOS |
| `memory` | safe | — | память и файл подкачки |
| `devices` | safe | — | устройства с ошибками (SetupDi, коды проблем) |
| `devices_all` | safe | — | все устройства |
| `drivers` | safe | — | список установленных драйверов |
| `driver_detail` | safe | `device_id` | детали драйвера устройства |
| `services` | safe | `filter` | службы и их состояние |
| `service_detail` | safe | `name` | подробно о службе |
| `start_service` | confirm | `name` | запустить службу |
| `stop_service` | confirm | `name` | остановить службу |
| `restart_service` | confirm | `name` | перезапустить |
| `set_service_startup` | confirm | `name`,`mode` | auto/manual/disabled |
| `startup` | safe | — | автозагрузка (реестр + папки) |
| `processes` | safe | `top` | список процессов |
| `kill` | danger | `pid` или `name` | завершить процесс |
| `installed_apps` | safe | — | установленные программы |
| `eventlog` | safe | `log`,`count`,`level` | журнал событий |
| `diskcheck` | safe | `drive` | диски: свободно, ФС, SMART |
| `health_report` | confirm | — | полный отчёт в health_report.txt |
| `restore_point` | confirm | `description` | создать точку восстановления |
| `system_restore_list` | safe | — | список точек восстановления |
| `sfc` | confirm | — | `sfc /scannow` |
| `chkdsk` | confirm | `drive`,`fix` | проверка диска |
| `clean_temp` | confirm | — | очистка временных файлов |
| `enable_device` | confirm | `device_id` | включить устройство |
| `disable_device` | confirm | `device_id` | выключить устройство |
| `install_driver` | danger | `path`,`device_id` | установить драйвер из INF |
| `scan_drivers` | safe | `path` | найти INF-файлы в папке |
| `backup_drivers` | confirm | `path` | сохранить текущие драйверы |
| `sync_time` | confirm | — | синхронизация времени |

### Модуль «Сеть» (`tools_net.c`)

| Действие | Опасность | Параметры | Что делает |
|---|---|---|---|
| `network` | safe | — | адаптеры, IP, шлюзы, DNS, прокси |
| `net_diagnose` | safe | — | полная диагностика: адаптер → шлюз → DNS → HTTPS |
| `ping` | safe | `host`,`count` | пинг (ICMP, при неудаче — cmd) |
| `traceroute` | safe | `host` | трассировка |
| `dns_test` | safe | `host` | проверка DNS: системный + 8.8.8.8 + 1.1.1.1 |
| `http_check` | safe | `url` | проверка доступности URL нашим TLS-стеком |
| `wifi` | safe | — | список беспроводных сетей |
| `download` | danger | `url`,`path` | скачать файл по HTTPS |
| `net_flush_dns` | confirm | — | `ipconfig /flushdns` |
| `net_renew_ip` | confirm | `adapter` | сброс и получение IP заново |
| `net_reset_winsock` | danger | — | сброс Winsock |
| `net_reset_tcpip` | danger | — | сброс стека TCP/IP |
| `net_set_dns` | confirm | `adapter`,`dns1`,`dns2` | задать DNS-серверы |
| `net_reset_proxy` | confirm | — | сбросить настройки прокси |
| `net_enable_adapter` | confirm | `name` | включить адаптер |
| `net_disable_adapter` | confirm | `name` | выключить адаптер |
| `net_fix_auto` | danger | — | автоматическая «лестница» лечения сети |

### Модуль «Файлы и ввод» (`tools_fs.c`)

| Действие | Опасность | Параметры | Что делает |
|---|---|---|---|
| `run` | danger | `command`,`timeout` | выполнить команду cmd с захватом вывода |
| `open` | confirm | `path` | открыть файл/программу/оснастку |
| `list` | safe | `path` | список файлов и папок |
| `find` | safe | `path`,`mask`,`max` | рекурсивный поиск файлов |
| `read` | safe | `path` | прочитать текстовый файл |
| `write` | confirm | `path`,`content` | записать файл |
| `append` | confirm | `path`,`content` | дописать в файл |
| `registry_get` | safe | `key`,`value` | прочитать значение реестра |
| `registry_set` | danger | `key`,`value`,`data`,`type` | записать значение реестра |
| `screenshot` | confirm | `path` | снимок экрана в BMP |
| `click` | danger | `x`,`y` | клик мышью |
| `type` | danger | `text` | напечатать текст |
| `key` | danger | `combo` | нажать комбинацию клавиш |
| `wait` | safe | `seconds` | подождать |

Управляющие действия агента (не инструменты): `think` (план) и `final` (ответ).

## 6. Сборка и тесты

```powershell
.\build\build.ps1                 # dist\Agent7XP.exe
.\build\build.ps1 -Test <имя>     # tests\test_<имя>.c -> build\test_<имя>.exe
.\build\build.ps1 -Clean          # пересборка с нуля
```

Тулчейн: MinGW-w64 i686 msvcrt. Путь — `-GccDir` или переменная `A7_GCC_DIR`.
Флаги сборки заданы в `build/build.ps1`; добавлять свои флаги в исходники нельзя.

Тест — это обычная `main()` в `tests/test_<имя>.c`, которая вызывает функции
модуля и печатает результат. Консольная сборка (`-mconsole`).

## 7. Известные грабли (уже решены, не повторять)

1. `mbedtls_x509_crt_parse()` принимает **либо один DER-сертификат, либо PEM-набор**.
   Для нашего бандла вызывать `mbedtls_x509_crt_parse_der()` по таблице `a7_ca_certs[]`.
2. Штатный `library/entropy_poll.c` использует `BCryptGenRandom` (Vista+) —
   файл исключён из сборки, символ `mbedtls_platform_entropy_poll` реализован
   в `src/crypto_rand.c` (CryptGenRandom).
3. `psa_crypto_init()` внутри mbedTLS требует рабочий источник энтропии —
   поэтому нельзя определять `MBEDTLS_NO_PLATFORM_ENTROPY`.
4. Для XP нужна подсистема PE 5.1 — флаги линковки уже в `build.ps1`.
5. Вывод консольных команд в русской Windows — OEM (cp866). Декодировать через
   `cp_to_u8_auto()` или `tools_run_cmd()`.

## 8. Провайдер и ключи

- Провайдер — любой OpenAI-совместимый endpoint: `POST {url}` с телом
  `{"model":..., "messages":[...], "temperature":..., "stream":true|false}`,
  ответ `choices[0].message.content` либо SSE-поток `data: {...}` / `data: [DONE]`.
- Список моделей — `GET {models_url}` → `{"data":[{"id":"..."}]}`.
- Поддерживаются и `https://`, и `http://` (для локальных провайдеров вроде Ollama).
- Ключи: встроенный (обфусцирован в EXE) + пользовательские в шифрованном
  хранилище. При ошибке 401/429 — переход к следующему ключу.
- Секреты никогда не попадают в лог, чат и сообщения об ошибках.
