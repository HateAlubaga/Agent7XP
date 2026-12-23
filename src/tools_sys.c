/* Agent7XP — модуль действий «Система»: диагностика и лечение ОС, драйверы, службы.
 *
 * Только API Windows XP SP2 (динамическая загрузка всего, что новее).
 * Все сообщения пользователю — по-русски, UTF-8. */
#include "tools.h"
#include "util.h"
#include "json.h"
#include "app.h"

#include <windows.h>
#include <winsvc.h>
#include <setupapi.h>
#include <srrestoreptapi.h>
#include <iphlpapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#ifndef DI_NEEDREBOOT
#define DI_NEEDREBOOT 0x00000020
#endif

/* ================= мелкие помощники ================= */

static void sw(Str *s, const wchar_t *w)
{
    char *u = w ? w_to_u8(w) : NULL;
    if (u) { str_addz(s, u); xfree(u); }
    else str_addz(s, "—");
}

static void swline(Str *s, const wchar_t *w) { sw(s, w); str_addch(s, '\n'); }

static void add_bytes(Str *s, unsigned __int64 b)
{
    if (b >= (unsigned __int64)1024 * 1024 * 1024 * 1024)
        str_addf(s, "%.2f ТБ", (double)b / (1024.0 * 1024.0 * 1024.0 * 1024.0));
    else if (b >= (unsigned __int64)1024 * 1024 * 1024)
        str_addf(s, "%.2f ГБ", (double)b / (1024.0 * 1024.0 * 1024.0));
    else if (b >= (unsigned __int64)1024 * 1024)
        str_addf(s, "%.1f МБ", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024)
        str_addf(s, "%.1f КБ", (double)b / 1024.0);
    else
        str_addf(s, "%llu байт", (unsigned long long)b);
}

static void add_local_time(Str *s)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    str_addf(s, "%02u.%02u.%04u %02u:%02u:%02u",
             (unsigned)st.wDay, (unsigned)st.wMonth, (unsigned)st.wYear,
             (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
}

static int ctx_stopped(ToolCtx *ctx)
{
    return (ctx && ctx->stop_flag && *ctx->stop_flag) ? 1 : 0;
}

static void ctx_progress(ToolCtx *ctx, const char *fmt, ...)
{
    Str s;
    va_list ap;
    if (!ctx || !ctx->progress) return;
    str_init(&s);
    va_start(ap, fmt);
    {
        char buf[512];
        _vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
        buf[sizeof(buf) - 1] = 0;
        str_addz(&s, buf);
    }
    va_end(ap);
    ctx->progress(s.data ? s.data : "", ctx->ud);
    str_free(&s);
}

/* Подтверждение опасного действия. 1 = можно выполнять. */
static int need_confirm(ToolCtx *ctx, const char *title, const char *text)
{
    if (!ctx || !ctx->confirm) return 0;
    return ctx->confirm(title, text, ctx->ud) ? 1 : 0;
}

static char *deny_msg(void) { return xstrdup("Пользователь отклонил действие."); }

/* ---- динамические API ---- */
#define A7_PROC(h, name, type) ((type)(void *)GetProcAddress((h), (name)))

/* ================= версия ОС ================= */

typedef struct {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
} A7_OSVERSIONINFOW;

typedef LONG (WINAPI *A7_RtlGetVersion)(A7_OSVERSIONINFOW *);

typedef struct {
    DWORD major, minor, build;
    char  name[64];
    char  csd[128];
    int   win7plus;
} OsVer;

static const OsVer *os_ver(void)
{
    static OsVer v;
    static int init = 0;
    A7_OSVERSIONINFOW ro;
    OSVERSIONINFOEXW oi;
    DWORD major = 0, minor = 0, build = 0;

    if (init) return &v;
    init = 1;
    memset(&v, 0, sizeof(v));

    memset(&ro, 0, sizeof(ro));
    ro.dwOSVersionInfoSize = sizeof(ro);
    {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        A7_RtlGetVersion fn = nt ? A7_PROC(nt, "RtlGetVersion", A7_RtlGetVersion) : NULL;
        if (fn && fn(&ro) == 0) {
            major = ro.dwMajorVersion;
            minor = ro.dwMinorVersion;
            build = ro.dwBuildNumber;
            if (ro.szCSDVersion[0]) {
                char *u = w_to_u8(ro.szCSDVersion);
                if (u) { strncpy(v.csd, u, sizeof(v.csd) - 1); xfree(u); }
            }
        } else {
            memset(&oi, 0, sizeof(oi));
            oi.dwOSVersionInfoSize = sizeof(oi);
            if (GetVersionExW((OSVERSIONINFOW *)&oi)) {
                major = oi.dwMajorVersion;
                minor = oi.dwMinorVersion;
                build = oi.dwBuildNumber;
                if (oi.szCSDVersion[0]) {
                    char *u = w_to_u8(oi.szCSDVersion);
                    if (u) { strncpy(v.csd, u, sizeof(v.csd) - 1); xfree(u); }
                }
            }
        }
    }

    v.major = major;
    v.minor = minor;
    v.build = build;
    v.win7plus = (major > 6 || (major == 6 && minor >= 1)) ? 1 : 0;

    if (major >= 10)
        strcpy(v.name, build >= 22000 ? "Windows 11" : "Windows 10");
    else if (major == 6 && minor == 3) strcpy(v.name, "Windows 8.1");
    else if (major == 6 && minor == 2) strcpy(v.name, "Windows 8");
    else if (major == 6 && minor == 1) strcpy(v.name, "Windows 7");
    else if (major == 6 && minor == 0) strcpy(v.name, "Windows Vista");
    else if (major == 5 && minor == 2) strcpy(v.name, "Windows XP x64 / Server 2003");
    else if (major == 5 && minor == 1) strcpy(v.name, "Windows XP");
    else strcpy(v.name, "Windows (версия не распознана)");

    return &v;
}

/* ================= реестр ================= */

/* Читает строковое значение (REG_SZ / REG_EXPAND_SZ / REG_MULTI_SZ) -> UTF-8, malloc. */
static char *reg_str(HKEY root, const wchar_t *sub, const wchar_t *name)
{
    HKEY k = NULL;
    DWORD type = 0, cb = 0;
    wchar_t *buf;
    char *res = NULL;

    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return NULL;
    if (RegQueryValueExW(k, name, NULL, &type, NULL, &cb) != ERROR_SUCCESS || cb == 0 ||
        (type != REG_SZ && type != REG_EXPAND_SZ && type != REG_MULTI_SZ)) {
        RegCloseKey(k);
        return NULL;
    }
    buf = (wchar_t *)xmalloc(cb + 2 * sizeof(wchar_t));
    memset(buf, 0, cb + 2 * sizeof(wchar_t));
    if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)buf, &cb) == ERROR_SUCCESS) {
        if (type == REG_MULTI_SZ) {
            Str s;
            const wchar_t *p = buf;
            str_init(&s);
            while (*p) {
                char *u = w_to_u8(p);
                if (u) { if (s.len) str_addz(&s, "; "); str_addz(&s, u); xfree(u); }
                p += wcslen(p) + 1;
            }
            res = str_take(&s);
            str_free(&s);
        } else {
            res = w_to_u8(buf);
        }
    }
    xfree(buf);
    RegCloseKey(k);
    return res;
}

static int reg_dword(HKEY root, const wchar_t *sub, const wchar_t *name, DWORD *out)
{
    HKEY k = NULL;
    DWORD type = 0, cb = sizeof(DWORD), val = 0;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)&val, &cb) != ERROR_SUCCESS ||
        (type != REG_DWORD && type != REG_BINARY)) {
        RegCloseKey(k);
        return 0;
    }
    RegCloseKey(k);
    *out = val;
    return 1;
}

/* Перечисление подключей. cb == NULL -> только количество. */
typedef int (*RegKeyFn)(HKEY key, const wchar_t *name, void *ud);

static int reg_enum_keys(HKEY root, const wchar_t *sub, RegKeyFn fn, void *ud, int limit)
{
    HKEY k = NULL;
    DWORD idx = 0, n = 0;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    for (;;) {
        wchar_t name[512];
        DWORD cb = (DWORD)(sizeof(name) / sizeof(name[0]));
        FILETIME ft;
        if (RegEnumKeyExW(k, idx, name, &cb, NULL, NULL, NULL, &ft) != ERROR_SUCCESS) break;
        idx++;
        n++;
        if (fn) { if (fn(k, name, ud)) break; }
        if (limit > 0 && (int)n >= limit) break;
    }
    RegCloseKey(k);
    return (int)n;
}

static void add_reg_line(Str *s, const char *label, HKEY root, const wchar_t *sub, const wchar_t *name)
{
    char *v = reg_str(root, sub, name);
    if (v && *v) { str_addz(s, label); str_addz(s, v); str_addch(s, '\n'); }
    xfree(v);
}

/* ================= sysinfo / memory / profile ================= */

static void b_cpu(Str *out)
{
    static const wchar_t *k = L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    char *v;
    v = reg_str(HKEY_LOCAL_MACHINE, k, L"ProcessorNameString");
    str_addz(out, "Процессор: ");
    if (v && *v) str_addz(out, v); else str_addz(out, "неизвестен");
    str_addch(out, '\n');
    xfree(v);
    add_reg_line(out, "Идентификатор CPU: ", HKEY_LOCAL_MACHINE, k, L"Identifier");
    add_reg_line(out, "Производитель CPU: ", HKEY_LOCAL_MACHINE, k, L"VendorIdentifier");
    v = reg_str(HKEY_LOCAL_MACHINE, k, L"~MHz");
    if (v && *v) str_addline(out, "Частота (по реестру): %s МГц", v);
    xfree(v);
    {
        SYSTEM_INFO si;
        GetNativeSystemInfo(&si);
        str_addf(out, "Логических процессоров: %lu\n", (unsigned long)si.dwNumberOfProcessors);
        str_addz(out, "Архитектура: ");
        switch (si.wProcessorArchitecture) {
            case PROCESSOR_ARCHITECTURE_INTEL: str_addz(out, "x86 (32 бит)"); break;
            case PROCESSOR_ARCHITECTURE_AMD64: str_addz(out, "x64 (64 бит)"); break;
            case PROCESSOR_ARCHITECTURE_IA64:  str_addz(out, "Itanium"); break;
            default: str_addf(out, "код %u", (unsigned)si.wProcessorArchitecture); break;
        }
        str_addch(out, '\n');
    }
}

static void b_disks(Str *out)
{
    wchar_t buf[1024];
    DWORD n = GetLogicalDriveStringsW((DWORD)(sizeof(buf) / sizeof(buf[0])) - 1, buf);
    const wchar_t *p = buf;
    int shown = 0;

    if (n == 0) { str_addline(out, "Диски: не удалось получить список."); return; }
    str_addline(out, "Диски:");
    while (*p) {
        UINT type = GetDriveTypeW(p);
        wchar_t label[256] = L"", fs[64] = L"";
        DWORD serial = 0, maxcomp = 0, flags = 0;
        ULARGE_INTEGER avail, total, freeb;

        if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_REMOTE) {
            GetVolumeInformationW(p, label, 255, &serial, &maxcomp, &flags, fs, 63);
            avail.QuadPart = total.QuadPart = freeb.QuadPart = 0;
            GetDiskFreeSpaceExW(p, &avail, &total, &freeb);
            sw(out, p);
            str_addz(out, "  ");
            str_addz(out, (type == DRIVE_FIXED) ? "локальный" :
                          (type == DRIVE_REMOVABLE) ? "съёмный" :
                          (type == DRIVE_CDROM) ? "оптический" : "сетевой");
            if (label[0]) { str_addz(out, ", метка «"); sw(out, label); str_addz(out, "»"); }
            if (fs[0]) { str_addz(out, ", ФС "); sw(out, fs); }
            str_addch(out, '\n');
            if (total.QuadPart > 0) {
                double pct = 100.0 - (double)freeb.QuadPart * 100.0 / (double)total.QuadPart;
                str_addz(out, "    объём ");
                add_bytes(out, total.QuadPart);
                str_addz(out, ", свободно ");
                add_bytes(out, freeb.QuadPart);
                str_addf(out, ", заполнено %.1f%%\n", pct);
            }
            shown++;
        }
        p += wcslen(p) + 1;
    }
    if (!shown) str_addline(out, "  (подходящих дисков нет)");
}

static void b_sysinfo(Str *out)
{
    const OsVer *v = os_ver();
    wchar_t cbuf[256], ubuf[256];
    DWORD clen = 255, ulen = 255;

    str_addline(out, "=== Сведения о системе ===");
    str_addf(out, "ОС: %s (версия %lu.%lu, сборка %lu)%s%s\n", v->name,
             (unsigned long)v->major, (unsigned long)v->minor, (unsigned long)v->build,
             v->csd[0] ? ", " : "", v->csd[0] ? v->csd : "");
    str_addline(out, "Агент: %s %s", APP_NAME, APP_VERSION);

    if (GetComputerNameW(cbuf, &clen)) { str_addz(out, "Компьютер: "); swline(out, cbuf); }
    if (GetUserNameW(ubuf, &ulen)) { str_addz(out, "Пользователь: "); swline(out, ubuf); }

    str_addline(out, "Права администратора: %s", is_admin() ? "да" : "нет");

    b_cpu(out);

    {
        MEMORYSTATUSEX ms;
        memset(&ms, 0, sizeof(ms));
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            str_addz(out, "ОЗУ всего: ");
            add_bytes(out, ms.ullTotalPhys);
            str_addz(out, ", доступно: ");
            add_bytes(out, ms.ullAvailPhys);
            str_addf(out, ", загрузка %lu%%\n", (unsigned long)ms.dwMemoryLoad);
        }
    }
    b_disks(out);
}

static void b_memory(Str *out)
{
    MEMORYSTATUSEX ms;
    static const wchar_t *k = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
    char *pf;

    str_addline(out, "=== Память и файл подкачки ===");
    memset(&ms, 0, sizeof(ms));
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        str_addz(out, "Физическая память: всего ");
        add_bytes(out, ms.ullTotalPhys);
        str_addz(out, ", доступно ");
        add_bytes(out, ms.ullAvailPhys);
        str_addch(out, '\n');
        str_addz(out, "Виртуальная память: всего ");
        add_bytes(out, ms.ullTotalVirtual);
        str_addz(out, ", доступно ");
        add_bytes(out, ms.ullAvailVirtual);
        str_addch(out, '\n');
        str_addz(out, "Файл подкачки: всего ");
        add_bytes(out, ms.ullTotalPageFile);
        str_addz(out, ", доступно ");
        add_bytes(out, ms.ullAvailPageFile);
        str_addch(out, '\n');
        str_addf(out, "Загрузка памяти: %lu%%\n", (unsigned long)ms.dwMemoryLoad);
    } else {
        str_addline(out, "Не удалось получить сведения о памяти.");
    }

    pf = reg_str(HKEY_LOCAL_MACHINE, k, L"PagingFiles");
    str_addz(out, "Файлы подкачки: ");
    str_addz(out, (pf && *pf) ? pf : "не заданы явно (управляется системой)");
    str_addch(out, '\n');
    xfree(pf);

    {
        DWORD v = 0;
        if (reg_dword(HKEY_LOCAL_MACHINE, k, L"ClearPageFileAtShutdown", &v))
            str_addline(out, "Очистка файла подкачки при завершении: %s", v ? "да" : "нет");
    }
    {
        DWORD v = 0;
        if (reg_dword(HKEY_LOCAL_MACHINE, k, L"DisablePagingExecutive", &v))
            str_addline(out, "Подкачка системных файлов отключена: %s", v ? "да" : "нет");
    }
}

