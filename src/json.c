/* Agent7XP — минимальный JSON: парсер и запись. UTF-8, без внешних зависимостей. */
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define JSON_MAX_DEPTH 96

typedef struct {
    const char *p;
    const char *end;
    int         depth;
    char       *err;
    size_t      errlen;
    int         failed;
} JParser;

static void jerr(JParser *ps, const char *msg)
{
    if (ps->failed) return;
    ps->failed = 1;
    if (ps->err && ps->errlen) {
        size_t n = strlen(msg);
        if (n >= ps->errlen) n = ps->errlen - 1;
        memcpy(ps->err, msg, n);
        ps->err[n] = 0;
    }
}

static JVal *jval_new(JType t)
{
    JVal *v = (JVal *)xcalloc(1, sizeof(JVal));
    v->type = t;
    return v;
}

void json_free(JVal *v)
{
    size_t i;
    if (!v) return;
    switch (v->type) {
    case J_STR:
        xfree(v->u.str.s);
        break;
    case J_ARR:
        for (i = 0; i < v->u.arr.count; i++) json_free(v->u.arr.items[i]);
        xfree(v->u.arr.items);
        break;
    case J_OBJ:
        for (i = 0; i < v->u.obj.count; i++) {
            xfree(v->u.obj.keys[i]);
            json_free(v->u.obj.vals[i]);
        }
        xfree(v->u.obj.keys);
        xfree(v->u.obj.vals);
        break;
    default:
        break;
    }
    xfree(v);
}

static void skip_ws(JParser *ps)
{
    while (ps->p < ps->end) {
        char c = *ps->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ps->p++;
        else break;
    }
}

