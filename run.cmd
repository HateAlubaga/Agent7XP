@echo off
rem Agent7XP local gateway - one-click start (open mode, no AGENT_TOKENS).
rem Optional: put a Cloud.ru key in provider\.cloudru.key. Other keys are saved from /config.
rem Three scenario windows: Geo, Agent7XP and Tokens for Good. Choose any provider in each.
cd /d "%~dp0"
where node >nul 2>nul || ( echo Node.js not found on PATH & pause & exit /b 1 )
for /f "usebackq delims=" %%K in (`type provider\.cloudru.key 2^>nul`) do set "CLOUDRU_KEY=%%K"
if "%CLOUDRU_KEY%"=="" set "CLOUDRU_KEY=unset"
set "ENABLE_LLM7=1"
set "CLOUDRU_URL=https://foundation-models.api.cloud.ru/v1"
set "CLOUDRU_MODEL=GigaChat:latest"
set "CHAIN_ORDER_FILE=%CD%\agent7xp.chain-order.json"
set "CHAIN_PROFILES_FILE=%CD%\agent7xp.chain-profiles.json"
set "HOST=127.0.0.1"
set "PORT=8191"
set "AGENT_TOKENS="
echo Killing old node listeners on 8191...
powershell -NoProfile -Command "Get-NetTCPConnection -LocalPort 8191 -State Listen -ErrorAction SilentlyContinue | %%{ Stop-Process -Id $_.OwningProcess -Force -ErrorAction SilentlyContinue }" >nul 2>nul
echo Starting gateway: http://127.0.0.1:8191/config
start "" /b node provider\server.mjs
timeout /t 4 >nul
start "" "http://127.0.0.1:8191/config"
curl.exe -sS --max-time 6 "http://127.0.0.1:8191/config.json" | findstr /C:"chain" >nul && echo READY - the page is open in your browser || echo WAIT - server is still starting, open http://127.0.0.1:8191/config in a few seconds