/* ================= устройства ================= */

typedef DWORD (WINAPI *A7_CMGetDevNodeStatus)(PULONG, PULONG, DWORD, ULONG);

static DWORD dev_problem_code(DWORD devinst)
{
    static A7_CMGetDevNodeStatus fn = NULL;
    static int tried = 0;
    ULONG status = 0, prob = 0;

    if (!tried) {
        HMODULE m = LoadLibraryW(L"cfgmgr32.dll");
        if (m) fn = A7_PROC(m, "CM_Get_DevNode_Status", A7_CMGetDevNodeStatus);
        tried = 1;
    }
    if (!fn) return 0;
    if (fn(&status, &prob, devinst, 0) != 0) return 0;   /* CR_SUCCESS == 0 */
    return (DWORD)prob;
}

static char *dev_prop(HDEVINFO set, SP_DEVINFO_DATA *di, DWORD prop)
{
    DWORD need = 0, type = 0;
    wchar_t *buf;
    char *res = NULL;

    if (!SetupDiGetDeviceRegistryPropertyW(set, di, prop, &type, NULL, 0, &need) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return NULL;
    if (need == 0 || need > 1024 * 256) return NULL;

    buf = (wchar_t *)xmalloc(need + 4 * sizeof(wchar_t));
    memset(buf, 0, need + 4 * sizeof(wchar_t));
    if (SetupDiGetDeviceRegistryPropertyW(set, di, prop, &type, (PBYTE)buf, need, NULL)) {
        if (type == REG_MULTI_SZ) {
            Str s;
            const wchar_t *p = buf;
            str_init(&s);
            while (*p) {
                char *u = w_to_u8(p);
                if (u) { if (s.len) str_addz(&s, ", "); str_addz(&s, u); xfree(u); }
                p += wcslen(p) + 1;
            }
            res = str_take(&s);
            str_free(&s);
        } else {
            res = w_to_u8(buf);
        }
    }
    xfree(buf);
    return res;
}

static char *dev_instance_id(HDEVINFO set, SP_DEVINFO_DATA *di)
{
    wchar_t buf[512];
    if (SetupDiGetDeviceInstanceIdW(set, di, buf, 512, NULL)) return w_to_u8(buf);
    return NULL;
}

typedef struct { int code; const char *text; const char *hint; } ProbInfo;

/* Коды проблем устройств (Device Manager / CM_PROB_*), тексты по документации Microsoft. */
static const ProbInfo g_probs[] = {
    { 1,  "Устройство настроено неправильно", "Обновите или переустановите драйвер." },
    { 2,  "Windows не может загрузить драйвер устройства", "Переустановите драйвер." },
    { 3,  "Драйвер повреждён либо не хватает памяти или ресурсов", "Переустановите драйвер, освободите память." },
    { 4,  "Драйвер или реестр повреждены", "Проверьте реестр, переустановите драйвер, выполните sfc /scannow." },
    { 5,  "Драйверу нужен ресурс, которым Windows не может управлять", "Освободите ресурсы (IRQ/DMA/память), проверьте BIOS." },
    { 6,  "Ресурсы устройства заняты другим устройством", "Отключите конфликтующее устройство или измените ресурсы в BIOS." },
    { 7,  "Windows не может инициализировать драйвер устройства", "Переустановите драйвер." },
    { 8,  "BIOS/прошивка неверно сообщают ресурсы устройства", "Обновите BIOS и проверьте его настройки." },
    { 9,  "Windows не может инициализировать драйвер устройства", "Переустановите драйвер." },
    { 10, "Устройство не может запуститься", "Обновите драйвер, проверьте подключение." },
    { 11, "Устройство не ответило Windows вовремя", "Проверьте подключение, перезагрузите компьютер." },
    { 12, "Устройству не хватает свободных ресурсов", "Освободите системные ресурсы." },
    { 13, "Не удаётся проверить цифровую подпись драйверов", "Установите подписанный драйвер с сайта производителя." },
    { 14, "Устройство заработает после перезагрузки", "Перезагрузите компьютер." },
    { 15, "Устройство работает неправильно из-за проблемы с драйвером", "Обновите драйвер." },
    { 16, "Windows не может определить все ресурсы устройства", "Проверьте настройки BIOS и самого устройства." },
    { 17, "Устройство сообщает о проблеме", "Обновите драйвер, проверьте подключение." },
    { 18, "Windows не может запустить устройство", "Обновите или переустановите драйвер." },
    { 19, "Windows не может запустить устройство", "Обновите или переустановите драйвер." },
    { 20, "Windows не может запустить устройство", "Обновите или переустановите драйвер." },
    { 21, "Windows отключает это устройство", "Проверьте политики и драйвер, включите устройство." },
    { 22, "Устройство отключено", "Включите устройство (действие enable_device)." },
    { 23, "Windows остановила устройство из-за проблем", "Переустановите драйвер." },
    { 24, "Устройство отсутствует, работает неправильно или установлены не все драйверы", "Проверьте подключение и драйверы." },
    { 25, "Windows всё ещё настраивает класс устройства", "Подождите или перезагрузите компьютер." },
    { 26, "Устройство настроено неправильно", "Обновите драйвер." },
    { 27, "Windows не завершила настройку устройства", "Перезагрузите компьютер." },
    { 28, "Драйверы устройства не установлены", "Установите драйвер." },
    { 29, "Устройство отключено: прошивка не выделила нужные ресурсы", "Проверьте BIOS/прошивку." },
    { 30, "Устройство использует IRQ, занятый другим устройством", "Измените ресурсы в BIOS или отключите конфликтующее устройство." },
    { 31, "Windows не может загрузить драйверы, необходимые устройству", "Переустановите драйверы." },
    { 32, "Служба (драйвер) устройства отключена", "Включите службу драйвера или переустановите драйвер." },
    { 38, "Предыдущая версия драйвера всё ещё загружена в память", "Перезагрузите компьютер." },
    { 39, "Конфликт с другим устройством или драйвером", "Отключите конфликтующее устройство, обновите драйверы." },
    { 41, "Драйвер загружен, но само устройство не найдено", "Проверьте подключение устройства." },
    { 42, "Уже работает дублирующее устройство", "Удалите дубликат устройства." },
    { 43, "Windows остановила устройство из-за проблем", "Переустановите драйвер." },
    { 45, "Устройство не подключено к компьютеру", "Подключите устройство." },
    { 47, "Устройство подготовлено к безопасному извлечению", "Подключите устройство заново." },
    { 48, "ПО устройства заблокировано: известны проблемы с Windows", "Обновите драйвер до совместимой версии." },
    { 49, "Прошивка (BIOS/UEFI) не выделяет достаточно ресурсов", "Обновите BIOS/UEFI и проверьте настройки." },
    { 50, "Windows не может применить все свойства устройства", "Перезагрузите компьютер, обновите драйвер." },
    { 52, "Не удаётся проверить цифровую подпись драйверов", "Установите подписанный драйвер с сайта производителя." },
    { 53, "Устройство зарезервировано отладчиком ядра Windows", "Отключите отладку ядра." },
    { 54, "Устройство отказало и перезапускается", "Подождите; если повторяется — обновите драйвер." }
};

static const ProbInfo *prob_info(DWORD code)
{
    size_t i;
    for (i = 0; i < sizeof(g_probs) / sizeof(g_probs[0]); i++)
        if ((DWORD)g_probs[i].code == code) return &g_probs[i];
    return NULL;
}

static void b_devices(Str *out, int only_problem, int limit)
{
    HDEVINFO set;
    SP_DEVINFO_DATA di;
    DWORD idx = 0;
    int total = 0, shown = 0, problems = 0;

    set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) {
        str_addline(out, "Не удалось получить список устройств (код %lu).", (unsigned long)GetLastError());
        return;
    }

    str_addline(out, only_problem ? "=== Устройства с проблемами ===" : "=== Все устройства ===");

    memset(&di, 0, sizeof(di));
    di.cbSize = sizeof(di);
    while (SetupDiEnumDeviceInfo(set, idx, &di)) {
        char *desc, *cls, *inst, *hwid, *loc;
        DWORD prob;
        idx++;
        total++;
        prob = dev_problem_code(di.DevInst);
        if (prob) problems++;
        if (only_problem && !prob) continue;

        desc = dev_prop(set, &di, SPDRP_DEVICEDESC);
        cls  = dev_prop(set, &di, SPDRP_CLASS);
        inst = dev_instance_id(set, &di);
        hwid = dev_prop(set, &di, SPDRP_HARDWAREID);
        loc  = dev_prop(set, &di, SPDRP_LOCATION_INFORMATION);

        shown++;
        str_addf(out, "%d) ", shown);
        str_addz(out, (desc && *desc) ? desc : "(без названия)");
        str_addch(out, '\n');
        if (cls && *cls)  str_addline(out, "   Класс: %s", cls);
        if (inst && *inst) str_addline(out, "   ID: %s", inst);
        if (hwid && *hwid) str_addline(out, "   Hardware ID: %s", hwid);
        if (loc && *loc)  str_addline(out, "   Расположение: %s", loc);
        if (prob) {
            const ProbInfo *pi = prob_info(prob);
            if (pi) {
                str_addline(out, "   Код проблемы: %lu — %s", (unsigned long)prob, pi->text);
                str_addline(out, "   Что делать: %s", pi->hint);
            } else {
                str_addline(out, "   Код проблемы: %lu — неизвестный код", (unsigned long)prob);
                str_addline(out, "   Что делать: обновите драйвер устройства.");
            }
        } else if (!only_problem) {
            str_addline(out, "   Состояние: работает нормально");
        }

        xfree(desc); xfree(cls); xfree(inst); xfree(hwid); xfree(loc);

        if (limit > 0 && shown >= limit) {
            str_addline(out, "… вывод ограничен %d устройствами.", limit);
            break;
        }
    }

    SetupDiDestroyDeviceInfoList(set);
    str_addline(out, "Всего устройств: %d, с проблемами: %d, показано: %d", total, problems, shown);
    if (only_problem && shown == 0)
        str_addline(out, "Устройств с проблемами не обнаружено.");
}

/* Находит устройство по ID экземпляра. 1 = найдено. */
static int dev_find_by_id(HDEVINFO set, SP_DEVINFO_DATA *out, const wchar_t *instid)
{
    DWORD idx = 0;
    memset(out, 0, sizeof(*out));
    out->cbSize = sizeof(*out);
    while (SetupDiEnumDeviceInfo(set, idx, out)) {
        wchar_t buf[512];
        idx++;
        if (SetupDiGetDeviceInstanceIdW(set, out, buf, 512, NULL) && _wcsicmp(buf, instid) == 0)
            return 1;
    }
    return 0;
}

static void b_driver_detail(Str *out, const char *device_id)
{
    HDEVINFO set;
    SP_DEVINFO_DATA di;
    wchar_t *wid;
    char *desc, *cls, *hwid, *loc, *inst, *drv;

    str_addline(out, "=== Драйвер устройства ===");
    if (!device_id || !*device_id) { str_addline(out, "Не указан параметр device_id."); return; }

    wid = u8_to_w(device_id);
    if (!wid) { str_addline(out, "Некорректный device_id."); return; }

    set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) {
        str_addline(out, "Не удалось открыть список устройств (код %lu).", (unsigned long)GetLastError());
        xfree(wid);
        return;
    }

    if (!dev_find_by_id(set, &di, wid)) {
        str_addline(out, "Устройство с ID «%s» не найдено среди подключённых.", device_id);
        SetupDiDestroyDeviceInfoList(set);
        xfree(wid);
        return;
    }
    xfree(wid);

    desc = dev_prop(set, &di, SPDRP_DEVICEDESC);
    cls  = dev_prop(set, &di, SPDRP_CLASS);
    hwid = dev_prop(set, &di, SPDRP_HARDWAREID);
    loc  = dev_prop(set, &di, SPDRP_LOCATION_INFORMATION);
    inst = dev_instance_id(set, &di);
    drv  = dev_prop(set, &di, SPDRP_DRIVER);

    str_addz(out, "Устройство: "); str_addz(out, (desc && *desc) ? desc : "(без названия)"); str_addch(out, '\n');
    if (inst && *inst) str_addline(out, "ID: %s", inst);
    if (cls && *cls) str_addline(out, "Класс: %s", cls);
    if (hwid && *hwid) str_addline(out, "Hardware ID: %s", hwid);
    if (loc && *loc) str_addline(out, "Расположение: %s", loc);
    {
        DWORD prob = dev_problem_code(di.DevInst);
        const ProbInfo *pi = prob_info(prob);
        if (prob) {
            str_addline(out, "Код проблемы: %lu — %s", (unsigned long)prob, pi ? pi->text : "неизвестный код");
            if (pi) str_addline(out, "Что делать: %s", pi->hint);
        } else {
            str_addline(out, "Состояние: работает нормально");
        }
    }

    if (drv && *drv) {
        wchar_t *wdrv = u8_to_w(drv);
        wchar_t sub[1024];
        HKEY k;
        str_addline(out, "Ключ драйвера: %s", drv);
        if (wdrv) {
            _snwprintf(sub, 1023, L"SYSTEM\\CurrentControlSet\\Control\\Class\\%s", wdrv);
            sub[1023] = 0;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_READ, &k) == ERROR_SUCCESS) {
                RegCloseKey(k);
                add_reg_line(out, "Описание драйвера: ", HKEY_LOCAL_MACHINE, sub, L"DriverDesc");
                add_reg_line(out, "Версия драйвера: ", HKEY_LOCAL_MACHINE, sub, L"DriverVersion");
                add_reg_line(out, "Дата драйвера: ", HKEY_LOCAL_MACHINE, sub, L"DriverDate");
                add_reg_line(out, "Поставщик: ", HKEY_LOCAL_MACHINE, sub, L"ProviderName");
                add_reg_line(out, "INF-файл: ", HKEY_LOCAL_MACHINE, sub, L"InfPath");
                add_reg_line(out, "Совпадающий ID: ", HKEY_LOCAL_MACHINE, sub, L"MatchingDeviceId");
            } else {
                str_addline(out, "Не удалось открыть ветку реестра драйвера.");
            }
            xfree(wdrv);
        }
    } else {
        str_addline(out, "Сведения о драйвере в реестре отсутствуют.");
    }

    xfree(desc); xfree(cls); xfree(hwid); xfree(loc); xfree(inst); xfree(drv);
    SetupDiDestroyDeviceInfoList(set);
}