static int hex4(const char *p, unsigned *out)
{
    unsigned v = 0;
    int i;
    for (i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

static void utf8_put(Str *out, unsigned cp)
{
    if (cp < 0x80) {
        str_addch(out, (char)cp);
    } else if (cp < 0x800) {
        str_addch(out, (char)(0xC0 | (cp >> 6)));
        str_addch(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_addch(out, (char)(0xE0 | (cp >> 12)));
        str_addch(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_addch(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_addch(out, (char)(0xF0 | (cp >> 18)));
        str_addch(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_addch(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_addch(out, (char)(0x80 | (cp & 0x3F)));
    }
}

/* Разбор строки. Открывающая кавычка уже на позиции ps->p. */
static JVal *parse_string(JParser *ps)
{
    Str out;
    JVal *v;

    if (ps->p >= ps->end || *ps->p != '"') { jerr(ps, "ожидалась строка"); return NULL; }
    ps->p++;
    str_init(&out);

    for (;;) {
        char c;
        if (ps->p >= ps->end) { str_free(&out); jerr(ps, "незакрытая строка"); return NULL; }
        c = *ps->p++;
        if (c == '"') break;
        if (c != '\\') {
            /* неэкранированные управляющие символы допускаем — модели часто их шлют */
            str_addch(&out, c);
            continue;
        }
        if (ps->p >= ps->end) { str_free(&out); jerr(ps, "обрыв escape-последовательности"); return NULL; }
        c = *ps->p++;
        switch (c) {
        case '"':  str_addch(&out, '"');  break;
        case '\\': str_addch(&out, '\\'); break;
        case '/':  str_addch(&out, '/');  break;
        case 'b':  str_addch(&out, '\b'); break;
        case 'f':  str_addch(&out, '\f'); break;
        case 'n':  str_addch(&out, '\n'); break;
        case 'r':  str_addch(&out, '\r'); break;
        case 't':  str_addch(&out, '\t'); break;
        case 'u': {
            unsigned cp;
            if (ps->end - ps->p < 4 || !hex4(ps->p, &cp)) {
                str_free(&out); jerr(ps, "неверный \\u"); return NULL;
            }
            ps->p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                unsigned lo;
                if (ps->end - ps->p >= 6 && ps->p[0] == '\\' && ps->p[1] == 'u' &&
                    hex4(ps->p + 2, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    ps->p += 6;
                } else {
                    cp = 0xFFFD;
                }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            utf8_put(&out, cp);
            break;
        }
        default:
            /* неизвестный escape — берём как есть */
            str_addch(&out, c);
            break;
        }
    }

    v = jval_new(J_STR);
    v->u.str.len = out.len;
    v->u.str.s = str_take(&out);
    return v;
}

static JVal *parse_value(JParser *ps);

static JVal *parse_number(JParser *ps)
{
    char buf[64];
    size_t n = 0;
    const char *start = ps->p;
    JVal *v;

    while (ps->p < ps->end && n + 1 < sizeof(buf)) {
        char c = *ps->p;
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' ||
            c == 'e' || c == 'E') {
            buf[n++] = c;
            ps->p++;
        } else break;
    }
    if (n == 0) { jerr(ps, "неверное число"); return NULL; }
    buf[n] = 0;
    v = jval_new(J_NUM);
    v->u.n = strtod(buf, NULL);
    (void)start;
    return v;
}

static JVal *parse_array(JParser *ps)
{
    JVal *v = jval_new(J_ARR);
    size_t cap = 0;

    ps->p++; /* [ */
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == ']') { ps->p++; return v; }

    for (;;) {
        JVal *item;
        skip_ws(ps);
        item = parse_value(ps);
        if (!item) { json_free(v); return NULL; }
        if (v->u.arr.count == cap) {
            cap = cap ? cap * 2 : 8;
            v->u.arr.items = (JVal **)xrealloc(v->u.arr.items, cap * sizeof(JVal *));
        }
        v->u.arr.items[v->u.arr.count++] = item;
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
        if (ps->p < ps->end && *ps->p == ']') { ps->p++; return v; }
        json_free(v);
        jerr(ps, "ожидалась , или ]");
        return NULL;
    }
}

static JVal *parse_object(JParser *ps)
{
    JVal *v = jval_new(J_OBJ);
    size_t cap = 0;

    ps->p++; /* { */
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == '}') { ps->p++; return v; }

    for (;;) {
        JVal *key, *val;
        skip_ws(ps);
        key = parse_string(ps);
        if (!key) { json_free(v); return NULL; }
        skip_ws(ps);
        if (ps->p >= ps->end || *ps->p != ':') {
            json_free(key); json_free(v); jerr(ps, "ожидалось :"); return NULL;
        }
        ps->p++;
        skip_ws(ps);
        val = parse_value(ps);
        if (!val) { json_free(key); json_free(v); return NULL; }

        if (v->u.obj.count == cap) {
            cap = cap ? cap * 2 : 8;
            v->u.obj.keys = (char **)xrealloc(v->u.obj.keys, cap * sizeof(char *));
            v->u.obj.vals = (JVal **)xrealloc(v->u.obj.vals, cap * sizeof(JVal *));
        }
        v->u.obj.keys[v->u.obj.count] = key->u.str.s;
        key->u.str.s = NULL;         /* владение переходит объекту */
        json_free(key);
        v->u.obj.vals[v->u.obj.count] = val;
        v->u.obj.count++;

        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
        if (ps->p < ps->end && *ps->p == '}') { ps->p++; return v; }
        json_free(v);
        jerr(ps, "ожидалась , или }");
        return NULL;
    }
}

static JVal *parse_value(JParser *ps)
{
    char c;
    if (ps->depth > JSON_MAX_DEPTH) { jerr(ps, "слишком глубокая вложенность"); return NULL; }
    skip_ws(ps);
    if (ps->p >= ps->end) { jerr(ps, "неожиданный конец текста"); return NULL; }
    c = *ps->p;

    switch (c) {
    case '{': {
        JVal *v;
        ps->depth++;
        v = parse_object(ps);
        ps->depth--;
        return v;
    }
    case '[': {
        JVal *v;
        ps->depth++;
        v = parse_array(ps);
        ps->depth--;
        return v;
    }
    case '"':
        return parse_string(ps);
    case 't':
        if ((size_t)(ps->end - ps->p) >= 4 && memcmp(ps->p, "true", 4) == 0) {
            JVal *v = jval_new(J_BOOL);
            v->u.b = 1;
            ps->p += 4;
            return v;
        }
        jerr(ps, "неверный литерал");
        return NULL;
    case 'f':
        if ((size_t)(ps->end - ps->p) >= 5 && memcmp(ps->p, "false", 5) == 0) {
            JVal *v = jval_new(J_BOOL);
            v->u.b = 0;
            ps->p += 5;
            return v;
        }
        jerr(ps, "неверный литерал");
        return NULL;
    case 'n':
        if ((size_t)(ps->end - ps->p) >= 4 && memcmp(ps->p, "null", 4) == 0) {
            ps->p += 4;
            return jval_new(J_NULL);
        }
        jerr(ps, "неверный литерал");
        return NULL;
    default:
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(ps);
        jerr(ps, "неожиданный символ");
        return NULL;
    }
}

JVal *json_parse(const char *text, size_t len, char *err, size_t errlen)
{
    JParser ps;
    JVal *v;

    if (err && errlen) err[0] = 0;
    if (!text) {
        const char *m = "нет текста";
        if (err && errlen) {
            size_t n = strlen(m);
            if (n >= errlen) n = errlen - 1;
            memcpy(err, m, n);
            err[n] = 0;
        }
        return NULL;
    }

    ps.p = text;
    ps.end = text + len;
    ps.depth = 0;
    ps.err = err;
    ps.errlen = errlen;
    ps.failed = 0;

    v = parse_value(&ps);
    if (!v) {
        if (err && errlen && err[0] == 0) {
            const char *m = "ошибка разбора JSON";
            size_t n = strlen(m);
            if (n >= errlen) n = errlen - 1;
            memcpy(err, m, n);
            err[n] = 0;
        }
        return NULL;
    }
    return v;
}

JVal *json_parse_str(const char *text, char *err, size_t errlen)
{
    return json_parse(text, text ? strlen(text) : 0, err, errlen);
}

JVal *json_extract_object(const char *text, char *err, size_t errlen)
{
    const char *p;
    size_t len;
    char local_err[128];

    if (err && errlen) err[0] = 0;
    if (!text) return NULL;
    len = strlen(text);

    for (p = text; p < text + len; p++) {
        JVal *v;
        if (*p != '{') continue;
        local_err[0] = 0;
        v = json_parse(p, (size_t)(text + len - p), local_err, sizeof(local_err));
        if (v) {
            if (v->type == J_OBJ) return v;
            json_free(v);
            continue;   /* не объект — ищем дальше */
        }
        /* разбор не удался — пробуем следующую открывающую скобку */
    }
    if (err && errlen) {
        const char *m = "в ответе модели не найден JSON-объект";
        size_t n = strlen(m);
        if (n >= errlen) n = errlen - 1;
        memcpy(err, m, n);
        err[n] = 0;
    }
    return NULL;
}

/* ---------------- доступ ---------------- */

const JVal *json_get(const JVal *obj, const char *key)
{
    size_t i;
    if (!obj || obj->type != J_OBJ || !key) return NULL;
    for (i = 0; i < obj->u.obj.count; i++) {
        if (strcmp(obj->u.obj.keys[i], key) == 0) return obj->u.obj.vals[i];
    }
    return NULL;
}

const JVal *json_at(const JVal *arr, size_t i)
{
    if (!arr || arr->type != J_ARR || i >= arr->u.arr.count) return NULL;
    return arr->u.arr.items[i];
}

size_t json_count(const JVal *v)
{
    if (!v) return 0;
    if (v->type == J_ARR) return v->u.arr.count;
    if (v->type == J_OBJ) return v->u.obj.count;
    return 0;
}

const char *json_str(const JVal *v, const char *def)
{
    if (!v || v->type != J_STR) return def;
    return v->u.str.s;
}

double json_num(const JVal *v, double def)
{
    if (!v) return def;
    if (v->type == J_NUM) return v->u.n;
    if (v->type == J_STR && v->u.str.s) return strtod(v->u.str.s, NULL);
    if (v->type == J_BOOL) return v->u.b ? 1.0 : 0.0;
    return def;
}

int json_bool(const JVal *v, int def)
{
    if (!v) return def;
    if (v->type == J_BOOL) return v->u.b;
    if (v->type == J_NUM) return v->u.n != 0.0;
    if (v->type == J_STR && v->u.str.s) {
        if (str_ieq(v->u.str.s, "true") || str_ieq(v->u.str.s, "1") ||
            str_ieq(v->u.str.s, "yes")) return 1;
        if (str_ieq(v->u.str.s, "false") || str_ieq(v->u.str.s, "0") ||
            str_ieq(v->u.str.s, "no")) return 0;
    }
    return def;
}

const char *json_get_str(const JVal *obj, const char *key, const char *def)
{
    return json_str(json_get(obj, key), def);
}

double json_get_num(const JVal *obj, const char *key, double def)
{
    return json_num(json_get(obj, key), def);
}

int json_get_int(const JVal *obj, const char *key, int def)
{
    double d = json_num(json_get(obj, key), (double)def);
    if (d > 2147483647.0) return 2147483647;
    if (d < -2147483648.0) return -2147483647 - 1;
    return (int)d;
}

int json_get_bool(const JVal *obj, const char *key, int def)
{
    return json_bool(json_get(obj, key), def);
}

/* ---------------- запись ---------------- */

void json_write_str(Str *out, const char *s)
{
    const unsigned char *p;
    str_addch(out, '"');
    if (s) {
        for (p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
            case '"':  str_addz(out, "\\\""); break;
            case '\\': str_addz(out, "\\\\"); break;
            case '\n': str_addz(out, "\\n");  break;
            case '\r': str_addz(out, "\\r");  break;
            case '\t': str_addz(out, "\\t");  break;
            case '\b': str_addz(out, "\\b");  break;
            case '\f': str_addz(out, "\\f");  break;
            default:
                if (*p < 0x20) str_addf(out, "\\u%04x", (unsigned)*p);
                else str_addch(out, (char)*p);
                break;
            }
        }
    }
    str_addch(out, '"');
}

void json_write_key(Str *out, const char *key)
{
    json_write_str(out, key);
    str_addch(out, ':');
}

void json_write_num(Str *out, double v)
{
    if (v != v) { str_addz(out, "0"); return; }           /* NaN */
    if (v > 1e18 || v < -1e18) { str_addz(out, "0"); return; }
    if (v == (double)(long long)v && v < 1e15 && v > -1e15)
        str_addf(out, "%lld", (long long)v);
    else
        str_addf(out, "%.10g", v);
}
