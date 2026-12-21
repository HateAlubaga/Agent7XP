/* Agent7XP — минимальный JSON (парсер + запись). UTF-8. */
#ifndef A7_JSON_H
#define A7_JSON_H

#include <stddef.h>
#include "util.h"

typedef enum {
    J_NULL = 0,
    J_BOOL,
    J_NUM,
    J_STR,
    J_ARR,
    J_OBJ
} JType;

typedef struct JVal JVal;

struct JVal {
    JType type;
    union {
        int    b;
        double n;
        struct { char  *s; size_t len; } str;
        struct { JVal **items; size_t count; } arr;
        struct { char **keys; JVal **vals; size_t count; } obj;
    } u;
};

/* Разбор. Возвращает NULL при ошибке (текст ошибки — в err, если не NULL).
 * Допускается "мусор" до/после значения — парсер берёт первое корректное значение. */
JVal *json_parse(const char *text, size_t len, char *err, size_t errlen);
JVal *json_parse_str(const char *text, char *err, size_t errlen);

/* Находит первый JSON-объект в тексте: снимает markdown-ограждение ```json,
 * преамбулы модели и т.п. Возвращает объект (J_OBJ) либо NULL. */
JVal *json_extract_object(const char *text, char *err, size_t errlen);

void json_free(JVal *v);

/* Доступ */
const JVal *json_get(const JVal *obj, const char *key);        /* NULL, если нет */
const JVal *json_at(const JVal *arr, size_t i);
size_t      json_count(const JVal *v);                          /* для массива/объекта */
const char *json_str(const JVal *v, const char *def);           /* только J_STR */
double      json_num(const JVal *v, double def);
int         json_bool(const JVal *v, int def);

const char *json_get_str(const JVal *obj, const char *key, const char *def);
double      json_get_num(const JVal *obj, const char *key, double def);
int         json_get_int(const JVal *obj, const char *key, int def);
int         json_get_bool(const JVal *obj, const char *key, int def);

/* Запись */
void json_write_str(Str *out, const char *s);   /* экранированная строка в кавычках */
void json_write_key(Str *out, const char *key); /* "key": */
void json_write_num(Str *out, double v);

#endif /* A7_JSON_H */
