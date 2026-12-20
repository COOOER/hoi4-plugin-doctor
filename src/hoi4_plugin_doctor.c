/*
 * hoi4_plugin_doctor.dll —— 钢铁雄心4 插件健康检查（独立 DLL）
 * 作者：海藻怡
 * SPDX-License-Identifier: MIT
 *
 * 功能：
 *   1) 由现有 version.dll 自动载入，不修改 version.dll，也不主动 LoadLibrary 其他插件
 *   2) 游戏进程启动 delay_ms（默认 19.5 秒，等插件加载/初始化完成）后：
 *        - 扫描 plugins\*.dll，动态统计数量
 *        - 判断每个 DLL 是否成功载入当前进程
 *        - 读取 PE 信息（x64/DLL/导出表）和 SHA256，并记录当前 hoi4.exe 信息
 *        - 优先调用插件导出的 Hoi4Plugin_GetStatus(char *buf, int cap)
 *        - 没有导出时，扫描插件自己的日志（<dll名>.log 或 <dll名>\<dll名>.log）判断 FAIL/OK/READY
 *        - 每个 DLL 在 plugins\hoi4_plugin_doctor\logs\ 写独立日志：<dll文件名>.log
 *        - 另写 summary.log 汇总
 *   3) 可选在右上角弹出血检结果（黑底，状态彩色文字）
 *
 * 统一的插件自检导出规范（可选）：
 *   __declspec(dllexport) int __cdecl Hoi4Plugin_GetStatus(char *buf, int cap);
 *   返回值：0=OK，1=WARN，2=FAIL；buf 写入 UTF-8 说明文字，cap 为缓冲区字节数。
 *
 * 配置：plugins\hoi4_plugin_doctor\config.ini
 *   [doctor]
 *   delay_ms=19500
 *   hold_ms=10000
 *   fade_in_ms=500
 *   fade_out_ms=500
 *   show_toast=1
 *   margin=24
 *
 * 本地化：plugins\hoi4_plugin_doctor\loc\zh_cn.ini
 *   dll文件名=显示名称
 */
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <tlhelp32.h>
#include <bcrypt.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#define MAX_PLUGINS 128
#define MAX_TOAST_ROWS 24
#define LOC_KEY_MAX 260
#define LOC_VAL_MAX 512
#define PATH_MAX_W 1024
#define MOD_NAME_MAX 512

/* ===================== 数据结构 ===================== */
typedef struct {
    wchar_t key[LOC_KEY_MAX];
    wchar_t val[LOC_VAL_MAX];
} LocEntry;

typedef struct {
    wchar_t dll[MAX_PATH];
    wchar_t base_noext[MAX_PATH];
    wchar_t display[LOC_VAL_MAX];
    wchar_t path[PATH_MAX_W];
    wchar_t module_path[PATH_MAX_W];
    wchar_t sha256[80];
    wchar_t pe_machine[32];
    wchar_t exports[512];
    wchar_t detail[1024];
    wchar_t source[128];
    wchar_t fail_sample[256];
    int loaded;
    int pe_dll;
    int pe_ok;
    int export_count;
    int has_self_check;
    int log_found;
    int log_fail;
    int log_ok;
    int log_ready;
    DWORD file_size;
    int status;          /* 0=正常 1=警告 2=失败 */
    wchar_t note[128];   /* 弹窗中插件下方括号备注，例如（5 项错误） */
} PluginInfo;

typedef struct {
    wchar_t name[MAX_PATH];
    wchar_t path[PATH_MAX_W];
    HMODULE hmod;
} ModEntry;

typedef struct {
    int found;
    int fail_count;
    int ok_count;
    int ready;
    wchar_t path[PATH_MAX_W];
    wchar_t sample_fail[256];
} LogScan;

typedef struct {
    wchar_t text[1024];
    COLORREF color;
} UiRow;

/* ===================== 全局 ===================== */
static HINSTANCE g_hinst = NULL;
static wchar_t g_plugins_dir[PATH_MAX_W];   /* ...\plugins\ */
static wchar_t g_game_dir[PATH_MAX_W];      /* ...\Hearts of Iron IV\ */
static wchar_t g_data_dir[PATH_MAX_W];      /* ...\plugins\hoi4_plugin_doctor */
static wchar_t g_logs_dir[PATH_MAX_W];      /* ...\plugins\hoi4_plugin_doctor\logs */
static wchar_t g_loc_file[PATH_MAX_W];
static wchar_t g_config_file[PATH_MAX_W];
static wchar_t g_summary_log[PATH_MAX_W];
static wchar_t g_run_log[PATH_MAX_W];
static wchar_t g_self_name[MAX_PATH];

static int g_cfg_delay_ms = 19500;
static int g_cfg_hold_ms = 10000;
static int g_cfg_fade_in_ms = 500;
static int g_cfg_fade_out_ms = 500;
static int g_cfg_show_toast = 1;
static int g_cfg_margin = 24;

static LocEntry g_loc[MAX_PLUGINS];
static int g_loc_count = 0;

static PluginInfo g_plugins[MAX_PLUGINS];
static int g_plugin_count = 0;
static int g_count_ok = 0, g_count_warn = 0, g_count_fail = 0, g_count_loaded = 0;

static ModEntry *g_mods = NULL;
static int g_mod_count = 0;

static wchar_t g_game_version[256];
static wchar_t g_exe_sha256[80];
static DWORD g_exe_size = 0;

/* UI */
static HFONT g_font = NULL;
static UiRow g_rows[MAX_TOAST_ROWS];
static int g_row_count = 0;
static int g_row_h = 36;
static int g_pad_x = 18;
static int g_pad_y = 12;
static int g_wnd_w = 420;
static int g_wnd_h = 100;
static ULONGLONG g_anim_start = 0;
static const wchar_t *g_toast_class = L"Hoi4PluginDoctorWnd";

/* 自检导出状态 */
static volatile LONG g_doctor_ready = 0;

/* ===================== 通用工具 ===================== */
static void trim_inplace(wchar_t *s) {
    if (!s) return;
    wchar_t *p = s;
    while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n' || *p == 0xFEFF) p++;
    if (p != s) memmove(s, p, (wcslen(p) + 1) * sizeof(wchar_t));
    size_t n = wcslen(s);
    while (n > 0) {
        wchar_t c = s[n - 1];
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == 0xFEFF) s[--n] = 0;
        else break;
    }
}

