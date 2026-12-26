# Agent7XP Gateway

Сервер для клиента Agent7XP. Node.js 24, без npm-зависимостей. На ремонтируемый
компьютер устанавливать Node.js не нужно.

## Railway

Отдельный сервис, корневой каталог `/provider`. Railway сам определяет
`Dockerfile`. Из этой папки: `railway login`, затем `railway up -y --detach`
(если проект не привязан: `railway up -y --detach --new --name agent7xp-gateway`).
Домен создаётся командой `railway domain`. Порт задаётся Railway.
Для проверки работоспособности служит `GET /health`; путь проверки можно
указать в настройках сервиса на сайте Railway. Переменные задаются командой
`railway variable set` или на сайте. Railway больше не применяет
`railway.json`, поэтому конфигурация хранится на сайте, а не в репозитории.

Переменные в **Variables**:

| Имя | Значение |
|---|---|
| `AGENT_TOKENS` | Обязательно: отдельные случайные клиентские токены длиной от 32 символов, через запятую. Удалите токен из списка для отзыва. |
| `SURPLUS_KEY` | Ключ Surplus Intelligence. При отсутствии маршрут пропускается. |
| `ANYMODEL_KEY` | Ключ AnyModel. При отсутствии маршрут пропускается. |
| `GROQ_KEY_1`, `GROQ_KEY_2` | Два независимых профиля Groq. Одинаковые значения не дублируются. |
| `GEMINI_KEY` | Ключ Google Gemini для OpenAI-совместимого API. |
| `ENABLE_LLM7` | `1` для разрешения передачи контекста в LLM7 при сбое основных маршрутов. |
| `ENABLE_KILO` | `1` для разрешения передачи контекста в Kilo при сбое предыдущих маршрутов. |
| `GIGACHAT_KEY` | Ключ GigaChat (Сбер). OpenAI-совместимый endpoint `gigachat.devices.sberbank.ru`. Работает из РФ. При отсутствии маршрут пропускается. |
| `GIGACHAT_MODEL` | Модель GigaChat, по умолчанию `GigaChat:latest`. |
| `DEEPSEEK_KEY` | Ключ DeepSeek (`api.deepseek.com`). При отсутствии маршрут пропускается. |
| `DEEPSEEK_MODEL` | Модель DeepSeek, по умолчанию `deepseek-chat`. |
| `OPENROUTER_KEY` | Ключ OpenRouter. При отсутствии маршрут пропускается. |
| `OPENROUTER_MODEL` | Модель OpenRouter, по умолчанию `openai/gpt-oss-120b`. |
| `OPENCODE_KEY` | Ключ OpenCode (Zen/Console). Без ключа маршрут пропускается: анонимный header-обход сейчас возвращает 400, нужен настоящий ключ/аккаунт. |
| `OPENCODE_MODEL` | Модель OpenCode Zen, по умолчанию `gpt-4o`. |
| `OPENCODE_SESSION_ID` | Идентификатор сессии; если пуст — генерируется при старте. |
| `RPM` | Максимум запросов в минуту на токен, по умолчанию 12. Счётчик хранится в памяти одной реплики, сбрасывается при рестарте. |

Нужен хотя бы один активный маршрут. Для LLM7 и Kilo по умолчанию запросы
анонимные. Доступность не гарантирована. Если нужны персональные ключи,
используйте `LLM7_KEY` и `KILO_KEY`. Клиентский токен не передаётся моделям.

Создать один токен локально: `node -e "console.log(require('node:crypto').randomBytes(32).toString('hex'))"`.
После запуска подключите HTTPS-домен в **Networking**. В настройках клиента
вставьте в поле добавления ключа `https://ваш-домен|клиентский-токен` и нажмите
«Добавить ключ». Адрес `/v1/chat/completions` подставляется автоматически.

## Маршруты

| Режим | Модель клиента | Порядок маршрутов |
|---|---|---|
| Быстро | `agent-fast` | Groq `openai/gpt-oss-20b` (оба ключа) → Surplus `openai-gpt-oss-20b` → AnyModel → Gemini → GigaChat → DeepSeek → OpenRouter → **OpenCode Zen** → LLM7 → Kilo |
| Обычно | `agent-normal` | Groq `openai/gpt-oss-120b` (оба ключа) → Surplus `openai-gpt-oss-120b` → AnyModel → Gemini → GigaChat → DeepSeek → OpenRouter → **OpenCode Zen** → LLM7 → Kilo |
| Тщательно | `agent-deep` | Surplus `openai-gpt-oss-120b` → Groq `openai/gpt-oss-120b` (оба ключа) → AnyModel → Gemini → GigaChat → DeepSeek → OpenRouter → **OpenCode Zen** → LLM7 → Kilo |

Идентификаторы меняются через `SURPLUS_FAST`, `SURPLUS_DEEP`, `ANYMODEL_MODEL`,
`GROQ_FAST`, `GROQ_DEEP`, `GEMINI_MODEL`, `GIGACHAT_MODEL`, `DEEPSEEK_MODEL`,
`OPENROUTER_MODEL`, `OPENCODE_MODEL`, `LLM7_MODEL`, `KILO_MODEL`. Отсутствующий ключ
или флаг просто убирает маршрут из цепочки (GigaChat/DeepSeek/OpenRouter добавляются
при наличии ключа; OpenCode Zen — при `ENABLE_OPENCODE=1`).
После начала выдачи ответа переключения нет. На попытку отводится до 35 секунд,
на все маршруты вместе — до 145 секунд.
Вход ограничен 256 КиБ, ответ — 2048 токенов. Лимит запросов не является
лимитом расходов: один запрос может вызвать несколько попыток.

## Проверки

Из корня проекта: `node --test provider/server.test.mjs` (без внешних вызовов).
На Windows после сборки: `python tests/live_window.py --live` — запускает отдельную
копию EXE и временный сервер на localhost. Отправляет тестовый вопрос
в LLM7, при отказе — в Kilo без платных ключей. Обычная проверка окна без сети — без `--live`.