/* ================= драйверы (список) ================= */

static void b_drivers(Str *out, volatile LONG *stop)
{
    const OsVer *v = os_ver();
    char *res;

    str_addline(out, "=== Установленные драйверы ===");
    if (v->win7plus) {
        res = tools_run_cmd("driverquery /v /fo csv", 180000, NULL, stop);
    } else {
        res = tools_run_cmd("wmic path Win32_PnPSignedDriver get DeviceName,DriverVersion,DriverDate /value",
                            180000, NULL, stop);
    }
    if (res) { str_addz(out, res); xfree(res); }
    else str_addline(out, "Не удалось получить список драйверов.");
}

/* ================= службы ================= */

static const char *svc_state_name(DWORD st)
{
    switch (st) {
        case SERVICE_STOPPED:          return "остановлена";
        case SERVICE_START_PENDING:    return "запускается";
        case SERVICE_STOP_PENDING:     return "останавливается";
        case SERVICE_RUNNING:          return "работает";
        case SERVICE_CONTINUE_PENDING: return "возобновляется";
        case SERVICE_PAUSE_PENDING:    return "приостанавливается";
        case SERVICE_PAUSED:           return "приостановлена";
        default:                       return "неизвестно";
    }
}

static const char *svc_start_name(DWORD st)
{
    switch (st) {
        case SERVICE_BOOT_START:   return "загрузочный";
        case SERVICE_SYSTEM_START: return "системный";
        case SERVICE_AUTO_START:   return "автоматически";
        case SERVICE_DEMAND_START: return "вручную";
        case SERVICE_DISABLED:     return "отключена";
        default:                   return "неизвестно";
    }
}

static void svc_append_config(Str *out, SC_HANDLE h)
{
    DWORD need = 0;
    QUERY_SERVICE_CONFIGW *cfg;

    QueryServiceConfigW(h, NULL, 0, &need);
    if (need == 0) { str_addline(out, "   Конфигурация недоступна."); return; }
    cfg = (QUERY_SERVICE_CONFIGW *)xmalloc(need + 8);
    if (QueryServiceConfigW(h, cfg, need, &need)) {
        str_addline(out, "   Тип запуска: %s", svc_start_name(cfg->dwStartType));
        if (cfg->lpBinaryPathName) { str_addz(out, "   Исполняемый файл: "); swline(out, cfg->lpBinaryPathName); }
        if (cfg->lpServiceStartName && cfg->lpServiceStartName[0]) {
            str_addz(out, "   Учётная запись: ");
            swline(out, cfg->lpServiceStartName);
        } else {
            str_addline(out, "   Учётная запись: LocalSystem");
        }
        if (cfg->lpDisplayName) { str_addz(out, "   Отображаемое имя: "); swline(out, cfg->lpDisplayName); }
    } else {
        str_addline(out, "   Не удалось прочитать конфигурацию (код %lu).", (unsigned long)GetLastError());
    }
    xfree(cfg);
}

static void b_services(Str *out, const char *filter, int with_config)
{
    SC_HANDLE scm;
    DWORD bytesNeeded = 0, returned = 0, resume = 0;
    BYTE *buf = NULL;
    ENUM_SERVICE_STATUS_PROCESSW *ss;
    DWORD i;
    int shown = 0, total = 0;
    char *flt = NULL;

    str_addline(out, "=== Службы ===");
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) {
        str_addline(out, "Не удалось открыть диспетчер служб (код %lu).", (unsigned long)GetLastError());
        return;
    }

    if (filter && *filter) { flt = xstrdup(filter); str_addline(out, "Фильтр: «%s»", filter); }

    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                          NULL, 0, &bytesNeeded, &returned, &resume, NULL);
    if (bytesNeeded == 0) {
        str_addline(out, "Список служб пуст.");
        CloseServiceHandle(scm);
        xfree(flt);
        return;
    }
    buf = (BYTE *)xmalloc(bytesNeeded + 16);
    returned = 0; resume = 0;
    if (!EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                               buf, bytesNeeded, &bytesNeeded, &returned, &resume, NULL)) {
        str_addline(out, "Не удалось перечислить службы (код %lu).", (unsigned long)GetLastError());
        xfree(buf);
        CloseServiceHandle(scm);
        xfree(flt);
        return;
    }

    ss = (ENUM_SERVICE_STATUS_PROCESSW *)buf;
    for (i = 0; i < returned; i++) {
        char *nm = w_to_u8(ss[i].lpServiceName);
        char *dn = w_to_u8(ss[i].lpDisplayName);
        total++;
        if (flt) {
            int match = (nm && str_ifind(nm, flt)) || (dn && str_ifind(dn, flt));
            if (!match) { xfree(nm); xfree(dn); continue; }
        }
        shown++;
        str_addf(out, "%d) ", shown);
        str_addz(out, nm ? nm : "?");
        if (dn && *dn) { str_addz(out, " — "); str_addz(out, dn); }
        str_addch(out, '\n');
        str_addline(out, "   Состояние: %s", svc_state_name(ss[i].ServiceStatusProcess.dwCurrentState));
        if (with_config) {
            SC_HANDLE h = OpenServiceW(scm, ss[i].lpServiceName, SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS);
            if (h) { svc_append_config(out, h); CloseServiceHandle(h); }
            else str_addline(out, "   Конфигурация недоступна (код %lu).", (unsigned long)GetLastError());
        }
        xfree(nm); xfree(dn);
        if (shown >= 400) { str_addline(out, "… вывод ограничен 400 службами."); break; }
    }

    str_addline(out, "Всего служб: %lu, показано: %d", (unsigned long)returned, shown);
    xfree(buf);
    CloseServiceHandle(scm);
    xfree(flt);
}

static void b_service_detail(Str *out, const char *name)
{
    SC_HANDLE scm, h;
    wchar_t *wn;
    SERVICE_STATUS_PROCESS st;
    DWORD need = 0;

    str_addline(out, "=== Служба ===");
    if (!name || !*name) { str_addline(out, "Не указан параметр name."); return; }
    wn = u8_to_w(name);
    if (!wn) { str_addline(out, "Некорректное имя службы."); return; }

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        str_addline(out, "Не удалось открыть диспетчер служб (код %lu).", (unsigned long)GetLastError());
        xfree(wn);
        return;
    }
    h = OpenServiceW(scm, wn, SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS);
    xfree(wn);
    if (!h) {
        DWORD e = GetLastError();
        if (e == ERROR_SERVICE_DOES_NOT_EXIST) str_addline(out, "Служба «%s» не найдена.", name);
        else if (e == ERROR_ACCESS_DENIED) str_addline(out, "Недостаточно прав для чтения сведений о службе.");
        else str_addline(out, "Не удалось открыть службу (код %lu).", (unsigned long)e);
        CloseServiceHandle(scm);
        return;
    }

    str_addline(out, "Имя: %s", name);
    memset(&st, 0, sizeof(st));
    if (QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO, (LPBYTE)&st, sizeof(st), &need)) {
        str_addline(out, "Состояние: %s", svc_state_name(st.dwCurrentState));
        str_addline(out, "PID: %lu", (unsigned long)st.dwProcessId);
        str_addline(out, "Принимает команды: %s", (st.dwControlsAccepted & SERVICE_ACCEPT_STOP) ? "остановка" : "нет");
    }
    svc_append_config(out, h);

    /* описание службы */
    {
        DWORD cb = 0;
        QueryServiceConfig2W(h, SERVICE_CONFIG_DESCRIPTION, NULL, 0, &cb);
        if (cb > 0) {
            BYTE *b = (BYTE *)xmalloc(cb + 8);
            if (QueryServiceConfig2W(h, SERVICE_CONFIG_DESCRIPTION, b, cb, &cb)) {
                SERVICE_DESCRIPTIONW *sd = (SERVICE_DESCRIPTIONW *)b;
                if (sd->lpDescription && sd->lpDescription[0]) {
                    str_addz(out, "Описание: ");
                    swline(out, sd->lpDescription);
                }
            }
            xfree(b);
        }
    }

    CloseServiceHandle(h);
    CloseServiceHandle(scm);
}

static const char *svc_err_text(DWORD e)
{
    switch (e) {
        case ERROR_ACCESS_DENIED:              return "Недостаточно прав (нужны права администратора).";
        case ERROR_SERVICE_DOES_NOT_EXIST:     return "Служба не найдена.";
        case ERROR_SERVICE_ALREADY_RUNNING:    return "Служба уже запущена.";
        case ERROR_SERVICE_NOT_ACTIVE:         return "Служба не запущена.";
        case ERROR_SERVICE_CANNOT_ACCEPT_CTRL: return "Служба не принимает эту команду.";
        case ERROR_DEPENDENT_SERVICES_RUNNING: return "Работают зависимые службы — сначала остановите их.";
        case ERROR_SERVICE_DISABLED:           return "Служба отключена — сначала включите её (set_service_startup).";
        case ERROR_SERVICE_LOGON_FAILED:       return "Не удалось войти под учётной записью службы.";
        case ERROR_SERVICE_REQUEST_TIMEOUT:    return "Служба не ответила за отведённое время.";
        case ERROR_PATH_NOT_FOUND:             return "Не найден исполняемый файл службы.";
        case ERROR_FILE_NOT_FOUND:             return "Не найден исполняемый файл службы.";
        default:                               return NULL;
    }
}

static int svc_wait_state(SC_HANDLE h, DWORD want, int timeout_ms, ToolCtx *ctx)
{
    double t0 = now_ms();
    for (;;) {
        SERVICE_STATUS_PROCESS st;
        DWORD need = 0;
        memset(&st, 0, sizeof(st));
        if (!QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO, (LPBYTE)&st, sizeof(st), &need))
            return 0;
        if (st.dwCurrentState == want) return 1;
        if (ctx_stopped(ctx)) return 0;
        if (now_ms() - t0 > (double)timeout_ms) return 0;
        Sleep(300);
    }
}

static char *svc_control(const JVal *args, ToolCtx *ctx, int op)
{
    const char *name = json_get_str(args, "name", NULL);
    const char *mode = json_get_str(args, "mode", "auto");
    SC_HANDLE scm = NULL, h = NULL;
    wchar_t *wn = NULL;
    Str out;
    DWORD e = 0;
    int ok = 0;

    str_init(&out);
    if (!name || !*name) {
        str_addline(&out, "Не указан параметр name (имя службы).");
        return str_take(&out);
    }

    {
        Str q;
        str_init(&q);
        str_addz(&q, "Служба: ");
        str_addz(&q, name);
        if (op == 3) { str_addz(&q, ", режим запуска: "); str_addz(&q, mode); }
        if (!need_confirm(ctx, "Управление службой", q.data ? q.data : name)) {
            str_free(&q);
            return deny_msg();
        }
        str_free(&q);
    }

    wn = u8_to_w(name);
    if (!wn) { str_addline(&out, "Некорректное имя службы."); return str_take(&out); }

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        str_addline(&out, "Не удалось открыть диспетчер служб (код %lu). Нужны права администратора.",
                    (unsigned long)GetLastError());
        xfree(wn);
        return str_take(&out);
    }
    h = OpenServiceW(scm, wn, SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS |
                            SERVICE_CHANGE_CONFIG | SERVICE_QUERY_CONFIG);
    xfree(wn);
    if (!h) {
        e = GetLastError();
        {
            const char *t = svc_err_text(e);
            if (t) str_addline(&out, "%s", t);
            else str_addline(&out, "Не удалось открыть службу (код %lu).", (unsigned long)e);
        }
        CloseServiceHandle(scm);
        return str_take(&out);
    }

    if (op == 0) {          /* запуск */
        if (StartServiceW(h, 0, NULL)) {
            ctx_progress(ctx, "Запускаю службу %s…", name);
            if (svc_wait_state(h, SERVICE_RUNNING, 30000, ctx)) {
                str_addline(&out, "Служба «%s» запущена.", name);
                ok = 1;
            } else {
                str_addline(&out, "Команда запуска отправлена, но служба не перешла в состояние «работает» за 30 с.");
                ok = 1;
            }
        } else {
            e = GetLastError();
            const char *t = svc_err_text(e);
            if (t) str_addline(&out, "Не удалось запустить службу «%s». %s", name, t);
            else str_addline(&out, "Не удалось запустить службу «%s» (код %lu).", name, (unsigned long)e);
        }
    } else if (op == 1 || op == 2) {   /* остановка / перезапуск */
        SERVICE_STATUS st;
        memset(&st, 0, sizeof(st));
        if (ControlService(h, SERVICE_CONTROL_STOP, &st)) {
            ctx_progress(ctx, "Останавливаю службу %s…", name);
            svc_wait_state(h, SERVICE_STOPPED, 30000, ctx);
            str_addline(&out, "Служба «%s» остановлена.", name);
            ok = 1;
        } else {
            e = GetLastError();
            if (e == ERROR_SERVICE_NOT_ACTIVE) {
                str_addline(&out, "Служба «%s» уже остановлена.", name);
                ok = 1;
            } else {
                const char *t = svc_err_text(e);
                if (t) str_addline(&out, "Не удалось остановить службу «%s». %s", name, t);
                else str_addline(&out, "Не удалось остановить службу «%s» (код %lu).", name, (unsigned long)e);
            }
        }
        if (op == 2 && ok) {
            if (StartServiceW(h, 0, NULL)) {
                ctx_progress(ctx, "Запускаю службу %s…", name);
                if (svc_wait_state(h, SERVICE_RUNNING, 30000, ctx))
                    str_addline(&out, "Служба «%s» перезапущена.", name);
                else
                    str_addline(&out, "Команда запуска отправлена, но служба не перешла в состояние «работает».");
            } else {
                e = GetLastError();
                const char *t = svc_err_text(e);
                if (t) str_addline(&out, "Не удалось запустить службу «%s». %s", name, t);
                else str_addline(&out, "Не удалось запустить службу «%s» (код %lu).", name, (unsigned long)e);
            }
        }
    } else {                /* режим запуска */
        DWORD st = SERVICE_AUTO_START;
        if (str_ieq(mode, "auto")) st = SERVICE_AUTO_START;
        else if (str_ieq(mode, "manual")) st = SERVICE_DEMAND_START;
        else if (str_ieq(mode, "disabled")) st = SERVICE_DISABLED;
        else {
            str_addline(&out, "Неизвестный режим «%s». Допустимо: auto, manual, disabled.", mode);
            CloseServiceHandle(h);
            CloseServiceHandle(scm);
            return str_take(&out);
        }
        if (ChangeServiceConfigW(h, SERVICE_NO_CHANGE, st, SERVICE_NO_CHANGE,
                                 NULL, NULL, NULL, NULL, NULL, NULL, NULL)) {
            str_addline(&out, "Режим запуска службы «%s» изменён на «%s».", name, svc_start_name(st));
            ok = 1;
        } else {
            e = GetLastError();
            const char *t = svc_err_text(e);
            if (t) str_addline(&out, "Не удалось изменить режим запуска. %s", t);
            else str_addline(&out, "Не удалось изменить режим запуска (код %lu).", (unsigned long)e);
        }
    }

    if (ok) log_msg("tools_sys: служба %s, операция %d — успешно", name, op);
    CloseServiceHandle(h);
    CloseServiceHandle(scm);
    return str_take(&out);
}

