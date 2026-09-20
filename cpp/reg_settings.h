// 注册表设置封装：开机自启（HKCU Run）+ 日志模式开关（HKCU\Software\KeyMapper）
// 纯 Win32 + 泛型键读写（键路径参数化，便于单元测试用临时键，不污染真实设置）
// 全部 static inline（自包含，可被 keymapper.cpp / unit_tests.cpp / selftest.cpp 共用）
#pragma once
#include <windows.h>
#include <string>

// ---- 键路径常量 ----
static const wchar_t* RUN_KEY_PATH = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* RUN_VALUE_NAME = L"KeyMapper";      // 开机自启值名
static const wchar_t* APP_SETTINGS_KEY = L"Software\\KeyMapper";  // 应用设置键
static const wchar_t* LOG_VALUE_NAME = L"LogEnabled";     // 日志模式开关（DWORD 1/0）

// ---- 泛型读写（供业务函数与单元测试共用） ----

static inline bool reg_get_sz(HKEY root, const wchar_t* subkey, const wchar_t* name,
                              std::wstring& out) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return false;
    wchar_t buf[1024] = {};
    DWORD sz = sizeof(buf), type = 0;
    LONG r = RegQueryValueExW(hk, name, NULL, &type, (LPBYTE)buf, &sz);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || !buf[0]) return false;
    out = buf;
    return true;
}

static inline bool reg_set_sz(HKEY root, const wchar_t* subkey, const wchar_t* name,
                              const std::wstring& val) {
    HKEY hk = NULL;
    LONG r = RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL);
    if (r != ERROR_SUCCESS) return false;
    r = RegSetValueExW(hk, name, 0, REG_SZ, (const BYTE*)val.c_str(),
                       (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hk);
    return r == ERROR_SUCCESS;
}

static inline bool reg_delete_value(HKEY root, const wchar_t* subkey, const wchar_t* name) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE, &hk) != ERROR_SUCCESS) return false;
    LONG r = RegDeleteValueW(hk, name);
    RegCloseKey(hk);
    // 值不存在（ERROR_FILE_NOT_FOUND）视为成功（幂等）
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

static inline bool reg_get_dword(HKEY root, const wchar_t* subkey, const wchar_t* name,
                                 DWORD& out, DWORD def) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) {
        out = def;
        return false;
    }
    DWORD sz = sizeof(out), type = 0;
    LONG r = RegQueryValueExW(hk, name, NULL, &type, (LPBYTE)&out, &sz);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS || type != REG_DWORD) {
        out = def;
        return false;
    }
    return true;
}

static inline bool reg_set_dword(HKEY root, const wchar_t* subkey, const wchar_t* name,
                                 DWORD v) {
    HKEY hk = NULL;
    LONG r = RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL);
    if (r != ERROR_SUCCESS) return false;
    r = RegSetValueExW(hk, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
    RegCloseKey(hk);
    return r == ERROR_SUCCESS;
}

// ---- 业务函数：开机自启 ----

// 当前 exe 的注册表自启命令行（带引号，防路径空格）
static inline std::wstring autostart_cmdline() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    return L"\"" + std::wstring(exe) + L"\"";
}

// 读取自启状态；成功时 out 填注册表原值（含引号）
static inline bool autostart_get(std::wstring* out) {
    std::wstring v;
    if (!reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, v)) return false;
    if (out) *out = v;
    return true;
}

// 设置/取消自启（HKCU，无需管理员权限）；on=false 时幂等（无值也返回 true）
static inline bool autostart_set(bool on) {
    if (on) return reg_set_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME,
                              autostart_cmdline());
    return reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
}

// 启动自检：Run 值存在但路径与当前 exe 不一致时更新为当前路径
// （覆盖 exe 被移动后自启失效；同时清除指向已不存在文件的无效值）
static inline void autostart_selfcheck() {
    std::wstring stored;
    if (!autostart_get(&stored)) return;  // 未设置，不动
    std::wstring cur = autostart_cmdline();
    if (stored != cur) autostart_set(true);  // 更新为当前 exe（保持用户自启意图）
}

// ---- 业务函数：日志模式 ----

static inline bool log_mode_get() {
    DWORD v = 0;
    reg_get_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME, v, 0);
    return v != 0;
}

static inline bool log_mode_set(bool on) {
    return reg_set_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME, on ? 1 : 0);
}