static const wchar_t *path_basename(const wchar_t *path) {
    if (!path) return L"";
    const wchar_t *base = path;
    for (const wchar_t *p = path; *p; ++p) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    return base;
}

static void strip_ext(const wchar_t *name, wchar_t *out, size_t cap) {
    wcsncpy(out, name, cap - 1);
    out[cap - 1] = 0;
    wchar_t *dot = wcsrchr(out, L'.');
    if (dot && dot != out) *dot = 0;
}

static int contains_ci(const wchar_t *hay, const wchar_t *needle) {
    if (!hay || !needle || !*needle) return 0;
    size_t nlen = wcslen(needle);
    for (const wchar_t *p = hay; *p; ++p) {
        if (_wcsnicmp(p, needle, nlen) == 0) return 1;
    }
    return 0;
}

/* 按整词统计 needle（忽略大小写），避免把 "look" 里的 ok 当 OK */
static int count_word_ci(const wchar_t *line, const wchar_t *word) {
    int count = 0;
    size_t wl = wcslen(word);
    if (!wl) return 0;
    const wchar_t *p = line;
    while (*p) {
        if (_wcsnicmp(p, word, wl) == 0) {
            int left_ok = (p == line) || !iswalnum(p[-1]);
            int right_ok = !iswalnum(p[wl]);
            if (left_ok && right_ok) count++;
        }
        ++p;
    }
    return count;
}

static wchar_t *read_text_file_w(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    DWORD len = (DWORD)size.QuadPart;
    unsigned char *raw = (unsigned char *)malloc((size_t)len + 2);
    if (!raw) { CloseHandle(h); return NULL; }

    DWORD got = 0;
    BOOL ok = ReadFile(h, raw, len, &got, NULL);
    CloseHandle(h);
    if (!ok || got == 0) { free(raw); return NULL; }
    raw[got] = 0; raw[got + 1] = 0;

    if (got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        size_t chars = (size_t)(got - 2) / 2;
        wchar_t *out = (wchar_t *)malloc((chars + 1) * sizeof(wchar_t));
        if (!out) { free(raw); return NULL; }
        memcpy(out, raw + 2, chars * sizeof(wchar_t));
        out[chars] = 0;
        free(raw);
        return out;
    }

    const unsigned char *start = raw;
    DWORD text_len = got;
    if (got >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        start += 3; text_len -= 3;
    }
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                   (const char *)start, (int)text_len, NULL, 0);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (wlen <= 0) {
        cp = CP_ACP; flags = 0;
        wlen = MultiByteToWideChar(cp, flags, (const char *)start, (int)text_len, NULL, 0);
    }
    if (wlen <= 0) { free(raw); return NULL; }
    wchar_t *out = (wchar_t *)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
    if (!out) { free(raw); return NULL; }
    MultiByteToWideChar(cp, flags, (const char *)start, (int)text_len, out, wlen);
    out[wlen] = 0;
    free(raw);
    return out;
}

static void write_utf8_file(const wchar_t *path, const wchar_t *text) {
    if (!path || !text) return;
    int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (bytes <= 1) return;
    char *buf = (char *)malloc((size_t)bytes);
    if (!buf) return;
    WideCharToMultiByte(CP_UTF8, 0, text, -1, buf, bytes, NULL, NULL);

    HANDLE h = CreateFileW(path, GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, buf, (DWORD)(bytes - 1), &written, NULL);
        CloseHandle(h);
    }
    free(buf);
}

static void appendf(wchar_t *buf, int cap, int *len, const wchar_t *fmt, ...) {
    if (*len >= cap - 2) return;
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf(buf + *len, (size_t)(cap - *len - 1), fmt, ap);
    va_end(ap);
    if (n < 0) {
        buf[cap - 1] = 0;
        *len = (int)wcslen(buf);
    } else {
        *len += n;
        if (*len >= cap) *len = cap - 1;
    }
}

static void log_run(const wchar_t *fmt, ...) {
    if (!g_run_log[0]) return;
    wchar_t msg[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, (sizeof(msg) / sizeof(msg[0])) - 1, fmt, ap);
    va_end(ap);
    msg[(sizeof(msg) / sizeof(msg[0])) - 1] = 0;

    int bytes = WideCharToMultiByte(CP_UTF8, 0, msg, -1, NULL, 0, NULL, NULL);
    if (bytes <= 1) return;
    char *buf = (char *)malloc((size_t)bytes);
    if (!buf) return;
    WideCharToMultiByte(CP_UTF8, 0, msg, -1, buf, bytes, NULL, NULL);

    HANDLE h = CreateFileW(g_run_log, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, buf, (DWORD)(bytes - 1), &written, NULL);
        WriteFile(h, "\r\n", 2, &written, NULL);
        CloseHandle(h);
    }
    free(buf);
}