/* ================= автозагрузка ================= */

static void startup_reg(Str *out, HKEY root, const wchar_t *sub, const char *where)
{
    HKEY k = NULL;
    DWORD idx = 0;
    int n = 0;

    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    for (;;) {
        wchar_t name[512];
        DWORD cb = (DWORD)(sizeof(name) / sizeof(name[0]));
        DWORD type = 0, vcb = 0;
        if (RegEnumValueW(k, idx, name, &cb, NULL, &type, NULL, &vcb) != ERROR_SUCCESS) break;
        idx++;
        if (type == REG_SZ || type == REG_EXPAND_SZ) {
            wchar_t *val = (wchar_t *)xmalloc(vcb + 2 * sizeof(wchar_t));
            memset(val, 0, vcb + 2 * sizeof(wchar_t));
            if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)val, &vcb) == ERROR_SUCCESS) {
                n++;
                str_addz(out, "  [");
                str_addz(out, where);
                str_addz(out, "] ");
                sw(out, name);
                str_addz(out, " = ");
                swline(out, val);
            }
            xfree(val);
        }
    }
    RegCloseKey(k);
}

static void startup_folder(Str *out, int csidl, const char *title)
{
    wchar_t path[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int n = 0;

    if (SHGetFolderPathW(NULL, csidl, NULL, SHGFP_TYPE_CURRENT, path) != S_OK) return;
    {
        wchar_t mask[MAX_PATH + 16];
        _snwprintf(mask, MAX_PATH + 15, L"%s\\*", path);
        mask[MAX_PATH + 15] = 0;
        h = FindFirstFileW(mask, &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (fd.cFileName[0] == L'.') continue;
            n++;
            str_addz(out, "  [");
            str_addz(out, title);
            str_addz(out, "] ");
            swline(out, fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (n == 0) {
        str_addz(out, "  [");
        str_addz(out, title);
        str_addline(out, "] (пусто)");
    }
}

static void b_startup(Str *out)
{
    str_addline(out, "=== Автозагрузка ===");
    str_addline(out, "Реестр:");
    startup_reg(out, HKEY_CURRENT_USER,
                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", "HKCU\\Run");
    startup_reg(out, HKEY_CURRENT_USER,
                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce", "HKCU\\RunOnce");
    startup_reg(out, HKEY_LOCAL_MACHINE,
                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM\\Run");
    startup_reg(out, HKEY_LOCAL_MACHINE,
                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce", "HKLM\\RunOnce");
    startup_reg(out, HKEY_LOCAL_MACHINE,
                L"SOFTWARE\\Wow6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM\\Wow6432\\Run");
    startup_reg(out, HKEY_LOCAL_MACHINE,
                L"SOFTWARE\\Wow6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce", "HKLM\\Wow6432\\RunOnce");
    str_addline(out, "Папки автозагрузки:");
    startup_folder(out, CSIDL_STARTUP, "Пользователь");
    startup_folder(out, CSIDL_COMMON_STARTUP, "Общая");
}

/* ================= процессы ================= */

typedef struct {
    DWORD  pid;
    char  *name;
    char  *path;
    SIZE_T mem;
} ProcInfo;

static int proc_cmp(const void *a, const void *b)
{
    const ProcInfo *pa = (const ProcInfo *)a;
    const ProcInfo *pb = (const ProcInfo *)b;
    if (pa->mem > pb->mem) return -1;
    if (pa->mem < pb->mem) return 1;
    return 0;
}

typedef BOOL (WINAPI *A7_GetProcessMemoryInfo)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
typedef DWORD (WINAPI *A7_GetModuleFileNameExW)(HANDLE, HMODULE, LPWSTR, DWORD);

typedef struct {
    ProcInfo *items;
    size_t    count;
    size_t    cap;
} ProcList;

static void proclist_add(ProcList *pl, DWORD pid, const wchar_t *name, SIZE_T mem, const wchar_t *path)
{
    ProcInfo *p;
    if (pl->count == pl->cap) {
        pl->cap = pl->cap ? pl->cap * 2 : 256;
        pl->items = (ProcInfo *)xrealloc(pl->items, pl->cap * sizeof(ProcInfo));
    }
    p = &pl->items[pl->count++];
    p->pid = pid;
    p->name = name ? w_to_u8(name) : xstrdup("?");
    p->path = path ? w_to_u8(path) : NULL;
    p->mem = mem;
}

static void proclist_free(ProcList *pl)
{
    size_t i;
    for (i = 0; i < pl->count; i++) { xfree(pl->items[i].name); xfree(pl->items[i].path); }
    xfree(pl->items);
    pl->items = NULL; pl->count = pl->cap = 0;
}

static void proc_collect(ProcList *pl)
{
    HANDLE snap;
    PROCESSENTRY32W pe;
    HMODULE psapi = NULL;
    A7_GetProcessMemoryInfo fnMem = NULL;
    A7_GetModuleFileNameExW fnPath = NULL;

    memset(pl, 0, sizeof(*pl));
    psapi = LoadLibraryW(L"psapi.dll");
    if (psapi) {
        fnMem = A7_PROC(psapi, "GetProcessMemoryInfo", A7_GetProcessMemoryInfo);
        fnPath = A7_PROC(psapi, "GetModuleFileNameExW", A7_GetModuleFileNameExW);
    }

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            SIZE_T mem = 0;
            wchar_t pathbuf[MAX_PATH];
            const wchar_t *path = NULL;
            HANDLE hp = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID);
            if (hp) {
                if (fnMem) {
                    PROCESS_MEMORY_COUNTERS pmc;
                    memset(&pmc, 0, sizeof(pmc));
                    pmc.cb = sizeof(pmc);
                    if (fnMem(hp, &pmc, sizeof(pmc))) mem = pmc.WorkingSetSize;
                }
                if (fnPath) {
                    pathbuf[0] = 0;
                    if (fnPath(hp, NULL, pathbuf, MAX_PATH) && pathbuf[0]) path = pathbuf;
                }
                CloseHandle(hp);
            }
            proclist_add(pl, pe.th32ProcessID, pe.szExeFile, mem, path);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

static void b_processes(Str *out, int top)
{
    ProcList pl;
    size_t i;
    size_t lim;

    if (top <= 0) top = 40;
    if (top > 1000) top = 1000;

    str_addline(out, "=== Процессы (по убыванию памяти, первые %d) ===", top);
    proc_collect(&pl);
    if (pl.count == 0) {
        str_addline(out, "Не удалось получить список процессов.");
        return;
    }
    qsort(pl.items, pl.count, sizeof(ProcInfo), proc_cmp);
    lim = (size_t)top < pl.count ? (size_t)top : pl.count;
    for (i = 0; i < lim; i++) {
        str_addf(out, "%3lu  %-28s ", (unsigned long)pl.items[i].pid,
                 pl.items[i].name ? pl.items[i].name : "?");
        add_bytes(out, (unsigned __int64)pl.items[i].mem);
        if (pl.items[i].path) { str_addz(out, "  "); str_addz(out, pl.items[i].path); }
        str_addch(out, '\n');
    }
    str_addline(out, "Всего процессов: %lu", (unsigned long)pl.count);
    proclist_free(&pl);
}

/* ================= установленные программы ================= */

static void apps_from_key(Str *out, HKEY root, const wchar_t *sub, const char *where,
                          int *count, int limit)
{
    HKEY k = NULL;
    DWORD idx = 0;

    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    for (;;) {
        wchar_t name[512];
        DWORD cb = (DWORD)(sizeof(name) / sizeof(name[0]));
        FILETIME ft;
        HKEY sub2 = NULL;
        char *dn, *dv, *pub, *dt, *un;

        if (RegEnumKeyExW(k, idx, name, &cb, NULL, NULL, NULL, &ft) != ERROR_SUCCESS) break;
        idx++;
        if (RegOpenKeyExW(k, name, 0, KEY_READ, &sub2) != ERROR_SUCCESS) continue;

        {
            wchar_t full[1024];
            _snwprintf(full, 1023, L"%s\\%s", sub, name);
            full[1023] = 0;
            dn = reg_str(root, full, L"DisplayName");
            if (dn && *dn) {
                (*count)++;
                str_addz(out, "• ");
                str_addz(out, dn);
                dv = reg_str(root, full, L"DisplayVersion");
                if (dv && *dv) { str_addz(out, "  v"); str_addz(out, dv); }
                xfree(dv);
                pub = reg_str(root, full, L"Publisher");
                if (pub && *pub) { str_addz(out, "  — "); str_addz(out, pub); }
                xfree(pub);
                dt = reg_str(root, full, L"InstallDate");
                if (dt && *dt) { str_addz(out, "  (установлено "); str_addz(out, dt); str_addz(out, ")"); }
                xfree(dt);
                str_addch(out, '\n');
                un = reg_str(root, full, L"UninstallString");
                if (un && *un) { str_addline(out, "    удаление: %s", un); }
                xfree(un);
                (void)where;
            }
            xfree(dn);
        }
        RegCloseKey(sub2);
        if (limit > 0 && *count >= limit) break;
    }
    RegCloseKey(k);
}

static void b_installed_apps(Str *out, int limit)
{
    int count = 0;
    if (limit <= 0) limit = 200;
    str_addline(out, "=== Установленные программы ===");
    apps_from_key(out, HKEY_LOCAL_MACHINE,
                  L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", "HKLM", &count, limit);
    apps_from_key(out, HKEY_LOCAL_MACHINE,
                  L"SOFTWARE\\Wow6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", "HKLM64",
                  &count, limit);
    apps_from_key(out, HKEY_CURRENT_USER,
                  L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", "HKCU", &count, limit);
    str_addline(out, "Всего показано: %d (лимит %d)", count, limit);
}

/* ================= журнал событий ================= */

static HMODULE ev_source_module(const wchar_t *logname, const wchar_t *source)
{
    wchar_t sub[512];
    char *mf;
    wchar_t *wmf;
    wchar_t expanded[1024];

    _snwprintf(sub, 511, L"SYSTEM\\CurrentControlSet\\Services\\EventLog\\%s\\%s", logname, source);
    sub[511] = 0;
    mf = reg_str(HKEY_LOCAL_MACHINE, sub, L"EventMessageFile");
    if (!mf) return NULL;
    wmf = u8_to_w(mf);
    xfree(mf);
    if (!wmf) return NULL;
    expanded[0] = 0;
    ExpandEnvironmentStringsW(wmf, expanded, 1023);
    xfree(wmf);
    if (!expanded[0]) return NULL;
    return LoadLibraryExW(expanded, NULL, LOAD_LIBRARY_AS_DATAFILE | DONT_RESOLVE_DLL_REFERENCES);
}

static const char *ev_type_name(WORD t)
{
    switch (t) {
        case EVENTLOG_ERROR_TYPE:        return "Ошибка";
        case EVENTLOG_WARNING_TYPE:      return "Предупреждение";
        case EVENTLOG_INFORMATION_TYPE:  return "Информация";
        case EVENTLOG_AUDIT_SUCCESS:     return "Аудит: успех";
        case EVENTLOG_AUDIT_FAILURE:     return "Аудит: отказ";
        default:                         return "Событие";
    }
}

static void b_eventlog(Str *out, const char *logname, int count, const char *level, ToolCtx *ctx)
{
    HANDLE h;
    BYTE *buf;
    DWORD read = 0, need = 0;
    int shown = 0;
    wchar_t *wlog;
    wchar_t last_source[256] = L"";
    HMODULE last_mod = NULL;
    int want_err = 0, want_warn = 0, want_info = 0;

    if (!logname || !*logname) logname = "system";
    if (count <= 0) count = 20;
    if (count > 500) count = 500;
    if (!level || !*level) level = "all";

    if (str_ieq(level, "error")) want_err = 1;
    else if (str_ieq(level, "warning")) want_warn = 1;
    else if (str_ieq(level, "info")) want_info = 1;
    else { want_err = want_warn = want_info = 1; }

    str_addline(out, "=== Журнал событий «%s» (уровень: %s, последние %d) ===", logname, level, count);

    wlog = u8_to_w(logname);
    if (!wlog) { str_addline(out, "Некорректное имя журнала."); return; }
    h = OpenEventLogW(NULL, wlog);
    if (!h) {
        str_addline(out, "Не удалось открыть журнал (код %lu).", (unsigned long)GetLastError());
        xfree(wlog);
        return;
    }

    {
        DWORD cap = 65536;
        buf = (BYTE *)xmalloc(cap);
    while (shown < count && !ctx_stopped(ctx)) {
        DWORD i = 0;
        if (!ReadEventLogW(h, EVENTLOG_BACKWARDS_READ | EVENTLOG_SEQUENTIAL_READ, 0,
                           buf, cap, &read, &need)) {
            DWORD e = GetLastError();
            if (e == ERROR_INSUFFICIENT_BUFFER && need > cap && need < 4 * 1024 * 1024) {
                xfree(buf);
                buf = (BYTE *)xmalloc(need);
                cap = need;
                continue;
            }
            break;   /* ERROR_EVENTLOG_FILE_CHANGED / конец журнала */
        }
        if (read == 0) break;

        while (i < read && shown < count) {
            EVENTLOGRECORD *r = (EVENTLOGRECORD *)(buf + i);
            const wchar_t *src = (const wchar_t *)((BYTE *)r + sizeof(EVENTLOGRECORD));
            int take = 0;

            if (r->Length == 0) break;
            i += r->Length;

            switch (r->EventType) {
                case EVENTLOG_ERROR_TYPE:       take = want_err; break;
                case EVENTLOG_WARNING_TYPE:     take = want_warn; break;
                case EVENTLOG_INFORMATION_TYPE:
                case EVENTLOG_AUDIT_SUCCESS:
                case EVENTLOG_AUDIT_FAILURE:    take = want_info; break;
                default:                        take = 0; break;
            }
            if (!take) continue;

            shown++;
            {
                time_t tt = (time_t)r->TimeGenerated;
                struct tm *lt = localtime(&tt);
                if (lt)
                    str_addf(out, "[%02d.%02d.%04d %02d:%02d:%02d] ", lt->tm_mday, lt->tm_mon + 1,
                             lt->tm_year + 1900, lt->tm_hour, lt->tm_min, lt->tm_sec);
                else
                    str_addz(out, "[время неизвестно] ");
            }
            str_addz(out, ev_type_name(r->EventType));
            str_addz(out, "  ");
            sw(out, src);
            str_addf(out, "  (ID %lu)\n", (unsigned long)(r->EventID & 0xFFFF));

            /* текст сообщения */
            {
                wchar_t msg[2048];
                HMODULE mod = NULL;
                int have = 0;
                if (_wcsicmp(last_source, src) != 0) {
                    if (last_mod) { FreeLibrary(last_mod); last_mod = NULL; }
                    last_mod = ev_source_module(wlog, src);
                    wcsncpy(last_source, src, 255);
                    last_source[255] = 0;
                }
                mod = last_mod;
                if (mod) {
                    msg[0] = 0;
                    /* сначала пробуем подставить строки вставки (%1, %2, ...) */
                    if (r->NumStrings > 0 && r->StringOffset > 0) {
                        const wchar_t *ins = (const wchar_t *)((BYTE *)r + r->StringOffset);
                        const wchar_t *p = ins;
                        wchar_t *argv[32];
                        DWORD k;
                        DWORD cnt = r->NumStrings > 32 ? 32 : r->NumStrings;
                        for (k = 0; k < cnt; k++) {
                            argv[k] = (wchar_t *)p;
                            p += wcslen(p) + 1;
                        }
                        if (FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_ARGUMENT_ARRAY,
                                           mod, r->EventID, 0, msg, 2047, (va_list *)argv) > 0 && msg[0])
                            have = 1;
                    }
                    if (!have) {
                        msg[0] = 0;
                        if (FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS,
                                           mod, r->EventID, 0, msg, 2047, NULL) > 0 && msg[0])
                            have = 1;
                    }
                }
                if (!have) {
                    /* последняя попытка — системная таблица сообщений */
                    msg[0] = 0;
                    if (FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                       NULL, r->EventID, 0, msg, 2047, NULL) > 0 && msg[0])
                        have = 1;
                }
                if (have) {
                    Str t;
                    char *u;
                    str_init(&t);
                    sw(&t, msg);
                    str_trim(&t);
                    u = t.data ? t.data : (char *)"";
                    str_addline(out, "    %s", u);
                    str_free(&t);
                } else {
                    str_addline(out, "    (текст сообщения недоступен)");
                }
            }
        }
    }
    }

    if (last_mod) FreeLibrary(last_mod);
    xfree(buf);
    CloseEventLog(h);
    xfree(wlog);
    str_addline(out, "Показано событий: %d", shown);
}

/* ================= диски + SMART ================= */

static void b_diskcheck(Str *out, const char *drive, volatile LONG *stop)
{
    wchar_t buf[1024];
    DWORD n;
    const wchar_t *p;
    int shown = 0;
    wchar_t *wdrv = NULL;

    str_addline(out, "=== Проверка дисков ===");
    n = GetLogicalDriveStringsW((DWORD)(sizeof(buf) / sizeof(buf[0])) - 1, buf);
    if (n == 0) { str_addline(out, "Не удалось получить список дисков."); return; }

    if (drive && *drive) wdrv = u8_to_w(drive);

    p = buf;
    while (*p) {
        wchar_t letter[8];
        UINT type = GetDriveTypeW(p);
        int skip = 0;

        wcsncpy(letter, p, 3);
        letter[3] = 0;
        if (wdrv && _wcsicmp(letter, wdrv) != 0) skip = 1;
        if (!wdrv && type != DRIVE_FIXED && type != DRIVE_REMOVABLE) skip = 1;
        if (!skip && type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_CDROM) skip = 1;

        if (!skip) {
            wchar_t label[256] = L"", fs[64] = L"";
            DWORD serial = 0, maxcomp = 0, flags = 0;
            ULARGE_INTEGER avail, total, freeb;
            shown++;
            str_addz(out, "• ");
            sw(out, letter);
            if (label[0] || GetVolumeInformationW(p, label, 255, &serial, &maxcomp, &flags, fs, 63)) {
                if (label[0]) { str_addz(out, " «"); sw(out, label); str_addz(out, "»"); }
                if (fs[0]) { str_addz(out, "  ФС: "); sw(out, fs); }
            }
            str_addch(out, '\n');
            avail.QuadPart = total.QuadPart = freeb.QuadPart = 0;
            if (GetDiskFreeSpaceExW(p, &avail, &total, &freeb) && total.QuadPart > 0) {
                double pct = 100.0 - (double)freeb.QuadPart * 100.0 / (double)total.QuadPart;
                str_addz(out, "    объём ");
                add_bytes(out, total.QuadPart);
                str_addz(out, ", свободно ");
                add_bytes(out, freeb.QuadPart);
                str_addf(out, ", заполнено %.1f%%\n", pct);
                if (pct >= 90.0) str_addline(out, "    Внимание: на диске мало свободного места.");
                else if (pct >= 80.0) str_addline(out, "    Примечание: свободное место заканчивается.");
            } else {
                str_addline(out, "    Размер и свободное место недоступны (диск не готов).");
            }
        }
        p += wcslen(p) + 1;
    }
    xfree(wdrv);
    if (!shown) str_addline(out, "Подходящих дисков не найдено.");

    str_addline(out, "SMART (через wmic, ошибки не критичны):");
    {
        char *res = tools_run_cmd("wmic diskdrive get Model,Status,Size /value", 60000, NULL, stop);
        if (res) { str_addz(out, res); xfree(res); }
        else str_addline(out, "  (SMART недоступен)");
    }
}

/* ================= отчёт о состоянии ================= */

static void b_health_report(Str *out, ToolCtx *ctx)
{
    char *ipc;
    str_addz(out, "Отчёт о состоянии системы\nДата: ");
    add_local_time(out);
    str_addch(out, '\n');
    b_sysinfo(out);
    str_addch(out, '\n');
    b_memory(out);
    str_addch(out, '\n');
    b_devices(out, 1, 100);
    str_addch(out, '\n');
    b_drivers(out, ctx ? ctx->stop_flag : NULL);
    str_addch(out, '\n');
    b_services(out, NULL, 1);
    str_addch(out, '\n');
    b_diskcheck(out, NULL, ctx ? ctx->stop_flag : NULL);
    str_addch(out, '\n');
    b_startup(out);
    str_addch(out, '\n');
    str_addline(out, "=== ipconfig /all ===");
    ipc = tools_run_cmd("ipconfig /all", 60000, NULL, ctx ? ctx->stop_flag : NULL);
    if (ipc) { str_addz(out, ipc); xfree(ipc); }
    else str_addline(out, "(не удалось выполнить ipconfig)");
}

/* ================= длительные операции: прогресс ================= */

typedef struct {
    ToolCtx     *ctx;
    const char  *msg;
    volatile LONG stop;
    HANDLE       thread;
} ProgThread;

static DWORD WINAPI prog_thread_fn(LPVOID p)
{
    ProgThread *pt = (ProgThread *)p;
    int sec = 0;
    while (!pt->stop) {
        Sleep(1000);
        if (pt->stop) break;
        sec++;
        if (sec % 3 == 0) ctx_progress(pt->ctx, "%s (прошло ~%d с)", pt->msg, sec);
        if (ctx_stopped(pt->ctx)) break;
    }
    return 0;
}

static void prog_start(ProgThread *pt, ToolCtx *ctx, const char *msg)
{
    pt->ctx = ctx;
    pt->msg = msg;
    pt->stop = 0;
    pt->thread = CreateThread(NULL, 0, prog_thread_fn, pt, 0, NULL);
}

static void prog_stop(ProgThread *pt)
{
    if (pt->thread) {
        pt->stop = 1;
        WaitForSingleObject(pt->thread, 3000);
        CloseHandle(pt->thread);
        pt->thread = NULL;
    }
}

/* ================= точки восстановления ================= */

/* Layout берём из SDK: у структур есть #pragma pack(1), самодельные копии
 * ломали ABI и портили стек вызова sfc.dll. */
typedef DWORD (WINAPI *A7_SREnumRestorePointsW)(LPCWSTR,
                                                BOOL (CALLBACK *)(PRESTOREPOINTINFOW, PVOID),
                                                PVOID);

static char *t_restore_point(const JVal *args, ToolCtx *ctx)
{
    const char *desc = json_get_str(args, "description", "Точка восстановления Agent7XP");
    HMODULE sfc;
    BOOL (WINAPI *fn)(PRESTOREPOINTINFOW, PSTATEMGRSTATUS);
    RESTOREPOINTINFOW rpi;
    STATEMGRSTATUS sm;
    wchar_t *wdesc;
    Str out;

    str_init(&out);
    if (!need_confirm(ctx, "Создание точки восстановления",
                      "Будет создана точка восстановления системы. Нужны права администратора."))
        return deny_msg();

    sfc = LoadLibraryW(L"sfc.dll");
    fn = sfc ? (BOOL (WINAPI *)(PRESTOREPOINTINFOW, PSTATEMGRSTATUS))
                   (void *)GetProcAddress(sfc, "SRSetRestorePointW") : NULL;
    if (!fn) {
        str_addline(&out, "Библиотека sfc.dll недоступна, пробую через wmic…");
        {
            char cmd[512];
            char *res;
            _snprintf(cmd, sizeof(cmd) - 1,
                      "wmic /Namespace:\\\\root\\default Path SystemRestore Call CreateRestorePoint \"%s\", 100, 7",
                      desc);
            cmd[sizeof(cmd) - 1] = 0;
            res = tools_run_cmd(cmd, 300000, NULL, ctx ? ctx->stop_flag : NULL);
            if (res) { str_addz(&out, res); xfree(res); }
        }
        if (sfc) FreeLibrary(sfc);
        return str_take(&out);
    }

    wdesc = u8_to_w(desc);
    memset(&rpi, 0, sizeof(rpi));
    memset(&sm, 0, sizeof(sm));
    rpi.dwRestorePtType = APPLICATION_INSTALL;
    rpi.dwEventType = BEGIN_SYSTEM_CHANGE;
    rpi.llSequenceNumber = 0;
    if (wdesc) { wcsncpy(rpi.szDescription, wdesc, MAX_DESC_W - 1); rpi.szDescription[MAX_DESC_W - 1] = 0; }
    xfree(wdesc);

    ctx_progress(ctx, "Создаю точку восстановления…");
    if (fn(&rpi, &sm)) {
        str_addline(&out, "Точка восстановления «%s» создана.", desc);
        str_addline(&out, "Номер последовательности: %lld", (long long)sm.llSequenceNumber);
        log_msg("tools_sys: создана точка восстановления");
    } else {
        str_addline(&out, "Не удалось создать точку восстановления (код состояния %lu).",
                    (unsigned long)sm.nStatus);
        str_addline(&out, "Возможные причины: нет прав администратора или восстановление системы отключено.");
        str_addline(&out, "Проверьте: Панель управления → Система → Защита системы.");
    }
    FreeLibrary(sfc);
    return str_take(&out);
}

typedef struct {
    Str *out;
    int  count;
} SrEnumCtx;

static BOOL CALLBACK sr_enum_cb(PRESTOREPOINTINFOW info, PVOID ud)
{
    SrEnumCtx *c = (SrEnumCtx *)ud;
    if (!info) return FALSE;
    c->count++;
    str_addz(c->out, "• ");
    str_addf(c->out, "#%lld  ", (long long)info->llSequenceNumber);
    swline(c->out, info->szDescription);
    if (c->count >= 200) return FALSE;
    return TRUE;
}

static char *t_system_restore_list(const JVal *args, ToolCtx *ctx)
{
    HMODULE sfc;
    A7_SREnumRestorePointsW fn;
    Str out;
    SrEnumCtx c;

    (void)args;
    str_init(&out);
    str_addline(&out, "=== Точки восстановления ===");

    sfc = LoadLibraryW(L"sfc.dll");
    fn = sfc ? A7_PROC(sfc, "SREnumRestorePointsW", A7_SREnumRestorePointsW) : NULL;
    if (!fn) {
        str_addline(&out, "Перечисление точек восстановления недоступно в этой системе (нет sfc.dll).");
        if (sfc) FreeLibrary(sfc);
        return str_take(&out);
    }

    c.out = &out;
    c.count = 0;
    {
        DWORD rc = fn(NULL, sr_enum_cb, &c);
        if (rc != 0 || c.count == 0) {
            if (c.count == 0)
                str_addline(&out, "Точек восстановления нет либо восстановление системы отключено (код %lu).",
                            (unsigned long)rc);
        }
    }
    if (c.count == 0) {
        /* запасной путь — через WMI */
        char *res = tools_run_cmd(
            "wmic /Namespace:\\\\root\\default Path SystemRestore get Description,CreationTime /value",
            120000, NULL, ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, "Данные через WMI:\n"); str_addz(&out, res); xfree(res); }
    }
    str_addline(&out, "Найдено точек: %d", c.count);
    FreeLibrary(sfc);
    (void)ctx;
    return str_take(&out);
}

/* ================= sfc / chkdsk ================= */

static char *t_sfc(const JVal *args, ToolCtx *ctx)
{
    Str out;
    ProgThread pt;
    char *res;
    int code = -1;

    (void)args;
    str_init(&out);
    if (!need_confirm(ctx, "Проверка системных файлов",
                      "Будет запущена sfc /scannow. Операция может занять до 40 минут. "
                      "На Windows XP может потребоваться установочный диск."))
        return deny_msg();

    str_addline(&out, "Запускаю sfc /scannow…");
    if (!os_ver()->win7plus)
        str_addline(&out, "Внимание: на Windows XP может потребоваться установочный диск с системой.");
    ctx_progress(ctx, "Выполняется sfc /scannow…");
    prog_start(&pt, ctx, "Выполняется sfc /scannow");
    res = tools_run_cmd("sfc /scannow", 2400000, &code, ctx ? ctx->stop_flag : NULL);
    prog_stop(&pt);
    if (res) { str_addz(&out, res); xfree(res); }
    else str_addline(&out, "Не удалось запустить sfc.");
    if (code == 0) str_addline(&out, "Проверка завершена: нарушений не обнаружено.");
    log_msg("tools_sys: sfc /scannow завершён, код %d", code);
    return str_take(&out);
}

static char *t_chkdsk(const JVal *args, ToolCtx *ctx)
{
    const char *drive = json_get_str(args, "drive", "C:");
    int fix = json_get_bool(args, "fix", 0);
    Str out;
    ProgThread pt;
    char cmd[256];
    char *res;
    int code = -1;
    char title[256];
    char safe_drive[4];

    str_init(&out);
    if (!drive || !*drive) drive = "C:";
    /* Только буква диска + двоеточие: иначе через drive можно подмешать
     * дополнительные ключи chkdsk (/f, /r) в обход подтверждения fix. */
    if (strlen(drive) != 2 || !((drive[0] >= 'A' && drive[0] <= 'Z') ||
                                (drive[0] >= 'a' && drive[0] <= 'z')) || drive[1] != ':') {
        str_addline(&out, "Некорректный диск «%s». Ожидается буква с двоеточием, например C:.", drive);
        return str_take(&out);
    }
    safe_drive[0] = drive[0];
    safe_drive[1] = ':';
    safe_drive[2] = 0;
    drive = safe_drive;
    _snprintf(title, sizeof(title) - 1, "Проверка диска %s", drive);
    title[sizeof(title) - 1] = 0;
    if (!need_confirm(ctx, title, fix ?
                      "Будет запущена проверка диска с исправлением ошибок (chkdsk /f). "
                      "Для системного диска потребуется перезагрузка компьютера." :
                      "Будет запущена проверка диска только в режиме чтения."))
        return deny_msg();

    if (fix) {
        _snprintf(cmd, sizeof(cmd) - 1, "chkdsk %s /f", drive);
        str_addline(&out, "Внимание: для системного диска проверка с исправлением выполняется после перезагрузки.");
    } else {
        _snprintf(cmd, sizeof(cmd) - 1, "chkdsk %s", drive);
    }
    cmd[sizeof(cmd) - 1] = 0;

    str_addline(&out, "Команда: %s", cmd);
    ctx_progress(ctx, "Выполняется проверка диска…");
    prog_start(&pt, ctx, "Выполняется chkdsk");
    res = tools_run_cmd(cmd, 600000, &code, ctx ? ctx->stop_flag : NULL);
    prog_stop(&pt);
    if (res) { str_addz(&out, res); xfree(res); }
    else str_addline(&out, "Не удалось запустить chkdsk.");
    log_msg("tools_sys: chkdsk %s завершён, код %d", drive, code);
    return str_take(&out);
}

/* ================= очистка временных файлов ================= */

static void clean_dir(const wchar_t *dir, int depth, unsigned __int64 *freed,
                      unsigned long *count, ToolCtx *ctx)
{
    wchar_t mask[MAX_PATH + 8];
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (depth > 10 || ctx_stopped(ctx)) return;
    _snwprintf(mask, MAX_PATH + 7, L"%s\\*", dir);
    mask[MAX_PATH + 7] = 0;
    h = FindFirstFileW(mask, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        wchar_t full[MAX_PATH * 2];
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))
            continue;
        /* Не заходим в reparse points (junction/symlink): иначе очистка TEMP
         * удалит содержимое совершенно другого каталога. */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            continue;
        if (ctx_stopped(ctx)) break;
        _snwprintf(full, MAX_PATH * 2 - 1, L"%s\\%s", dir, fd.cFileName);
        full[MAX_PATH * 2 - 1] = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            clean_dir(full, depth + 1, freed, count, ctx);
            if (RemoveDirectoryW(full)) (*count)++;
        } else {
            unsigned __int64 sz = ((unsigned __int64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            SetFileAttributesW(full, FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(full)) { (*count)++; *freed += sz; }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static char *t_clean_temp(const JVal *args, ToolCtx *ctx)
{
    Str out;
    unsigned __int64 freed = 0;
    unsigned long count = 0;
    wchar_t path[MAX_PATH];

    (void)args;
    str_init(&out);
    if (!need_confirm(ctx, "Очистка временных файлов",
                      "Будет удалено содержимое %TEMP% и %WINDIR%\\Temp. "
                      "Занятые файлы будут пропущены. Отменить удаление нельзя."))
        return deny_msg();

    ctx_progress(ctx, "Очищаю временные папки…");
    if (GetTempPathW(MAX_PATH, path) > 0) {
        str_addz(&out, "Папка: ");
        swline(&out, path);
        clean_dir(path, 0, &freed, &count, ctx);
    }
    if (GetSystemDirectoryW(path, MAX_PATH) > 0) {
        /* %WINDIR%\Temp */
        wchar_t wt[MAX_PATH + 16];
        wchar_t win[MAX_PATH];
        if (GetWindowsDirectoryW(win, MAX_PATH) > 0) {
            _snwprintf(wt, MAX_PATH + 15, L"%s\\Temp", win);
            wt[MAX_PATH + 15] = 0;
            if (dir_exists_w(wt)) {
                str_addz(&out, "Папка: ");
                swline(&out, wt);
                clean_dir(wt, 0, &freed, &count, ctx);
            }
        }
    }
    str_addz(&out, "Удалено объектов: ");
    str_addf(&out, "%lu", count);
    str_addz(&out, ", освобождено ");
    add_bytes(&out, freed);
    str_addch(&out, '\n');
    if (ctx_stopped(ctx)) str_addline(&out, "Операция прервана пользователем.");
    log_msg("tools_sys: clean_temp удалил %lu объектов", count);
    return str_take(&out);
}

/* ================= включение / выключение устройства ================= */

static char *dev_set_state(const JVal *args, ToolCtx *ctx, int enable)
{
    const char *device_id = json_get_str(args, "device_id", NULL);
    HDEVINFO set;
    SP_DEVINFO_DATA di;
    SP_PROPCHANGE_PARAMS pcp;
    wchar_t *wid = NULL;
    Str out;
    char title[256];

    str_init(&out);
    if (!device_id || !*device_id) {
        str_addline(&out, "Не указан параметр device_id.");
        return str_take(&out);
    }
    _snprintf(title, sizeof(title) - 1, "%s устройства", enable ? "Включение" : "Отключение");
    title[sizeof(title) - 1] = 0;
    {
        Str q;
        str_init(&q);
        str_addf(&q, "%s устройство %s. Нужны права администратора.",
                 enable ? "Будет включено" : "Будет отключено", device_id);
        if (!need_confirm(ctx, title, q.data ? q.data : device_id)) { str_free(&q); return deny_msg(); }
        str_free(&q);
    }

    if (!is_admin()) {
        str_addline(&out, "Недостаточно прав: нужны права администратора.");
        return str_take(&out);
    }

    wid = u8_to_w(device_id);
    if (!wid) { str_addline(&out, "Некорректный device_id."); return str_take(&out); }

    set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) {
        str_addline(&out, "Не удалось открыть список устройств (код %lu).", (unsigned long)GetLastError());
        xfree(wid);
        return str_take(&out);
    }
    if (!dev_find_by_id(set, &di, wid)) {
        str_addline(&out, "Устройство с ID «%s» не найдено среди подключённых.", device_id);
        SetupDiDestroyDeviceInfoList(set);
        xfree(wid);
        return str_take(&out);
    }
    xfree(wid);

    memset(&pcp, 0, sizeof(pcp));
    pcp.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    pcp.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    pcp.StateChange = enable ? DICS_ENABLE : DICS_DISABLE;
    pcp.Scope = DICS_FLAG_GLOBAL;
    pcp.HwProfile = 0;

    if (!SetupDiSetClassInstallParamsW(set, &di, (SP_CLASSINSTALL_HEADER *)&pcp, sizeof(pcp))) {
        str_addline(&out, "Не удалось задать параметры установки (код %lu).", (unsigned long)GetLastError());
        SetupDiDestroyDeviceInfoList(set);
        return str_take(&out);
    }

    ctx_progress(ctx, "%s устройство…", enable ? "Включаю" : "Отключаю");
    if (SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &di)) {
        DWORD e = GetLastError();
        str_addline(&out, "Устройство «%s» %s.", device_id, enable ? "включено" : "отключено");
        if (e == DI_NEEDREBOOT) str_addline(&out, "Требуется перезагрузка компьютера.");
        log_msg("tools_sys: устройство %s %s", device_id, enable ? "включено" : "отключено");
    } else {
        DWORD e = GetLastError();
        str_addline(&out, "Не удалось %s устройство (код %lu).",
                    enable ? "включить" : "отключить", (unsigned long)e);
        if (e == ERROR_ACCESS_DENIED) str_addline(&out, "Недостаточно прав.");
        else if (e == ERROR_NO_SUCH_DEVINST) str_addline(&out, "Устройство не найдено.");
        else if (e == ERROR_DEVINFO_NOT_REGISTERED) str_addline(&out, "Устройство не зарегистрировано.");
        str_addline(&out, "Возможно, устройство не поддерживает включение/отключение.");
    }
    SetupDiDestroyDeviceInfoList(set);
    return str_take(&out);
}

/* ================= установка драйвера ================= */

typedef BOOL (WINAPI *A7_UpdateDriverForPnP)(HWND, LPCWSTR, LPCWSTR, DWORD, PBOOL);

static char *t_install_driver(const JVal *args, ToolCtx *ctx)
{
    const char *path = json_get_str(args, "path", NULL);
    const char *device_id = json_get_str(args, "device_id", NULL);
    wchar_t *wpath = NULL;
    Str out;
    wchar_t dest[MAX_PATH * 2];
    DWORD need = 0;

    str_init(&out);
    {
        Str q;
        str_init(&q);
        str_addz(&q, "Будет установлен драйвер из файла ");
        str_addz(&q, (path && *path) ? path : "(путь не указан)");
        if (device_id && *device_id) { str_addz(&q, " для устройства "); str_addz(&q, device_id); }
        if (!need_confirm(ctx, "Установка драйвера", q.data ? q.data : "")) { str_free(&q); return deny_msg(); }
        str_free(&q);
    }

    if (!path || !*path) { str_addline(&out, "Не указан параметр path (путь к .inf)."); return str_take(&out); }
    wpath = u8_to_w(path);
    if (!wpath) { str_addline(&out, "Некорректный путь."); return str_take(&out); }

    if (!file_exists_w(wpath)) {
        str_addline(&out, "Файл «%s» не найден.", path);
        xfree(wpath);
        return str_take(&out);
    }
    if (!str_ends_with_i(path, ".inf")) {
        str_addline(&out, "Файл «%s» не является INF-файлом (нужно расширение .inf).", path);
        xfree(wpath);
        return str_take(&out);
    }
    if (!is_admin()) {
        str_addline(&out, "Недостаточно прав: для установки драйвера нужны права администратора.");
        xfree(wpath);
        return str_take(&out);
    }

    ctx_progress(ctx, "Копирую INF в хранилище драйверов…");
    dest[0] = 0;
    if (SetupCopyOEMInfW(wpath, NULL, SPOST_PATH, 0, dest, (DWORD)(sizeof(dest) / sizeof(dest[0])), &need, NULL)) {
        str_addz(&out, "INF добавлен в хранилище драйверов: ");
        swline(&out, dest);
    } else {
        DWORD e = GetLastError();
        str_addline(&out, "Не удалось добавить INF в хранилище драйверов (код %lu).", (unsigned long)e);
        if (e == ERROR_ACCESS_DENIED) str_addline(&out, "Недостаточно прав.");
        else if (e == ERROR_FILE_NOT_FOUND) str_addline(&out, "Файл не найден или INF повреждён.");
    }

    if (device_id && *device_id) {
        HMODULE nd = LoadLibraryW(L"newdev.dll");
        A7_UpdateDriverForPnP fn = nd ? A7_PROC(nd, "UpdateDriverForPlugAndPlayDevicesW", A7_UpdateDriverForPnP) : NULL;
        if (!fn) {
            str_addline(&out, "Библиотека newdev.dll недоступна — установка для конкретного устройства невозможна.");
        } else {
            wchar_t *whw = u8_to_w(device_id);
            BOOL reboot = FALSE;
            ctx_progress(ctx, "Устанавливаю драйвер для устройства…");
            if (whw && fn(NULL, whw, wpath, 0x00000001 /* INSTALLFLAG_FORCE */, &reboot)) {
                str_addline(&out, "Драйвер для устройства «%s» установлен.", device_id);
                if (reboot) str_addline(&out, "Требуется перезагрузка компьютера.");
                log_msg("tools_sys: установлен драйвер для %s", device_id);
            } else {
                str_addline(&out, "Не удалось установить драйвер для устройства «%s» (код %lu).",
                            device_id, (unsigned long)GetLastError());
                str_addline(&out, "Проверьте, что Hardware ID устройства совпадает с INF-файлом.");
            }
            xfree(whw);
        }
        if (nd) FreeLibrary(nd);
    } else {
        char cmd[1024];
        char *res;
        int code = -1;
        if (os_ver()->win7plus)
            _snprintf(cmd, sizeof(cmd) - 1, "pnputil -i -a \"%s\"", path);
        else
            _snprintf(cmd, sizeof(cmd) - 1,
                      "rundll32.exe setupapi,InstallHinfSection DefaultInstall 132 \"%s\"", path);
        cmd[sizeof(cmd) - 1] = 0;
        str_addline(&out, "Устанавливаю драйвер: %s", cmd);
        ctx_progress(ctx, "Устанавливаю драйвер…");
        res = tools_run_cmd(cmd, 300000, &code, ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, res); xfree(res); }
        if (code == 0) str_addline(&out, "Установка завершена успешно.");
        else str_addline(&out, "Установка завершилась с кодом %d. Возможно, потребуется указать device_id.", code);
        log_msg("tools_sys: install_driver, код %d", code);
    }

    xfree(wpath);
    return str_take(&out);
}

/* ================= поиск INF ================= */

typedef struct {
    Str  *out;
    int   found;
    int   limit;
    int   depth;
} InfScan;

static void scan_inf_dir(InfScan *sc, const wchar_t *dir, ToolCtx *ctx)
{
    wchar_t mask[MAX_PATH + 8];
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (sc->found >= sc->limit || sc->depth > 8 || ctx_stopped(ctx)) return;
    _snwprintf(mask, MAX_PATH + 7, L"%s\\*", dir);
    mask[MAX_PATH + 7] = 0;
    h = FindFirstFileW(mask, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        wchar_t full[MAX_PATH * 2];
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))
            continue;
        if (sc->found >= sc->limit) break;
        _snwprintf(full, MAX_PATH * 2 - 1, L"%s\\%s", dir, fd.cFileName);
        full[MAX_PATH * 2 - 1] = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            sc->depth++;
            scan_inf_dir(sc, full, ctx);
            sc->depth--;
        } else {
            wchar_t *dot = wcsrchr(fd.cFileName, L'.');
            if (dot && _wcsicmp(dot, L".inf") == 0) {
                unsigned __int64 sz = ((unsigned __int64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                FILETIME ft;
                SYSTEMTIME st;
                sc->found++;
                sw(sc->out, full);
                str_addz(sc->out, "  (");
                add_bytes(sc->out, sz);
                ft = fd.ftLastWriteTime;
                if (FileTimeToSystemTime(&ft, &st))
                    str_addf(sc->out, ", %02u.%02u.%04u", (unsigned)st.wDay, (unsigned)st.wMonth,
                             (unsigned)st.wYear);
                str_addline(sc->out, ")");
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static char *t_scan_drivers(const JVal *args, ToolCtx *ctx)
{
    const char *path = json_get_str(args, "path", NULL);
    int limit = json_get_int(args, "limit", 200);
    Str out;
    InfScan sc;
    wchar_t *wpath;

    str_init(&out);
    str_addline(&out, "=== Поиск INF-файлов ===");
    if (!path || !*path) { str_addline(&out, "Не указан параметр path."); return str_take(&out); }
    if (limit <= 0) limit = 200;
    if (limit > 2000) limit = 2000;

    wpath = u8_to_w(path);
    if (!wpath) { str_addline(&out, "Некорректный путь."); return str_take(&out); }
    if (!dir_exists_w(wpath)) {
        str_addline(&out, "Папка «%s» не найдена.", path);
        xfree(wpath);
        return str_take(&out);
    }

    sc.out = &out;
    sc.found = 0;
    sc.limit = limit;
    sc.depth = 0;
    scan_inf_dir(&sc, wpath, ctx);
    xfree(wpath);

    str_addline(&out, "Найдено INF-файлов: %d (лимит %d)", sc.found, limit);
    if (sc.found >= limit) str_addline(&out, "Достигнут лимит, показаны не все файлы.");
    return str_take(&out);
}

/* ================= резервная копия драйверов ================= */

static char *t_backup_drivers(const JVal *args, ToolCtx *ctx)
{
    const char *path = json_get_str(args, "path", NULL);
    wchar_t *wpath = NULL;
    Str out;
    ProgThread pt;
    char cmd[1024];
    char *res;
    int code = -1;
    char *upath = NULL;

    str_init(&out);
    if (!need_confirm(ctx, "Резервная копия драйверов",
                      "Все установленные драйверы будут экспортированы в папку. "
                      "Операция может занять несколько минут."))
        return deny_msg();

    if (path && *path) {
        wpath = u8_to_w(path);
    } else {
        wchar_t *dir = exe_dir_w();
        if (dir) {
            wpath = path_join_w(dir, L"drivers_backup");
            xfree(dir);
        }
    }
    if (!wpath) { str_addline(&out, "Не удалось определить папку для резервной копии."); return str_take(&out); }

    if (!mkdirs_w(wpath)) {
        str_addline(&out, "Не удалось создать папку для резервной копии.");
        xfree(wpath);
        return str_take(&out);
    }
    upath = w_to_u8(wpath);
    xfree(wpath);
    if (!upath) { str_addline(&out, "Не удалось преобразовать путь."); return str_take(&out); }

    str_addline(&out, "Папка назначения: %s", upath);

    if (!os_ver()->win7plus) {
        str_addline(&out, "Экспорт драйверов поддерживается начиная с Windows 7 (dism /export-driver).");
        str_addline(&out, "На этой системе резервная копия драйверов недоступна.");
        xfree(upath);
        return str_take(&out);
    }

    ctx_progress(ctx, "Экспортирую драйверы через dism…");
    _snprintf(cmd, sizeof(cmd) - 1, "dism /online /export-driver /destination:\"%s\"", upath);
    cmd[sizeof(cmd) - 1] = 0;
    prog_start(&pt, ctx, "Экспорт драйверов");
    res = tools_run_cmd(cmd, 1800000, &code, ctx ? ctx->stop_flag : NULL);
    prog_stop(&pt);
    if (res) { str_addz(&out, res); xfree(res); }

    if (code != 0) {
        str_addline(&out, "dism не справился, пробую pnputil…");
        _snprintf(cmd, sizeof(cmd) - 1, "pnputil /export-driver * \"%s\"", upath);
        cmd[sizeof(cmd) - 1] = 0;
        ctx_progress(ctx, "Экспортирую драйверы через pnputil…");
        prog_start(&pt, ctx, "Экспорт драйверов");
        res = tools_run_cmd(cmd, 1800000, &code, ctx ? ctx->stop_flag : NULL);
        prog_stop(&pt);
        if (res) { str_addz(&out, res); xfree(res); }
        if (code != 0) {
            str_addline(&out, "Экспорт драйверов не поддерживается в этой системе или завершился ошибкой.");
            xfree(upath);
            return str_take(&out);
        }
    }

    str_addline(&out, "Резервная копия драйверов сохранена в «%s».", upath);
    log_msg("tools_sys: резервная копия драйверов сохранена");
    xfree(upath);
    return str_take(&out);
}

/* ================= синхронизация времени ================= */

static char *t_sync_time(const JVal *args, ToolCtx *ctx)
{
    Str out;
    char *res;
    int code = -1;

    (void)args;
    str_init(&out);
    if (!need_confirm(ctx, "Синхронизация времени",
                      "Системное время будет синхронизировано с сервером точного времени."))
        return deny_msg();

    str_addz(&out, "Время до синхронизации: ");
    add_local_time(&out);
    str_addch(&out, '\n');

    if (!is_admin()) {
        str_addline(&out, "Недостаточно прав: нужны права администратора.");
        return str_take(&out);
    }

    if (os_ver()->win7plus) {
        ctx_progress(ctx, "Синхронизирую время (w32tm)…");
        res = tools_run_cmd("w32tm /resync", 120000, &code, ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, res); xfree(res); }
        if (code != 0) {
            str_addline(&out, "w32tm /resync завершился с кодом %d. Возможно, служба времени не запущена.", code);
        }
    } else {
        ctx_progress(ctx, "Настраиваю сервер времени (net time)…");
        res = tools_run_cmd("net time /setsntp:time.windows.com", 120000, &code,
                            ctx ? ctx->stop_flag : NULL);
        if (res) { str_addz(&out, res); xfree(res); }
        /* перезапуск службы времени */
        {
            SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
            if (scm) {
                SC_HANDLE h = OpenServiceW(scm, L"W32Time", SERVICE_STOP | SERVICE_START | SERVICE_QUERY_STATUS);
                if (h) {
                    SERVICE_STATUS st;
                    memset(&st, 0, sizeof(st));
                    ControlService(h, SERVICE_CONTROL_STOP, &st);
                    svc_wait_state(h, SERVICE_STOPPED, 15000, ctx);
                    if (StartServiceW(h, 0, NULL)) {
                        svc_wait_state(h, SERVICE_RUNNING, 15000, ctx);
                        str_addline(&out, "Служба времени перезапущена.");
                    } else {
                        str_addline(&out, "Не удалось запустить службу времени (код %lu).",
                                    (unsigned long)GetLastError());
                    }
                    CloseServiceHandle(h);
                } else {
                    str_addline(&out, "Служба W32Time не найдена.");
                }
                CloseServiceHandle(scm);
            }
        }
    }

    str_addz(&out, "Время после синхронизации: ");
    add_local_time(&out);
    str_addch(&out, '\n');
    log_msg("tools_sys: sync_time выполнен");
    return str_take(&out);
}

/* ================= обёртки run ================= */

/* Не опрашиваем сетевые диски, CD и съёмные носители на неисправном ПК. */
static char *t_quick_check(const JVal *args, ToolCtx *ctx)
{
    Str s;
    MEMORYSTATUSEX ms = {0};
    ULARGE_INTEGER avail, total;
    wchar_t win[MAX_PATH];
    UINT n;
    str_init(&s);
    str_addline(&s, "%s. Права администратора: %s.", os_ver()->name, is_admin() ? "есть" : "нет");
    b_cpu(&s);
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        str_addz(&s, "ОЗУ: доступно ");
        add_bytes(&s, ms.ullAvailPhys);
        str_addz(&s, " из ");
        add_bytes(&s, ms.ullTotalPhys);
        str_addline(&s, " (занято %lu%%).", (unsigned long)ms.dwMemoryLoad);
        if (ms.dwMemoryLoad >= 90)
            str_addline(&s, "Мало памяти. Сохраните работу и закройте ненужные программы.");
    } else str_addline(&s, "Не удалось проверить ОЗУ.");
    if (ctx_stopped(ctx)) return str_take(&s);
    n = GetWindowsDirectoryW(win, MAX_PATH);
    str_addz(&s, "Системный диск: ");
    if (n >= 3 && n < MAX_PATH && win[1] == L':' && win[2] == L'\\' &&
        GetDiskFreeSpaceExW(win, &avail, &total, NULL)) {
        str_addf(&s, "%c: доступно ", (int)win[0]);
        add_bytes(&s, avail.QuadPart);
        str_addz(&s, " из ");
        add_bytes(&s, total.QuadPart);
        str_addch(&s, '\n');
        if (avail.QuadPart < 512ULL * 1024 * 1024 ||
            (avail.QuadPart < total.QuadPart / 20 && avail.QuadPart < 5ULL * 1024 * 1024 * 1024))
            str_addline(&s, "Мало места для временных файлов и обновлений Windows.");
    } else str_addline(&s, "не удалось определить свободное место.");
    if (!ctx_stopped(ctx)) b_devices(&s, 1, 10);
    return str_take(&s);
}

static char *t_sysinfo(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)args; (void)ctx;
    str_init(&s); b_sysinfo(&s); return str_take(&s);
}

static char *t_profile(const JVal *args, ToolCtx *ctx)
{
    Str s;
    (void)args; (void)ctx;
    str_init(&s);
    b_sysinfo(&s);
    str_addch(&s, '\n');
    str_addline(&s, "=== Оборудование ===");
    {
        static const wchar_t *k = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
        add_reg_line(&s, "Производитель системы: ", HKEY_LOCAL_MACHINE, k, L"SystemManufacturer");
        add_reg_line(&s, "Модель системы: ", HKEY_LOCAL_MACHINE, k, L"SystemProductName");
        add_reg_line(&s, "Материнская плата: ", HKEY_LOCAL_MACHINE, k, L"BaseBoardManufacturer");
        add_reg_line(&s, "Модель платы: ", HKEY_LOCAL_MACHINE, k, L"BaseBoardProduct");
        add_reg_line(&s, "Версия платы: ", HKEY_LOCAL_MACHINE, k, L"BaseBoardVersion");
        add_reg_line(&s, "BIOS: ", HKEY_LOCAL_MACHINE, k, L"BIOSVendor");
        add_reg_line(&s, "Версия BIOS: ", HKEY_LOCAL_MACHINE, k, L"BIOSVersion");
        add_reg_line(&s, "Дата BIOS: ", HKEY_LOCAL_MACHINE, k, L"BIOSReleaseDate");
    }

    /* видео и звук — по классу устройства */
    {
        HDEVINFO set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
        if (set != INVALID_HANDLE_VALUE) {
            SP_DEVINFO_DATA di;
            DWORD idx = 0;
            int nv = 0, ns = 0;
            str_addline(&s, "Видеоадаптеры:");
            memset(&di, 0, sizeof(di));
            di.cbSize = sizeof(di);
            while (SetupDiEnumDeviceInfo(set, idx, &di)) {
                char *cls = dev_prop(set, &di, SPDRP_CLASS);
                char *desc = dev_prop(set, &di, SPDRP_DEVICEDESC);
                idx++;
                if (cls && desc) {
                    if (str_ieq(cls, "Display")) {
                        char *inst = dev_instance_id(set, &di);
                        nv++;
                        str_addz(&s, "  • ");
                        str_addz(&s, desc);
                        if (inst) { str_addline(&s, "    ID: %s", inst); xfree(inst); }
                    } else if (str_ieq(cls, "MEDIA") || str_ieq(cls, "AudioEndpoint")) {
                        if (ns == 0) str_addline(&s, "Звуковые устройства:");
                        ns++;
                        str_addz(&s, "  • ");
                        str_addline(&s, "%s", desc);
                    }
                }
                xfree(cls); xfree(desc);
            }
            if (!nv) str_addline(&s, "  (видеоадаптеры не найдены)");
            if (!ns) str_addline(&s, "Звуковые устройства: не найдены");
            SetupDiDestroyDeviceInfoList(set);
        }
    }

    /* сетевые адаптеры */
    str_addline(&s, "Сетевые адаптеры:");
    {
        ULONG size = 0;
        if (GetAdaptersInfo(NULL, &size) == ERROR_BUFFER_OVERFLOW && size > 0) {
            IP_ADAPTER_INFO *ai = (IP_ADAPTER_INFO *)xmalloc(size);
            if (GetAdaptersInfo(ai, &size) == NO_ERROR) {
                IP_ADAPTER_INFO *p = ai;
                while (p) {
                    str_addz(&s, "  • ");
                    str_addz(&s, p->Description[0] ? p->Description : "(без описания)");
                    str_addline(&s, "    IP: %s, маска: %s", p->IpAddressList.IpAddress.String,
                                p->IpAddressList.IpMask.String);
                    if (p->GatewayList.IpAddress.String[0])
                        str_addline(&s, "    Шлюз: %s", p->GatewayList.IpAddress.String);
                    if (p->AddressLength == 6)
                        str_addline(&s, "    MAC: %02X-%02X-%02X-%02X-%02X-%02X",
                                    p->Address[0], p->Address[1], p->Address[2],
                                    p->Address[3], p->Address[4], p->Address[5]);
                    p = p->Next;
                }
            } else {
                str_addline(&s, "  (не удалось получить список адаптеров)");
            }
            xfree(ai);
        } else {
            str_addline(&s, "  (не удалось получить список адаптеров)");
        }
    }
    return str_take(&s);
}

static char *t_memory(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)args; (void)ctx;
    str_init(&s); b_memory(&s); return str_take(&s);
}

static char *t_devices(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)args; (void)ctx;
    str_init(&s); b_devices(&s, 1, 200); return str_take(&s);
}

static char *t_devices_all(const JVal *args, ToolCtx *ctx)
{
    Str s;
    int limit = json_get_int(args, "limit", 200);
    (void)ctx;
    str_init(&s);
    b_devices(&s, 0, limit > 0 ? limit : 200);
    return str_take(&s);
}

static char *t_drivers(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)args;
    str_init(&s); b_drivers(&s, ctx ? ctx->stop_flag : NULL); return str_take(&s);
}

static char *t_driver_detail(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)ctx;
    str_init(&s);
    b_driver_detail(&s, json_get_str(args, "device_id", NULL));
    return str_take(&s);
}

static char *t_services(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)ctx;
    str_init(&s);
    b_services(&s, json_get_str(args, "filter", NULL), 1);
    return str_take(&s);
}

