/* Agent7XP — общие константы приложения. */
#ifndef A7_APP_H
#define A7_APP_H

#define APP_NAME        "Agent7XP"
#define APP_VERSION     "1.0.0"
#define APP_TITLE       "Agent7XP — ИИ-агент для Windows XP / 7 / 10 / 11"
#define APP_INI_NAME    L"agent7xp.ini"
#define APP_KEYS_NAME   L"agent7xp.keys"
#define APP_LOG_DIR     L"logs"

/* Значения по умолчанию для провайдера Groq (OpenAI-совместимый API). */
#define DEFAULT_API_URL    "https://anymodel.org/v1/chat/completions"
#define DEFAULT_MODELS_URL "https://anymodel.org/v1/models"
#define DEFAULT_MODEL      "gpt-4o-mini"
#define DEFAULT_VISION_MODEL "meta-llama/llama-4-scout-17b-16e-instruct"

#endif /* A7_APP_H */