static void format_time_now(wchar_t *out, size_t cap) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    swprintf(out, cap, L"%04u-%02u-%02u %02u:%02u:%02u",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

/* ===================== 路径 / 配置 / 本地化 ===================== */
static int init_paths(HINSTANCE hinst) {
    wchar_t dll_path[PATH_MAX_W];
    DWORD n = GetModuleFileNameW((HMODULE)hinst, dll_path, PATH_MAX_W);
    if (n == 0 || n >= PATH_MAX_W) return 0;

    wchar_t *slash = wcsrchr(dll_path, L'\\');
    if (!slash) return 0;
    wcsncpy(g_self_name, slash + 1, MAX_PATH - 1);
    g_self_name[MAX_PATH - 1] = 0;
    *slash = 0; /* plugins 目录（无结尾反斜杠） */

    swprintf(g_plugins_dir, PATH_MAX_W, L"%s\\", dll_path);

    wchar_t tmp[PATH_MAX_W];
    wcsncpy(tmp, dll_path, PATH_MAX_W - 1);
    tmp[PATH_MAX_W - 1] = 0;
    wchar_t *slash2 = wcsrchr(tmp, L'\\');
    if (!slash2) return 0;
    *slash2 = 0;
    swprintf(g_game_dir, PATH_MAX_W, L"%s\\", tmp);

    swprintf(g_data_dir, PATH_MAX_W, L"%s\\hoi4_plugin_doctor", dll_path);
    CreateDirectoryW(g_data_dir, NULL);
    swprintf(g_logs_dir, PATH_MAX_W, L"%s\\logs", g_data_dir);
    CreateDirectoryW(g_logs_dir, NULL);

    wchar_t loc_dir[PATH_MAX_W];
    swprintf(loc_dir, PATH_MAX_W, L"%s\\loc", g_data_dir);
    CreateDirectoryW(loc_dir, NULL);
    swprintf(g_loc_file, PATH_MAX_W, L"%s\\loc\\zh_cn.ini", g_data_dir);
    swprintf(g_config_file, PATH_MAX_W, L"%s\\config.ini", g_data_dir);
    swprintf(g_summary_log, PATH_MAX_W, L"%s\\summary.log", g_logs_dir);
    swprintf(g_run_log, PATH_MAX_W, L"%s\\doctor.log", g_logs_dir);
    return 1;
}

static void load_config(void) {
    g_cfg_delay_ms = (int)GetPrivateProfileIntW(L"doctor", L"delay_ms", 19500, g_config_file);
    g_cfg_hold_ms = (int)GetPrivateProfileIntW(L"doctor", L"hold_ms", 10000, g_config_file);
    g_cfg_fade_in_ms = (int)GetPrivateProfileIntW(L"doctor", L"fade_in_ms", 500, g_config_file);
    g_cfg_fade_out_ms = (int)GetPrivateProfileIntW(L"doctor", L"fade_out_ms", 500, g_config_file);
    g_cfg_show_toast = (int)GetPrivateProfileIntW(L"doctor", L"show_toast", 1, g_config_file);
    g_cfg_margin = (int)GetPrivateProfileIntW(L"doctor", L"margin", 24, g_config_file);

    if (g_cfg_delay_ms < 0) g_cfg_delay_ms = 0;
    if (g_cfg_delay_ms > 120000) g_cfg_delay_ms = 120000;
    if (g_cfg_hold_ms < 0) g_cfg_hold_ms = 0;
    if (g_cfg_hold_ms > 60000) g_cfg_hold_ms = 60000;
    if (g_cfg_fade_in_ms < 0) g_cfg_fade_in_ms = 0;
    if (g_cfg_fade_in_ms > 15000) g_cfg_fade_in_ms = 15000;
    if (g_cfg_fade_out_ms < 0) g_cfg_fade_out_ms = 0;
    if (g_cfg_fade_out_ms > 15000) g_cfg_fade_out_ms = 15000;
    g_cfg_show_toast = g_cfg_show_toast ? 1 : 0;
    if (g_cfg_margin < 0) g_cfg_margin = 0;
    if (g_cfg_margin > 800) g_cfg_margin = 800;
}

static int find_loc_index(const wchar_t *dll_name) {
    for (int i = 0; i < g_loc_count; ++i) {
        if (_wcsicmp(g_loc[i].key, dll_name) == 0) return i;
    }
    return -1;
}

static const wchar_t *lookup_display_name(const wchar_t *dll_name) {
    int idx = find_loc_index(dll_name);
    if (idx >= 0 && g_loc[idx].val[0]) return g_loc[idx].val;
    return dll_name;
}

static void load_loc_file(void) {
    g_loc_count = 0;
    wchar_t *text = read_text_file_w(g_loc_file);
    if (!text) return;
    wchar_t *p = text;
    if (*p == 0xFEFF) p++;
    while (*p) {
        wchar_t *line = p;
        while (*p && *p != L'\r' && *p != L'\n') p++;
        if (*p) {
            wchar_t c = *p;
            *p++ = 0;
            if (c == L'\r' && *p == L'\n') p++;
        }
        trim_inplace(line);
        if (!*line || *line == L'#' || *line == L';' || *line == L'[') continue;
        wchar_t *eq = wcschr(line, L'=');
        if (!eq) continue;
        *eq = 0;
        wchar_t *key = line;
        wchar_t *val = eq + 1;
        trim_inplace(key);
        trim_inplace(val);
        size_t vn = wcslen(val);
        if (vn >= 2 && ((val[0] == L'"' && val[vn - 1] == L'"') ||
                        (val[0] == L'\'' && val[vn - 1] == L'\''))) {
            val[vn - 1] = 0; val++;
        }
        key = (wchar_t *)path_basename(key);
        trim_inplace(key);
        if (!*key || !*val) continue;
        int idx = find_loc_index(key);
        if (idx < 0) {
            if (g_loc_count >= MAX_PLUGINS) continue;
            idx = g_loc_count++;
            wcsncpy(g_loc[idx].key, key, LOC_KEY_MAX - 1);
            g_loc[idx].key[LOC_KEY_MAX - 1] = 0;
        }
        wcsncpy(g_loc[idx].val, val, LOC_VAL_MAX - 1);
        g_loc[idx].val[LOC_VAL_MAX - 1] = 0;
    }
    free(text);
}

/* ===================== SHA256 / PE 信息 ===================== */
static int sha256_file_hex(const wchar_t *path, wchar_t out[80]) {
    out[0] = 0;
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    PUCHAR obj = NULL;
    HANDLE h = INVALID_HANDLE_VALUE;
    int ok = 0;

    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) return 0;
    DWORD obj_len = 0, got = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len,
                          sizeof(obj_len), &got, 0) < 0) goto done;
    obj = (PUCHAR)malloc(obj_len ? obj_len : 1);
    if (!obj) goto done;
    if (BCryptCreateHash(alg, &hash, obj, obj_len, NULL, 0, 0) < 0) goto done;

    h = CreateFileW(path, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) goto done;

    unsigned char buf[65536];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(h, buf, sizeof(buf), &n, NULL)) goto done;
        if (n == 0) break;
        if (BCryptHashData(hash, buf, n, 0) < 0) goto done;
    }

    UCHAR digest[32];
    if (BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0) goto done;
    for (int i = 0; i < 32; ++i) {
        swprintf(out + i * 2, 3, L"%02x", (unsigned)digest[i]);
    }
    out[64] = 0;
    ok = 1;

done:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    free(obj);
    return ok;
}

typedef struct {
    int ok;
    int is_dll;
    WORD machine;
    DWORD time_date_stamp;
    DWORD size_of_image;
    DWORD export_count;
    wchar_t exports[512];
} PeInfo;

static const unsigned char *rva_to_ptr(const unsigned char *base,
                                       const IMAGE_NT_HEADERS64 *nt, DWORD rva) {
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        DWORD va = sec[i].VirtualAddress;
        DWORD sz = sec[i].Misc.VirtualSize;
        if (sec[i].SizeOfRawData > sz) sz = sec[i].SizeOfRawData;
        if (rva >= va && rva < va + sz) {
            return base + sec[i].PointerToRawData + (rva - va);
        }
    }
    return NULL;
}