static char *t_service_detail(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)ctx;
    str_init(&s);
    b_service_detail(&s, json_get_str(args, "name", NULL));
    return str_take(&s);
}

static char *t_start_service(const JVal *args, ToolCtx *ctx)    { return svc_control(args, ctx, 0); }
static char *t_stop_service(const JVal *args, ToolCtx *ctx)     { return svc_control(args, ctx, 1); }
static char *t_restart_service(const JVal *args, ToolCtx *ctx)  { return svc_control(args, ctx, 2); }
static char *t_set_service_startup(const JVal *args, ToolCtx *ctx) { return svc_control(args, ctx, 3); }

static char *t_startup(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)args; (void)ctx;
    str_init(&s); b_startup(&s); return str_take(&s);
}

static char *t_processes(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)ctx;
    str_init(&s);
    b_processes(&s, json_get_int(args, "top", 40));
    return str_take(&s);
}

static char *t_kill(const JVal *args, ToolCtx *ctx)
{
    int pid = json_get_int(args, "pid", 0);
    const char *name = json_get_str(args, "name", NULL);
    Str out;
    DWORD target = 0;
    int killed = 0;

    str_init(&out);
    if (pid <= 0 && (!name || !*name)) {
        str_addline(&out, "Укажите pid или name процесса.");
        return str_take(&out);
    }
    {
        Str q;
        str_init(&q);
        if (pid > 0) str_addf(&q, "Будет принудительно завершён процесс с PID %d.", pid);
        else { str_addz(&q, "Будет принудительно завершён процесс «"); str_addz(&q, name); str_addz(&q, "»."); }
        if (!need_confirm(ctx, "Завершение процесса", q.data ? q.data : "")) { str_free(&q); return deny_msg(); }
        str_free(&q);
    }

    if (pid > 0) {
        target = (DWORD)pid;
    } else {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W pe;
        wchar_t *wn = u8_to_w(name);
        if (snap != INVALID_HANDLE_VALUE && wn) {
            memset(&pe, 0, sizeof(pe));
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (_wcsicmp(pe.szExeFile, wn) == 0) { target = pe.th32ProcessID; break; }
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
        xfree(wn);
        if (!target) {
            str_addline(&out, "Процесс «%s» не найден.", name);
            return str_take(&out);
        }
    }

    if (target == GetCurrentProcessId()) {
        str_addline(&out, "Нельзя завершить сам агент.");
        return str_take(&out);
    }

    {
        HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION, FALSE, target);
        if (!h) {
            DWORD e = GetLastError();
            str_addline(&out, "Не удалось открыть процесс %lu (код %lu).", (unsigned long)target, (unsigned long)e);
            if (e == ERROR_ACCESS_DENIED) str_addline(&out, "Недостаточно прав для завершения этого процесса.");
            return str_take(&out);
        }
        if (TerminateProcess(h, 1)) {
            killed = 1;
            str_addline(&out, "Процесс %lu завершён.", (unsigned long)target);
            log_msg("tools_sys: завершён процесс %lu", (unsigned long)target);
        } else {
            str_addline(&out, "Не удалось завершить процесс %lu (код %lu).",
                        (unsigned long)target, (unsigned long)GetLastError());
        }
        CloseHandle(h);
    }
    (void)killed;
    return str_take(&out);
}

