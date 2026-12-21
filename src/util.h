/* Agent7XP — общие утилиты: память, строки, кодировки, файлы, лог.
 * Все строки в проекте — UTF-8 (char*), UI работает через UTF-16 (wchar_t*).
 * Только API, доступный в Windows XP SP2 и выше. */
#ifndef A7_UTIL_H
#define A7_UTIL_H

#include <stddef.h>
#include <stdarg.h>
#include <windows.h>

/* ---------------- память ---------------- */
void *xmalloc(size_t n);            /* при нехватке памяти — аварийное завершение */
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
void  xfree(void *p);               /* безопасно для NULL */

/* ---------------- динамическая строка (UTF-8) ---------------- */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} Str;

void  str_init(Str *s);
void  str_free(Str *s);             /* освобождает и обнуляет */
void  str_clear(Str *s);
void  str_reserve(Str *s, size_t extra);
void  str_add(Str *s, const char *p, size_t n);
void  str_addz(Str *s, const char *z);
void  str_addch(Str *s, char c);
void  str_addf(Str *s, const char *fmt, ...);
void  str_addline(Str *s, const char *fmt, ...);   /* текст + "\n" */
void  str_trim(Str *s);             /* убрать пробелы/переводы строк по краям */
char *str_take(Str *s);             /* отдать буфер (освобождать через xfree), сбросить Str */

/* ---------------- кодировки ---------------- */
/* Собственная реализация UTF-8 <-> UTF-16: одинаково ведёт себя на XP и Win10,
 * не зависит от особенностей CP_UTF8 в старых системах. */
wchar_t *u8_to_w(const char *u8);                 /* malloc; NULL при u8 == NULL */
char    *w_to_u8(const wchar_t *w);               /* malloc; NULL при w == NULL */
int      u8_is_valid(const char *s, size_t n);
char    *u8_sanitize(const char *s, size_t n);    /* битые байты -> U+FFFD, malloc */
char    *cp_to_u8(const char *bytes, size_t n, unsigned cp); /* CP_ACP/CP_OEMCP/866/1251 -> UTF-8 */
char    *cp_to_u8_auto(const char *bytes, size_t n);        /* UTF-8, если валиден; иначе OEM/ACP */

/* ---------------- файлы и пути ---------------- */
int       file_exists_w(const wchar_t *path);
int       dir_exists_w(const wchar_t *path);
int       mkdirs_w(const wchar_t *path);          /* создаёт дерево каталогов, 1 = ок */
char     *file_read_raw(const wchar_t *path, size_t *out_len);  /* байты как есть, NULL при ошибке */
char     *file_read_u8(const wchar_t *path, size_t *out_len);   /* с автоопределением кодировки */
int       file_write_w(const wchar_t *path, const void *data, size_t len, int append);
int       file_delete_w(const wchar_t *path);
wchar_t  *path_join_w(const wchar_t *a, const wchar_t *b);       /* malloc, с разделителем */
wchar_t  *exe_dir_w(void);                        /* каталог EXE (без хвостового слэша), malloc */

/* ---------------- время ---------------- */
void   now_stamp(char *buf, size_t n);            /* "2026-12-21 16:06:50" (локальное) */
double now_ms(void);                              /* монотонное время, мс */

/* ---------------- лог ---------------- */
void log_init(const wchar_t *dir_or_null);        /* NULL — каталог рядом с EXE\logs */
void log_msg(const char *fmt, ...);               /* UTF-8, потокобезопасно */
void log_close(void);

/* ---------------- строковые помощники ---------------- */
int         str_ieq(const char *a, const char *b);              /* ASCII, без учёта регистра */
int         str_ineq_n(const char *a, const char *b, size_t n);
const char *str_ifind(const char *hay, const char *needle);     /* ASCII, без учёта регистра */
char       *str_replace_all(const char *s, const char *from, const char *to); /* malloc */
void        secure_zero(void *p, size_t n);                      /* гарантированная зачистка памяти */
int         str_starts_with(const char *s, const char *prefix);
int         str_ends_with_i(const char *s, const char *suffix);

/* ---------------- привилегии ---------------- */
int is_admin(void);                             /* 1 — процесс с правами администратора */
int relaunch_as_admin(void);                    /* перезапуск с повышением прав, 1 = запущено */

#endif /* A7_UTIL_H */