static void inspect_pe(const wchar_t *path, PeInfo *pe) {
    memset(pe, 0, sizeof(*pe));
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    HANDLE map = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    const unsigned char *base = NULL;
    if (map) base = (const unsigned char *)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    if (!base) {
        if (map) CloseHandle(map);
        CloseHandle(h);
        return;
    }

    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) goto done;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) goto done;

    pe->ok = 1;
    pe->machine = nt->FileHeader.Machine;
    pe->is_dll = (nt->FileHeader.Characteristics & IMAGE_FILE_DLL) ? 1 : 0;
    pe->time_date_stamp = nt->FileHeader.TimeDateStamp;
    pe->size_of_image = nt->OptionalHeader.SizeOfImage;

    IMAGE_DATA_DIRECTORY exp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (exp.VirtualAddress && exp.Size) {
        const IMAGE_EXPORT_DIRECTORY *ed =
            (const IMAGE_EXPORT_DIRECTORY *)rva_to_ptr(base, nt, exp.VirtualAddress);
        if (ed) {
            pe->export_count = ed->NumberOfNames;
            const DWORD *names = (const DWORD *)rva_to_ptr(base, nt, ed->AddressOfNames);
            if (names) {
                wchar_t *out = pe->exports;
                size_t used = 0;
                DWORD limit = ed->NumberOfNames < 16 ? ed->NumberOfNames : 16;
                for (DWORD i = 0; i < limit; ++i) {
                    const char *name = (const char *)rva_to_ptr(base, nt, names[i]);
                    if (!name) continue;
                    wchar_t wname[128];
                    int n = MultiByteToWideChar(CP_ACP, 0, name, -1, wname, 128);
                    if (n <= 1) continue;
                    wname[127] = 0;
                    if (used) {
                        if (used + 2 < 512) { out[used++] = L','; out[used++] = L' '; }
                    }
                    size_t wl = wcslen(wname);
                    if (used + wl >= 510) break;
                    wcscpy(out + used, wname);
                    used += wl;
                }
                out[used] = 0;
                if (ed->NumberOfNames > limit && used + 6 < 512) wcscat(out, L", ...");
            }
        }
    }

done:
    UnmapViewOfFile(base);
    if (map) CloseHandle(map);
    CloseHandle(h);
}

/* ===================== 读取游戏/插件日志 ===================== */
static void read_game_meta(void) {
    g_game_version[0] = 0;
    g_exe_sha256[0] = 0;
    g_exe_size = 0;

    const wchar_t *files[] = {L"hoi4_branch.txt", L"clausewitz_branch.txt"};
    for (int i = 0; i < 2; ++i) {
        wchar_t p[PATH_MAX_W];
        swprintf(p, PATH_MAX_W, L"%s%s", g_game_dir, files[i]);
        wchar_t *t = read_text_file_w(p);
        if (t) {
            trim_inplace(t);
            if (*t) {
                wcsncpy(g_game_version, t, 255);
                g_game_version[255] = 0;
                free(t);
                break;
            }
            free(t);
        }
    }

    wchar_t exe[PATH_MAX_W];
    swprintf(exe, PATH_MAX_W, L"%shoi4.exe", g_game_dir);
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(exe, GetFileExInfoStandard, &fad)) {
        g_exe_size = fad.nFileSizeLow;
    }
    sha256_file_hex(exe, g_exe_sha256);
}

static void scan_log_file(const wchar_t *path, LogScan *ls) {
    wchar_t *text = read_text_file_w(path);
    if (!text) return;
    if (!ls->found) {
        ls->found = 1;
        wcsncpy(ls->path, path, PATH_MAX_W - 1);
        ls->path[PATH_MAX_W - 1] = 0;
    }

    wchar_t *p = text;
    if (*p == 0xFEFF) p++;
    while (*p) {
        wchar_t *line = p;
        while (*p && *p != L'\r' && *p != L'\n') p++;
        if (*p) {
            wchar_t c = *p;
            *p++ = 0;
            if (c == L'\r' && *p == L'\n') p++;
        }
        trim_inplace(line);
        if (!*line) continue;

        int fails = count_word_ci(line, L"FAIL");
        if (!fails && contains_ci(line, L"prologue mismatch")) fails = 1;
        if (fails) {
            ls->fail_count += fails;
            if (!ls->sample_fail[0]) {
                wcsncpy(ls->sample_fail, line, 255);
                ls->sample_fail[255] = 0;
            }
        }
        ls->ok_count += count_word_ci(line, L"OK");
        if (contains_ci(line, L"init done") || contains_ci(line, L"[ready]") ||
            contains_ci(line, L"ready:") || contains_ci(line, L"active:")) {
            ls->ready++;
        }
    }
    free(text);
}

static void scan_plugin_log(const wchar_t *base_noext, LogScan *ls) {
    memset(ls, 0, sizeof(*ls));
    wchar_t p1[PATH_MAX_W], p2[PATH_MAX_W];
    swprintf(p1, PATH_MAX_W, L"%s%s.log", g_plugins_dir, base_noext);
    swprintf(p2, PATH_MAX_W, L"%s%s\\%s.log", g_plugins_dir, base_noext, base_noext);

    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(p1, GetFileExInfoStandard, &fad)) scan_log_file(p1, ls);
    if (GetFileAttributesExW(p2, GetFileExInfoStandard, &fad)) scan_log_file(p2, ls);
}

/* ===================== 模块枚举 ===================== */
static void free_modules(void) {
    free(g_mods);
    g_mods = NULL;
    g_mod_count = 0;
}

static void scan_loaded_modules(void) {
    free_modules();
    HANDLE snap = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 5; ++attempt) {
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                        GetCurrentProcessId());
        if (snap != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_BAD_LENGTH) break;
        Sleep(10);
    }
    if (snap == INVALID_HANDLE_VALUE) return;

    int cap = 256;
    ModEntry *mods = (ModEntry *)calloc((size_t)cap, sizeof(ModEntry));
    if (!mods) { CloseHandle(snap); return; }

    MODULEENTRY32W me;
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (g_mod_count >= cap) {
                int new_cap = cap * 2;
                ModEntry *tmp = (ModEntry *)realloc(mods, (size_t)new_cap * sizeof(ModEntry));
                if (!tmp) break;
                memset(tmp + cap, 0, (size_t)(new_cap - cap) * sizeof(ModEntry));
                mods = tmp;
                cap = new_cap;
            }
            ModEntry *e = &mods[g_mod_count++];
            wcsncpy(e->name, me.szModule, MAX_PATH - 1);
            wcsncpy(e->path, me.szExePath, PATH_MAX_W - 1);
            e->hmod = me.hModule;
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    g_mods = mods;
}