static char *t_installed_apps(const JVal *args, ToolCtx *ctx)
{
    Str s; (void)ctx;
    str_init(&s);
    b_installed_apps(&s, json_get_int(args, "limit", 200));
    return str_take(&s);
}

static char *t_eventlog(const JVal *args, ToolCtx *ctx)
{
    Str s;
    str_init(&s);
    b_eventlog(&s, json_get_str(args, "log", "system"), json_get_int(args, "count", 20),
               json_get_str(args, "level", "all"), ctx);
    return str_take(&s);
}

static char *t_diskcheck(const JVal *args, ToolCtx *ctx)
{
    Str s;
    str_init(&s);
    b_diskcheck(&s, json_get_str(args, "drive", NULL), ctx ? ctx->stop_flag : NULL);
    return str_take(&s);
}

static char *t_health_report(const JVal *args, ToolCtx *ctx)
{
    Str rep, out;
    wchar_t *path = NULL;
    wchar_t *dir;

    (void)args;
    str_init(&rep);
    str_init(&out);

    if (!need_confirm(ctx, "Отчёт о состоянии системы",
                      "Будет собран полный отчёт о системе и сохранён в файл health_report.txt "
                      "рядом с программой."))
        return deny_msg();

    ctx_progress(ctx, "Собираю сведения о системе…");
    b_health_report(&rep, ctx);
    if (ctx_stopped(ctx)) {
        str_addline(&out, "Сбор отчёта прерван пользователем.");
        str_free(&rep);
        return str_take(&out);
    }

    dir = exe_dir_w();
    if (dir) {
        path = path_join_w(dir, L"health_report.txt");
        xfree(dir);
    }
    if (!path || !file_write_w(path, rep.data ? rep.data : "", rep.len, 0)) {
        wchar_t tmp[MAX_PATH];
        if (path) { xfree(path); path = NULL; }
        if (GetTempPathW(MAX_PATH, tmp) > 0) {
            wchar_t full[MAX_PATH + 32];
            size_t n;
            _snwprintf(full, MAX_PATH + 31, L"%shealth_report.txt", tmp);
            full[MAX_PATH + 31] = 0;
            n = wcslen(full) + 1;
            path = (wchar_t *)xmalloc(n * sizeof(wchar_t));
            memcpy(path, full, n * sizeof(wchar_t));
        }
        if (!path || !file_write_w(path, rep.data ? rep.data : "", rep.len, 0)) {
            str_addline(&out, "Не удалось сохранить отчёт в файл. Ниже — сам отчёт:");
            str_addz(&out, rep.data ? rep.data : "");
            if (path) xfree(path);
            str_free(&rep);
            return str_take(&out);
        }
    }

    {
        char *upath = w_to_u8(path);
        str_addline(&out, "Отчёт сохранён: %s", upath ? upath : "?");
        xfree(upath);
    }
    str_addline(&out, "Размер отчёта: %lu байт.", (unsigned long)rep.len);
    str_addline(&out, "Первые 6000 символов отчёта:");
    str_addch(&out, '\n');
    {
        size_t n = rep.len < 6000 ? rep.len : 6000;
        str_add(&out, rep.data ? rep.data : "", n);
        if (rep.len > 6000) str_addline(&out, "\n… отчёт обрезан, полный текст — в файле.");
    }

    xfree(path);
    str_free(&rep);
    log_msg("tools_sys: health_report сохранён");
    return str_take(&out);
}

