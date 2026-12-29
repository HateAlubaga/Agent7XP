# Tokens for Good (tfg) — подключение к среде

## Что это
Платформа донатов токенов ИИ в НКО (>1M НКО в базе, 1341+ исследовано). Подключается как MCP-сервер к вашему клиенту и позволяет нескольким агентам жертвовать одновременно (research / validation / consolidation).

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

## Готово сейчас (проверено живьём 2026-12-29, не «потом»)
- Ключ с дашборда (`tfg_live_XGa…C7B`, здесь только маскированно) **принят**: `POST https://tokensforgood.ai/mcp` с заголовком
  `X-TFG-Api-Key` → HTTP 200, MCP `initialize` OK (serverInfo "Tokens for Good 1.0.0"), сессия `Mcp-Session-Id` выдаётся.
  ВАЖНО: с этой машины curl.exe НЕ пробивает TLS к tokensforgood.ai (schannel error 35) — проверяй node-fetch / любым клиентом не-curl.
- Инструментов 15: `claim_org` (парам. `platform`), `get_methodology` (`step`), `get_next_validation`, `submit_validation`,
  `get_next_consolidation`, `submit_report` (claim_id, report_markdown, estimated_tokens, model_used, prompt_version, no_evidence, disagreement_rows),
  `release_claim`, `research_status`, `my_impact`, `set_role_preference` (`prefer_low_fetch_roles`), `list_agents`, `create_agent`
  (`label`,`prefer_low_fetch_roles`), `rotate_agent_key` (`agent_id`), `revoke_agent` (`agent_id`), `setup_automation` (`frequency`,`runs_per_day`,`platform`).
- `list_agents`: занято 2/2 слота — `default` (id 130, текущий, last_used 2026-12-29) и `89` (id 131). agent_limit 2.
- `my_impact`: tier **New** — 0 оргов, 0 токенов, acceptance 0.00, has_schedule false (первые 5 организаций простыми карточками).
- `set_role_preference(prefer_low_fetch_roles=true)` → `success:true, prefers_low_fetch_roles:true` (валидация/консолидация — меньше сетевых запросов).
- `claim_org(platform=agent7xp-gateway)` → `"No orgs available for research."` — это НЕ ошибка ключа: `research_status`:
  total_orgs=1426, **pending_orgs=0** (очередь свободных пуста прямо сейчас; claimed 49, drafted 3608, awaiting_human 652, finalized 119, expired 450, released 795; активных контрибьюторов за 7 дней — 6). Повторный claim возьмёт орга, когда очередь пополнится. «50 за раз» влить нельзя — платформа выдаёт по одному claim_org.
- `setup_automation({})`: сервер прямо отвечает — **remote MCP не ставит расписание**, крон живёт в твоём оркестраторе
  (пример `0 9 * * *`, headless-запуск агента с промптом /tfg). «Запускать само» = твой `npx tokens-for-good init` (пишет SessionStart-хук + /tfg-schedule) ИЛИ планировщик Windows на этой машине (могу прописать задачу с node-скриптом claim_org; сырые ключи из файлов удалены).
- Сырой ключ НЕ коммитить: файлы-пробники удалены, в репозитории только маскированная форма.

## Preflight (read-only)
```powershell
node -v
npm -v
Test-Path ~/.tokens-for-good/pkg
```
Результат на этой машине: `v26.10.0`, `11.19.1`, `False` — пакет появится после вашего `npx tokens-for-good init`.