static ModEntry *find_loaded_module(const wchar_t *full_path, const wchar_t *dll_name) {
    wchar_t norm[PATH_MAX_W];
    DWORD n = GetFullPathNameW(full_path, PATH_MAX_W, norm, NULL);
    if (!n || n >= PATH_MAX_W) wcsncpy(norm, full_path, PATH_MAX_W - 1);
    norm[PATH_MAX_W - 1] = 0;

    for (int i = 0; i < g_mod_count; ++i) {
        if (_wcsicmp(g_mods[i].path, norm) == 0) return &g_mods[i];
    }
    /* 路径规范化失败时退回按模块文件名匹配 */
    for (int i = 0; i < g_mod_count; ++i) {
        if (_wcsicmp(g_mods[i].name, dll_name) == 0) return &g_mods[i];
    }
    return NULL;
}

/* ===================== 插件状态检测 ===================== */
typedef int(__cdecl *GetStatusFn)(char *buf, int cap);

static void detect_status(PluginInfo *pi) {
    /* 能成功加载且没有自检接口/日志的插件（如 hoi4_ime_ui）按正常处理 */
    pi->status = 0;
    pi->note[0] = 0;
    wcscpy(pi->source, L"loaded");
    wcscpy(pi->detail, L"已加载，无自检接口或日志（按已加载判定为正常）");

    if (!pi->loaded) {
        pi->status = 2;
        wcscpy(pi->source, L"loader");
        wcscpy(pi->detail, L"未成功载入游戏进程（LoadLibrary 失败或被跳过）");
        return;
    }

    /* 1) 优先调用统一自检导出 Hoi4Plugin_GetStatus */
    ModEntry *me = find_loaded_module(pi->path, pi->dll);
    if (me && me->hmod) {
        GetStatusFn fn = (GetStatusFn)(void *)GetProcAddress(me->hmod, "Hoi4Plugin_GetStatus");
        if (fn) {
            pi->has_self_check = 1;
            char msgbuf[1024];
            memset(msgbuf, 0, sizeof(msgbuf));
            int rc = fn(msgbuf, (int)sizeof(msgbuf));
            msgbuf[sizeof(msgbuf) - 1] = 0;
            if (rc == 0) pi->status = 0;
            else if (rc == 1) pi->status = 1;
            else {
                /* 已加载但自检报告失败/异常：归为警告 */
                pi->status = 1;
                wcscpy(pi->note, L"（自检报告异常）");
            }
            wcscpy(pi->source, L"export:Hoi4Plugin_GetStatus");

            int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                           msgbuf, -1, NULL, 0);
            UINT cp = CP_UTF8;
            DWORD flags = MB_ERR_INVALID_CHARS;
            if (wlen <= 0) {
                cp = CP_ACP; flags = 0;
                wlen = MultiByteToWideChar(cp, flags, msgbuf, -1, NULL, 0);
            }
            if (wlen > 1) {
                MultiByteToWideChar(cp, flags, msgbuf, -1, pi->detail, 1024);
                pi->detail[1023] = 0;
                trim_inplace(pi->detail);
            } else {
                swprintf(pi->detail, 1024, L"返回值=%d", rc);
            }
            return;
        }
    }

    /* 2) 没有导出 -> 读取插件自己的日志做启发式判断 */
    LogScan ls;
    scan_plugin_log(pi->base_noext, &ls);
    pi->log_found = ls.found;
    pi->log_fail = ls.fail_count;
    pi->log_ok = ls.ok_count;
    pi->log_ready = ls.ready;
    wcsncpy(pi->fail_sample, ls.sample_fail, 255);
    pi->fail_sample[255] = 0;

    if (ls.found) {
        swprintf(pi->source, 128, L"log:%s", path_basename(ls.path));
        if (ls.fail_count > 0) {
            /* 已加载但日志有错误：归为警告，并在弹窗下方用括号显示错误数量 */
            pi->status = 1;
            swprintf(pi->note, 128, L"（%d 项错误）", ls.fail_count);
            const wchar_t *base = path_basename(ls.path);
            if (ls.ok_count > 0) {
                swprintf(pi->detail, 1024, L"日志 %s：%d 项失败 / %d 项成功", base,
                         ls.fail_count, ls.ok_count);
            } else {
                swprintf(pi->detail, 1024, L"日志 %s：%d 项失败", base, ls.fail_count);
            }
            if (ls.sample_fail[0]) {
                size_t l = wcslen(pi->detail);
                swprintf(pi->detail + l, 1024 - l, L"（%s）", ls.sample_fail);
            }
        } else if (ls.ready > 0 || ls.ok_count > 0) {
            pi->status = 0;
            const wchar_t *base = path_basename(ls.path);
            if (ls.ready > 0 && ls.ok_count > 0) {
                swprintf(pi->detail, 1024, L"日志 %s：%d 项成功，存在 ready/init 标记", base, ls.ok_count);
            } else if (ls.ok_count > 0) {
                swprintf(pi->detail, 1024, L"日志 %s：%d 项成功", base, ls.ok_count);
            } else {
                swprintf(pi->detail, 1024, L"日志 %s：存在 ready/init 标记", base);
            }
        } else {
            pi->status = 1;
            swprintf(pi->detail, 1024, L"日志 %s 存在，但未发现自检标记", path_basename(ls.path));
        }
    } else {
        pi->status = 0;
        wcscpy(pi->source, L"loaded");
        wcscpy(pi->detail, L"已加载，无自检接口或日志（按已加载判定为正常）");
    }
}

/* 状态名称：界面与摘要日志使用中文，单独日志另存英文状态码便于排查 */
static const wchar_t *status_name(int status) {
    if (status == 0) return L"正常";
    if (status == 1) return L"警告";
    return L"失败";
}

static const wchar_t *status_code_name(int status) {
    if (status == 0) return L"OK";
    if (status == 1) return L"WARN";
    return L"FAIL";
}