static char *t_enable_device(const JVal *args, ToolCtx *ctx)  { return dev_set_state(args, ctx, 1); }
static char *t_disable_device(const JVal *args, ToolCtx *ctx) { return dev_set_state(args, ctx, 0); }

/* ================= описания (desc) ================= */

static char *desc_fixed(const char *text, const JVal *args)
{
    (void)args;
    return xstrdup(text);
}

static char *desc_arg(const char *prefix, const JVal *args, const char *key, const char *suffix)
{
    Str s;
    const char *v = key ? json_get_str(args, key, NULL) : NULL;
    str_init(&s);
    str_addz(&s, prefix);
    if (v && *v) { str_addz(&s, " «"); str_addz(&s, v); str_addz(&s, "»"); }
    if (suffix) str_addz(&s, suffix);
    return str_take(&s);
}

static char *d_sysinfo(const JVal *a)  { return desc_fixed("Собираю сведения о системе", a); }
static char *d_profile(const JVal *a)  { return desc_fixed("Собираю подробный профиль оборудования", a); }
static char *d_memory(const JVal *a)   { return desc_fixed("Смотрю память и файл подкачки", a); }
static char *d_devices(const JVal *a)  { return desc_fixed("Ищу устройства с ошибками", a); }
static char *d_devices_all(const JVal *a) { return desc_fixed("Вывожу список всех устройств", a); }
static char *d_drivers(const JVal *a)  { return desc_fixed("Вывожу список установленных драйверов", a); }
static char *d_driver_detail(const JVal *a) { return desc_arg("Смотрю драйвер устройства", a, "device_id", NULL); }
static char *d_services(const JVal *a) { return desc_arg("Вывожу список служб", a, "filter", NULL); }
static char *d_service_detail(const JVal *a) { return desc_arg("Смотрю службу", a, "name", NULL); }
static char *d_start_service(const JVal *a) { return desc_arg("Запускаю службу", a, "name", NULL); }
static char *d_stop_service(const JVal *a)  { return desc_arg("Останавливаю службу", a, "name", NULL); }
static char *d_restart_service(const JVal *a) { return desc_arg("Перезапускаю службу", a, "name", NULL); }
static char *d_set_service_startup(const JVal *a) { return desc_arg("Меняю тип запуска службы", a, "name", NULL); }
static char *d_startup(const JVal *a)  { return desc_fixed("Смотрю автозагрузку", a); }
static char *d_processes(const JVal *a) { return desc_fixed("Вывожу список процессов", a); }
static char *d_kill(const JVal *a)
{
    const char *nm = json_get_str(a, "name", NULL);
    if (nm && *nm) return desc_arg("Завершаю процесс", a, "name", NULL);
    {
        Str s;
        int pid = json_get_int(a, "pid", 0);
        str_init(&s);
        if (pid > 0) str_addf(&s, "Завершаю процесс с PID %d", pid);
        else str_addz(&s, "Завершаю процесс");
        return str_take(&s);
    }
}
static char *d_installed_apps(const JVal *a) { return desc_fixed("Вывожу список установленных программ", a); }
static char *d_eventlog(const JVal *a) { return desc_arg("Читаю журнал событий", a, "log", NULL); }
static char *d_diskcheck(const JVal *a) { return desc_arg("Проверяю диски", a, "drive", NULL); }
static char *d_health_report(const JVal *a) { return desc_fixed("Собираю полный отчёт о состоянии системы", a); }
static char *d_restore_point(const JVal *a) { return desc_arg("Создаю точку восстановления", a, "description", NULL); }
static char *d_system_restore_list(const JVal *a) { return desc_fixed("Вывожу список точек восстановления", a); }
static char *d_sfc(const JVal *a) { return desc_fixed("Запускаю проверку системных файлов (sfc /scannow)", a); }
static char *d_chkdsk(const JVal *a) { return desc_arg("Проверяю диск", a, "drive", NULL); }
static char *d_clean_temp(const JVal *a) { return desc_fixed("Очищаю временные файлы", a); }
static char *d_enable_device(const JVal *a) { return desc_arg("Включаю устройство", a, "device_id", NULL); }
static char *d_disable_device(const JVal *a) { return desc_arg("Отключаю устройство", a, "device_id", NULL); }
static char *d_install_driver(const JVal *a) { return desc_arg("Устанавливаю драйвер из", a, "path", NULL); }
static char *d_scan_drivers(const JVal *a) { return desc_arg("Ищу INF-файлы в папке", a, "path", NULL); }
static char *d_backup_drivers(const JVal *a) { return desc_arg("Сохраняю резервную копию драйверов в", a, "path", NULL); }
static char *d_sync_time(const JVal *a) { return desc_fixed("Синхронизирую системное время", a); }

