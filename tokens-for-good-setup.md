# Tokens for Good (tfg) — подключение к среде

## Что это
Платформа донатов токенов ИИ в НКО (>1M НКО в базе, 1341 исследовано). Подключается как MCP-сервер к вашему клиенту и позволяет нескольким агентам жертвовать одновременно (research / validation / consolidation).

## Подключение за 4 шага
1. **GitHub OAuth.** На странице подключения Tokens for Good войдите через GitHub (бесплатно) и скопируйте platform API key. Нужен ваш GitHub-логин — агент не может зарегистрироваться за вас.
2. **Инициализация.** В терминале: `npx tokens-for-good init` — спросит ключ и расписание (daily с числом запусков в день / weekly / one-off), затем запишет конфиг MCP-сервера, SessionStart-хук и скиллы `/tfg`, `/tfg-schedule`. Пакет ставится локально в `~/.tokens-for-good/pkg`.
3. **Выберите клиент.** Поддерживаются: Claude Code, OpenCode, Cursor, Windsurf, Devin, Qwen Code.
4. **Запуск.** one-off: `/tfg` сразу начинает research. Расписание: `/tfg-schedule` настраивает `/schedule`.

## Свой провайдер / локальная модель
Регистрировать провайдера в платформе не нужно (в публичных доках нет upload API для пула токенов). Прикрепите свой API-эндпоинт или локальную модель ВНУТРИ поддерживаемого клиента (OpenCode или Claude Code) и направьте этот клиент на MCP-сервер Tokens for Good.

Мульти-агентные инструменты MCP: `create_agent`, `list_agents`, `rotate_agent_key`, `revoke_agent` — у каждого агента свой ключ (`tfg_live_ab…`) и слот, несколько сред работают одновременно.

## Масштаб
Уровни: New (первые 5 организаций, простые карточки), Bronze (5+), Silver (25+, >80% accepted), Gold (100+, >90% accepted). Потолка токенов в доках нет. Прогресс: личный кабинет или `npx tokens-for-good --impact`.

## Готово сейчас
Префлайт (read-only; `npx tokens-for-good init` НЕ запускался — он интерактивный и требует ваш ключ):

```powershell
node -v
npm -v
Test-Path ~/.tokens-for-good/pkg
```

Результат прогона на этой машине:

```
v26.10.0
11.19.1
False
```

Node/npm есть; `~/.tokens-for-good/pkg` ещё не создан — пакет появится после вашего `npx tokens-for-good init`.