static COLORREF status_color(int status) {
    if (status == 0) return RGB(130, 235, 150);
    if (status == 1) return RGB(255, 215, 120);
    return RGB(255, 135, 135);
}

static void write_plugin_log(const PluginInfo *pi, const wchar_t *timestamp) {
    wchar_t path[PATH_MAX_W];
    swprintf(path, PATH_MAX_W, L"%s\\%s.log", g_logs_dir, pi->dll);

    wchar_t *buf = (wchar_t *)calloc(1, 16384 * sizeof(wchar_t));
    if (!buf) return;
    int len = 0;
    int cap = 16384;
    appendf(buf, cap, &len,
            L"[%s] hoi4_plugin_doctor\n"
            L"dll=%s\n"
            L"display=%s\n"
            L"path=%s\n"
            L"loaded=%d\n"
            L"module_path=%s\n"
            L"size=%lu\n"
            L"sha256=%s\n"
            L"pe_ok=%d\n"
            L"pe_dll=%d\n"
            L"pe_machine=%s\n"
            L"exports_count=%d\n"
            L"exports=%s\n"
            L"has_self_check=%d\n"
            L"status=%s\n"
            L"status_code=%s\n"
            L"source=%s\n"
            L"detail=%s\n"
            L"log_found=%d\n"
            L"log_fail=%d\n"
            L"log_ok=%d\n"
            L"log_ready=%d\n"
            L"game_version=%s\n"
            L"exe_size=%lu\n"
            L"exe_sha256=%s\n",
            timestamp, pi->dll, pi->display, pi->path,
            pi->loaded, pi->loaded ? pi->module_path : L"",
            (unsigned long)pi->file_size, pi->sha256,
            pi->pe_ok, pi->pe_dll, pi->pe_machine,
            pi->export_count, pi->exports,
            pi->has_self_check, status_name(pi->status), status_code_name(pi->status),
            pi->source, pi->detail,
            pi->log_found, pi->log_fail, pi->log_ok, pi->log_ready,
            g_game_version, (unsigned long)g_exe_size, g_exe_sha256);

    write_utf8_file(path, buf);
    free(buf);
}

static void write_summary_log(const wchar_t *timestamp) {
    wchar_t *buf = (wchar_t *)calloc(1, 32768 * sizeof(wchar_t));
    if (!buf) return;
    int len = 0;
    int cap = 32768;
    appendf(buf, cap, &len,
            L"[%s] plugin doctor summary\n"
            L"game_dir=%s\n"
            L"game_version=%s\n"
            L"exe_size=%lu\n"
            L"exe_sha256=%s\n"
            L"plugins_total=%d\n"
            L"plugins_loaded=%d\n"
            L"ok=%d\n"
            L"warn=%d\n"
            L"fail=%d\n\n",
            timestamp, g_game_dir, g_game_version,
            (unsigned long)g_exe_size, g_exe_sha256,
            g_plugin_count, g_count_loaded,
            g_count_ok, g_count_warn, g_count_fail);

    for (int i = 0; i < g_plugin_count; ++i) {
        const PluginInfo *p = &g_plugins[i];
        appendf(buf, cap, &len, L"[%s] %s (%s)\n", status_name(p->status), p->dll, p->display);
        appendf(buf, cap, &len, L"  loaded=%d source=%s\n", p->loaded, p->source);
        appendf(buf, cap, &len, L"  detail=%s\n", p->detail);
        appendf(buf, cap, &len, L"  log=%s\\%s.log\n\n", g_logs_dir, p->dll);
    }

    write_utf8_file(g_summary_log, buf);
    free(buf);
}

/* ===================== 扫描所有插件 ===================== */
static int __cdecl plugin_cmp(const void *a, const void *b) {
    const PluginInfo *pa = (const PluginInfo *)a;
    const PluginInfo *pb = (const PluginInfo *)b;
    return _wcsicmp(pa->dll, pb->dll);
}

static void collect_plugins(void) {
    g_plugin_count = 0;
    g_count_ok = g_count_warn = g_count_fail = g_count_loaded = 0;

    wchar_t pattern[PATH_MAX_W];
    swprintf(pattern, PATH_MAX_W, L"%s*.dll", g_plugins_dir);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (g_plugin_count >= MAX_PLUGINS) break;

            PluginInfo *pi = &g_plugins[g_plugin_count++];
            memset(pi, 0, sizeof(*pi));
            wcsncpy(pi->dll, fd.cFileName, MAX_PATH - 1);
            strip_ext(pi->dll, pi->base_noext, MAX_PATH);
            wcsncpy(pi->display, lookup_display_name(pi->dll), LOC_VAL_MAX - 1);
            swprintf(pi->path, PATH_MAX_W, L"%s%s", g_plugins_dir, pi->dll);
            pi->file_size = fd.nFileSizeLow;

            sha256_file_hex(pi->path, pi->sha256);
            PeInfo pe;
            inspect_pe(pi->path, &pe);
            pi->pe_ok = pe.ok;
            pi->pe_dll = pe.is_dll;
            pi->export_count = (int)pe.export_count;
            wcsncpy(pi->exports, pe.exports, 511);
            if (!pe.ok) {
                wcscpy(pi->pe_machine, L"invalid");
            } else if (pe.machine == IMAGE_FILE_MACHINE_AMD64) {
                wcscpy(pi->pe_machine, L"x64");
            } else {
                swprintf(pi->pe_machine, 32, L"0x%04x", (unsigned)pe.machine);
            }

            ModEntry *me = find_loaded_module(pi->path, pi->dll);
            if (me) {
                pi->loaded = 1;
                wcsncpy(pi->module_path, me->path, PATH_MAX_W - 1);
                pi->module_path[PATH_MAX_W - 1] = 0;
                g_count_loaded++;
            }

            detect_status(pi);
            if (pi->status == 0) g_count_ok++;
            else if (pi->status == 1) g_count_warn++;
            else g_count_fail++;
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }

    if (g_plugin_count > 1) {
        qsort(g_plugins, (size_t)g_plugin_count, sizeof(PluginInfo), plugin_cmp);
    }
}

/* ===================== 弹窗 UI ===================== */
typedef UINT(WINAPI *GetDpiForWindowFn)(HWND);
typedef UINT(WINAPI *GetDpiForSystemFn)(void);