/* ================= таблица действий ================= */

const ToolDef g_tools_sys[] = {
    { "quick_check", "safe", "{\"action\":\"quick_check\"}", d_sysinfo, t_quick_check },
    { "sysinfo", "safe", "{\"action\":\"sysinfo\"}", d_sysinfo, t_sysinfo },
    { "profile", "safe", "{\"action\":\"profile\"}", d_profile, t_profile },
    { "memory", "safe", "{\"action\":\"memory\"}", d_memory, t_memory },
    { "devices", "safe", "{\"action\":\"devices\"}", d_devices, t_devices },
    { "devices_all", "safe", "{\"action\":\"devices_all\",\"limit\":200}", d_devices_all, t_devices_all },
    { "drivers", "safe", "{\"action\":\"drivers\"}", d_drivers, t_drivers },
    { "driver_detail", "safe", "{\"action\":\"driver_detail\",\"device_id\":\"PCI\\\\VEN_...\"}", d_driver_detail, t_driver_detail },
    { "services", "safe", "{\"action\":\"services\",\"filter\":\"\"}", d_services, t_services },
    { "service_detail", "safe", "{\"action\":\"service_detail\",\"name\":\"Dnscache\"}", d_service_detail, t_service_detail },
    { "start_service", "confirm", "{\"action\":\"start_service\",\"name\":\"Dnscache\"}", d_start_service, t_start_service },
    { "stop_service", "confirm", "{\"action\":\"stop_service\",\"name\":\"Dnscache\"}", d_stop_service, t_stop_service },
    { "restart_service", "confirm", "{\"action\":\"restart_service\",\"name\":\"Dnscache\"}", d_restart_service, t_restart_service },
    { "set_service_startup", "confirm", "{\"action\":\"set_service_startup\",\"name\":\"Dnscache\",\"mode\":\"auto\"}", d_set_service_startup, t_set_service_startup },
    { "startup", "safe", "{\"action\":\"startup\"}", d_startup, t_startup },
    { "processes", "safe", "{\"action\":\"processes\",\"top\":40}", d_processes, t_processes },
    { "kill", "danger", "{\"action\":\"kill\",\"pid\":1234}", d_kill, t_kill },
    { "installed_apps", "safe", "{\"action\":\"installed_apps\",\"limit\":200}", d_installed_apps, t_installed_apps },
    { "eventlog", "safe", "{\"action\":\"eventlog\",\"log\":\"system\",\"count\":20,\"level\":\"all\"}", d_eventlog, t_eventlog },
    { "diskcheck", "safe", "{\"action\":\"diskcheck\",\"drive\":\"C:\"}", d_diskcheck, t_diskcheck },
    { "health_report", "confirm", "{\"action\":\"health_report\"}", d_health_report, t_health_report },
    { "restore_point", "confirm", "{\"action\":\"restore_point\",\"description\":\"Перед изменениями\"}", d_restore_point, t_restore_point },
    { "system_restore_list", "safe", "{\"action\":\"system_restore_list\"}", d_system_restore_list, t_system_restore_list },
    { "sfc", "confirm", "{\"action\":\"sfc\"}", d_sfc, t_sfc },
    { "chkdsk", "confirm", "{\"action\":\"chkdsk\",\"drive\":\"C:\",\"fix\":0}", d_chkdsk, t_chkdsk },
    { "clean_temp", "confirm", "{\"action\":\"clean_temp\"}", d_clean_temp, t_clean_temp },
    { "enable_device", "confirm", "{\"action\":\"enable_device\",\"device_id\":\"PCI\\\\VEN_...\"}", d_enable_device, t_enable_device },
    { "disable_device", "confirm", "{\"action\":\"disable_device\",\"device_id\":\"PCI\\\\VEN_...\"}", d_disable_device, t_disable_device },
    { "install_driver", "danger", "{\"action\":\"install_driver\",\"path\":\"C:\\\\driver\\\\dev.inf\",\"device_id\":\"\"}", d_install_driver, t_install_driver },
    { "scan_drivers", "safe", "{\"action\":\"scan_drivers\",\"path\":\"C:\\\\Windows\\\\inf\"}", d_scan_drivers, t_scan_drivers },
    { "backup_drivers", "confirm", "{\"action\":\"backup_drivers\",\"path\":\"\"}", d_backup_drivers, t_backup_drivers },
    { "sync_time", "confirm", "{\"action\":\"sync_time\"}", d_sync_time, t_sync_time }
};

const size_t g_tools_sys_count = sizeof(g_tools_sys) / sizeof(g_tools_sys[0]);