static UINT get_window_dpi(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        if (hwnd) {
            GetDpiForWindowFn fn = (GetDpiForWindowFn)(void *)GetProcAddress(user32, "GetDpiForWindow");
            if (fn) {
                UINT dpi = fn(hwnd);
                if (dpi >= 96 && dpi <= 480) return dpi;
            }
        } else {
            GetDpiForSystemFn fn = (GetDpiForSystemFn)(void *)GetProcAddress(user32, "GetDpiForSystem");
            if (fn) {
                UINT dpi = fn();
                if (dpi >= 96 && dpi <= 480) return dpi;
            }
        }
    }
    return 96;
}

static HFONT create_font(int pixel_height) {
    const wchar_t *faces[] = {L"Microsoft YaHei UI", L"Microsoft YaHei", L"SimHei"};
    HFONT font = NULL;
    for (int i = 0; i < 3 && !font; ++i) {
        font = CreateFontW(-pixel_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, faces[i]);
    }
    return font;
}

typedef struct {
    DWORD pid;
    HWND best;
    int64_t area;
} FindWinCtx;

static BOOL CALLBACK enum_game_window_cb(HWND hwnd, LPARAM lp) {
    FindWinCtx *ctx = (FindWinCtx *)lp;
    if (!IsWindowVisible(hwnd)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    RECT rc;
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w < 320 || h < 200) return TRUE;
    int64_t area = (int64_t)w * (int64_t)h;
    if (area > ctx->area) {
        ctx->area = area;
        ctx->best = hwnd;
    }
    return TRUE;
}

static HWND find_game_window(void) {
    FindWinCtx ctx;
    ctx.pid = GetCurrentProcessId();
    ctx.best = NULL;
    ctx.area = 0;
    EnumWindows(enum_game_window_cb, (LPARAM)&ctx);
    return ctx.best;
}

static void build_rows(void) {
    g_row_count = 0;
    wchar_t *line = g_rows[g_row_count].text;
    swprintf(line, 1024, L"插件体检：共 %d 个 | 已加载 %d | 正常 %d | 警告 %d | 失败 %d",
             g_plugin_count, g_count_loaded, g_count_ok, g_count_warn, g_count_fail);
    g_rows[g_row_count].color = RGB(255, 255, 255);
    g_row_count++;

    int shown = 0;
    for (int i = 0; i < g_plugin_count; ++i) {
        const PluginInfo *p = &g_plugins[i];
        int need = 1 + (p->note[0] ? 1 : 0);
        if (g_row_count + need + 1 > MAX_TOAST_ROWS) break;
        swprintf(g_rows[g_row_count].text, 1024, L"[%s] %s",
                 status_name(p->status), p->display);
        g_rows[g_row_count].color = status_color(p->status);
        g_row_count++;
        if (p->note[0]) {
            /* 插件下方一点，缩进显示括号说明，如“（5 项错误）” */
            swprintf(g_rows[g_row_count].text, 1024, L"　　%s", p->note);
            g_rows[g_row_count].color = RGB(235, 205, 140);
            g_row_count++;
        }
        shown++;
    }
    if (shown < g_plugin_count && g_row_count < MAX_TOAST_ROWS) {
        swprintf(g_rows[g_row_count].text, 1024, L"... 其余 %d 个详见 summary.log", g_plugin_count - shown);
        g_rows[g_row_count].color = RGB(230, 230, 230);
        g_row_count++;
    }
}

static void paint_toast(HDC hdc) {
    int w = g_wnd_w, h = g_wnd_h;
    HDC mem = CreateCompatibleDC(hdc);
    if (!mem) return;
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    if (!bmp) { DeleteDC(mem); return; }
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    RECT full = {0, 0, w, h};
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(mem, &full, black);
    DeleteObject(black);

    HGDIOBJ old_font = NULL;
    if (g_font) old_font = SelectObject(mem, g_font);
    SetBkMode(mem, TRANSPARENT);

    for (int i = 0; i < g_row_count; ++i) {
        RECT r;
        r.left = g_pad_x;
        r.right = w - g_pad_x;
        r.top = g_pad_y + i * g_row_h;
        r.bottom = r.top + g_row_h;
        SetTextColor(mem, g_rows[i].color);
        DrawTextW(mem, g_rows[i].text, -1, &r,
                  DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    if (old_font) SelectObject(mem, old_font);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);

    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static LRESULT CALLBACK toast_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        paint_toast(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_TIMER: {
        if (wp != 1) break;
        ULONGLONG now = GetTickCount64();
        ULONGLONG elapsed = now - g_anim_start;
        ULONGLONG fade_in = (ULONGLONG)g_cfg_fade_in_ms;
        ULONGLONG hold = (ULONGLONG)g_cfg_hold_ms;
        ULONGLONG fade_out = (ULONGLONG)g_cfg_fade_out_ms;
        ULONGLONG total = fade_in + hold + fade_out;

        int alpha;
        if (fade_in > 0 && elapsed < fade_in) {
            alpha = (int)(elapsed * 255 / fade_in);
        } else if (elapsed < fade_in + hold) {
            alpha = 255;
        } else if (fade_out > 0 && elapsed < total) {
            alpha = 255 - (int)((elapsed - fade_in - hold) * 255 / fade_out);
        } else {
            KillTimer(hwnd, 1);
            DestroyWindow(hwnd);
            return 0;
        }
        if (alpha < 0) alpha = 0;
        if (alpha > 255) alpha = 255;
        SetLayeredWindowAttributes(hwnd, 0, (BYTE)alpha, LWA_ALPHA);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND show_toast(void) {
    build_rows();
    HWND game_hwnd = find_game_window();
    UINT dpi = get_window_dpi(game_hwnd);
    if (dpi < 96) dpi = 96;

    int font_px = MulDiv(16, (int)dpi, 96);
    g_row_h = MulDiv(36, (int)dpi, 96);
    g_pad_x = MulDiv(18, (int)dpi, 96);
    g_pad_y = MulDiv(12, (int)dpi, 96);
    int margin = MulDiv(g_cfg_margin, (int)dpi, 96);
    int radius = MulDiv(10, (int)dpi, 96);

    g_font = create_font(font_px);
    if (!g_font) g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    HDC screen_dc = GetDC(NULL);
    HGDIOBJ old_font = NULL;
    if (screen_dc && g_font) old_font = SelectObject(screen_dc, g_font);
    int max_text_w = 240;
    for (int i = 0; i < g_row_count; ++i) {
        SIZE sz = {0, 0};
        if (screen_dc && GetTextExtentPoint32W(screen_dc, g_rows[i].text,
                                               (int)wcslen(g_rows[i].text), &sz)) {
            if (sz.cx > max_text_w) max_text_w = sz.cx;
        }
    }
    if (screen_dc && old_font) SelectObject(screen_dc, old_font);
    if (screen_dc) ReleaseDC(NULL, screen_dc);

    g_wnd_w = max_text_w + g_pad_x * 2;
    int max_w = MulDiv(720, (int)dpi, 96);
    if (g_wnd_w > max_w) g_wnd_w = max_w;
    if (g_wnd_w < MulDiv(360, (int)dpi, 96)) g_wnd_w = MulDiv(360, (int)dpi, 96);
    g_wnd_h = g_pad_y * 2 + g_row_count * g_row_h;

    int x, y;
    HMONITOR mon;
    if (game_hwnd) {
        RECT client_rc;
        GetClientRect(game_hwnd, &client_rc);
        POINT origin = {0, 0};
        ClientToScreen(game_hwnd, &origin);
        x = origin.x + client_rc.right - margin - g_wnd_w;
        y = origin.y + margin;
        mon = MonitorFromWindow(game_hwnd, MONITOR_DEFAULTTONEAREST);
    } else {
        POINT zero = {0, 0};
        mon = MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi0;
        mi0.cbSize = sizeof(mi0);
        if (mon && GetMonitorInfoW(mon, &mi0)) {
            x = mi0.rcWork.right - margin - g_wnd_w;
            y = mi0.rcWork.top + margin;
        } else {
            x = 1920 - margin - g_wnd_w;
            y = margin;
        }
    }

    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        if (x + g_wnd_w > mi.rcWork.right) x = mi.rcWork.right - g_wnd_w;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y + g_wnd_h > mi.rcWork.bottom) y = mi.rcWork.bottom - g_wnd_h;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
    }

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = toast_wndproc;
    wc.hInstance = g_hinst;
    wc.lpszClassName = g_toast_class;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
        g_toast_class, L"", WS_POPUP,
        x, y, g_wnd_w, g_wnd_h, NULL, NULL, g_hinst, NULL);
    if (!hwnd) return NULL;

    if (radius > 0) {
        HRGN rgn = CreateRoundRectRgn(0, 0, g_wnd_w + 1, g_wnd_h + 1, radius, radius);
        if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
    }

    int initial_alpha = (g_cfg_fade_in_ms > 0) ? 0 : 255;
    SetLayeredWindowAttributes(hwnd, 0, (BYTE)initial_alpha, LWA_ALPHA);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, g_wnd_w, g_wnd_h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(hwnd);

    g_anim_start = GetTickCount64();
    SetTimer(hwnd, 1, 15, NULL);
    log_run(L"[doctor] toast shown at (%d,%d) size=%dx%d rows=%d", x, y, g_wnd_w, g_wnd_h, g_row_count);
    return hwnd;
}

/* ===================== 进程启动计时 ===================== */
static ULONGLONG filetime_to_u64(const FILETIME *ft) {
    return ((ULONGLONG)ft->dwHighDateTime << 32) | (ULONGLONG)ft->dwLowDateTime;
}

static void wait_process_start_delay(int delay_ms) {
    if (delay_ms <= 0) return;
    FILETIME create_ft, exit_ft, kernel_ft, user_ft;
    if (!GetProcessTimes(GetCurrentProcess(), &create_ft, &exit_ft, &kernel_ft, &user_ft)) {
        Sleep((DWORD)delay_ms);
        return;
    }
    ULONGLONG start = filetime_to_u64(&create_ft);
    ULONGLONG target = start + (ULONGLONG)delay_ms * 10000ULL;
    for (;;) {
        FILETIME now_ft;
        GetSystemTimeAsFileTime(&now_ft);
        ULONGLONG now = filetime_to_u64(&now_ft);
        if (now >= target) break;
        ULONGLONG remain_ms = (target - now) / 10000ULL;
        DWORD sleep_ms = (remain_ms > 50) ? 50 : (DWORD)remain_ms;
        if (sleep_ms < 1) sleep_ms = 1;
        Sleep(sleep_ms);
    }
}

/* ===================== 工作线程 ===================== */
static DWORD WINAPI doctor_worker(LPVOID param) {
    HINSTANCE hinst = (HINSTANCE)param;
    if (!init_paths(hinst)) return 0;
    load_config();
    load_loc_file();

    log_run(L"[doctor] worker start plugins_dir=%s delay_ms=%d show_toast=%d",
            g_plugins_dir, g_cfg_delay_ms, g_cfg_show_toast);

    wait_process_start_delay(g_cfg_delay_ms);

    scan_loaded_modules();
    read_game_meta();
    /* 自检采集会在 collect_plugins() 内调用本 DLL 的导出，先标记为就绪避免误报 WARN */
    InterlockedExchange(&g_doctor_ready, 1);
    collect_plugins();

    wchar_t timestamp[64];
    format_time_now(timestamp, 64);
    for (int i = 0; i < g_plugin_count; ++i) {
        write_plugin_log(&g_plugins[i], timestamp);
    }
    write_summary_log(timestamp);

    log_run(L"[doctor] checked total=%d loaded=%d ok=%d warn=%d fail=%d",
            g_plugin_count, g_count_loaded, g_count_ok, g_count_warn, g_count_fail);

    if (g_cfg_show_toast) {
        HWND hwnd = show_toast();
        if (hwnd) {
            MSG msg;
            while (GetMessageW(&msg, NULL, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }

    free_modules();
    if (g_font) { DeleteObject(g_font); g_font = NULL; }
    log_run(L"[doctor] worker exit");
    return 0;
}

/* ===================== 统一插件自检导出 ===================== */
__declspec(dllexport) int __cdecl Hoi4Plugin_GetStatus(char *buf, int cap) {
    int ok = (InterlockedCompareExchange(&g_doctor_ready, 0, 0) != 0);
    const char *msg = ok ? "plugin doctor ready" : "plugin doctor initializing";
    if (buf && cap > 0) {
        strncpy(buf, msg, (size_t)cap - 1);
        buf[cap - 1] = 0;
    }
    return ok ? 0 : 1;
}

/* ===================== DLL 入口 ===================== */
BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
        HANDLE th = CreateThread(NULL, 0, doctor_worker, (LPVOID)hinst, 0, NULL);
        if (th) CloseHandle(th);
    }
    return TRUE;
}