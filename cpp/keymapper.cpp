// KeyMapper v5 - 按键映射器（C++ / Win32 重写版）
// 功能与 Python v4 版一一对应：
//   低级键盘钩子拦截 + SendInput 注入、修饰键引用计数、注入防递归、
//   config.json 同目录配置（兼容旧格式）、单实例、启动音效、托盘、深浅色跟随
// 注意：不使用 WIN32_LEAN_AND_MEAN，UIA 头需要完整的 COM/RPC 定义
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <oleauto.h>
#include <objbase.h>  // CoInitializeEx（UIA 需要 COM 初始化）
#include <uiautomationclient.h>
#include <uiautomationcore.h>
#include <UIAutomationCoreApi.h>

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <cstdarg>
#include <algorithm>

#include "json.h"
#include "key_table.h"
#include "hook_logic.h"
#include "mapping.h"
#include "reg_settings.h"

// ---- 资源 ID ----
#define IDI_APP_LIGHT 100
#define IDI_APP_DARK 101
#define IDR_WAV 102
#define IDD_EDIT 103
#define IDD_CAPTURE 104

#define IDC_SRC_COMBO 1001
#define IDC_DST_COMBO 1002
#define IDC_SRC_INPUT 1003
#define IDC_DST_INPUT 1004
#define IDC_RADIO_KEY 1005
#define IDC_RADIO_PROG 1006
#define IDC_PROG_PATH 1007
#define IDC_PROG_BROWSE 1008
#define IDC_SRC_TXT 1009
#define IDC_DST_TXT 1010
#define IDC_SRC_LABEL 1011
#define IDC_DST_LABEL 1012
#define IDC_PROG_LABEL 1013
#define IDC_CAPTURE_TXT 1014
// 对话框按钮使用标准 IDOK/IDCANCEL，保证 ESC/回车等标准对话框语义
#define IDC_OK IDOK
#define IDC_CANCEL IDCANCEL
#define IDC_LIST 2001
#define IDC_ADD 2002

#define WM_TRAYICON (WM_APP + 1)
#define WM_HIDE_WINDOW (WM_APP + 2)
#define WM_GET_FOCUS (WM_APP + 3)  // 自动化测试：返回当前线程焦点窗口
#define WM_LISTEN_DONE (WM_APP + 5)  // 按键监听结束通知（发给捕获框）
#define WM_CAPTURE_DONE (WM_APP + 6)  // 捕获结束通知（发给编辑对话框）
#define IDM_SHOW 4001
#define IDM_QUIT 4002
#define IDM_AUTOSTART 4003  // 托盘菜单：开机自动启动
#define IDM_LOGMODE 4004    // 托盘菜单：日志模式

// 长按 ESC 取消监听的阈值（毫秒）
#define LISTEN_ESC_MS 800

static const wchar_t* APP_NAME = L"按键映射器";
static const wchar_t* MUTEX_NAME = L"KeyMapper_v5_SingleInstance_Mutex";
static const wchar_t* MAIN_CLASS = L"KeyMapperMainWnd";

static HINSTANCE g_hInst = NULL;
static HWND g_hMain = NULL;
static HWND g_hList = NULL;
static HWND g_hAdd = NULL;
static HHOOK g_hook = NULL;
static HookState g_hook_state;
static bool g_dark = false;
static bool g_balloon_shown = false;
static int g_scale = 100;  // DPI 百分比
static HBRUSH g_brDark = NULL;
static bool g_dbg = false;  // 调试日志开关（环境变量 KEYMAPPER_DEBUG=1）
static HFONT g_font = NULL;  // 界面字体（WM_DESTROY 时释放）
static HWND g_hAnnounce = NULL;  // 无障碍播报隐藏控件（读屏兼容通道）

// ---- 按键监听状态（点击"按键输入"后，钩子回调进入记录模式） ----
static bool g_listen = false;                 // 监听模式开关（监听时暂停映射）
static HWND g_listen_dlg = NULL;              // 监听所属对话框
static int g_listen_target = 0;               // 0=记录源按键, 1=记录目标按键
static std::unordered_set<uint32_t> g_listen_held;          // 当前按住
static std::unordered_set<uint32_t> g_listen_pressed_all;   // 本次按过
static uint32_t g_listen_last_main = 0;                    // 最后按下的主键（候选）
static ULONGLONG g_esc_down_tick = 0;                      // ESC 按下时刻（长按取消）
// 长按 ESC 取消捕获后，吞掉残余的 ESC 键事件（防止 ESC 继续传给系统，
// 导致新建/编辑对话框、主界面被顺着一层层关闭）
static bool g_swallow_esc = false;
static ULONGLONG g_swallow_esc_tick = 0;
// 监听结果（记录完成时写入，对话框读取）
static std::vector<int> g_listen_result_mods;
static int g_listen_result_main = 0;
static bool g_listen_result_cancelled = false;

// ---- 程序动作路径表（program_id -> 路径，update_hook 时重建） ----
static std::vector<std::wstring> g_program_paths;

// ---- 工具函数 ----

static std::wstring u8_to_w(const char* s) {
    if (!s || !*s) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

static int scale_px(int v) { return v * g_scale / 100; }

static std::wstring exe_dir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, buf, MAX_PATH);
    std::wstring p = buf;
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : p.substr(0, pos);
}

static std::wstring config_path() {
    return exe_dir() + L"\\config.json";
}

static void dbg_log(const wchar_t* fmt, ...) {
    if (!g_dbg) return;
    wchar_t buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    // _wfsopen(_SH_DENYNO)：允许其他进程同时读/写日志文件，
    // 避免外部读取（如自动化测试轮询日志）时共享冲突导致本次写入丢失
    FILE* f = _wfsopen((exe_dir() + L"\\keymapper_debug.log").c_str(), L"a, ccs=UTF-8", _SH_DENYNO);
    if (f) {
        // 防日志无限增长：超过 2MB 停止追加
        if (_ftelli64(f) < 2 * 1024 * 1024)
            fwprintf(f, L"%s\n", buf);
        fclose(f);
    }
}

static bool is_dark_mode() {
    HKEY hk = NULL;
    DWORD v = 1, sz = sizeof(v);
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &hk) == ERROR_SUCCESS) {
        if (RegQueryValueExW(hk, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&v, &sz) != ERROR_SUCCESS)
            v = 1;
        RegCloseKey(hk);
    }
    return v == 0;
}

static std::wstring key_display(uint32_t vk) {
    const char* name = key_name(vk);
    if (name) return u8_to_w(name);
    wchar_t buf[32];
    wsprintfW(buf, L"未知按键(0x%02X)", vk);
    return buf;
}

// ---- 配置 ----

static std::vector<Mapping> load_config(const std::wstring& path) {
    std::vector<Mapping> out;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return out;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        return out;
    }
    std::string text((size_t)size.QuadPart, '\0');
    DWORD read = 0;
    BOOL ok = ReadFile(h, &text[0], (DWORD)size.QuadPart, &read, NULL);
    CloseHandle(h);
    if (!ok) return out;
    return parse_mappings_text(text);
}

static bool save_config(const std::wstring& path, const std::vector<Mapping>& mappings) {
    std::string text = stringify_mappings(mappings);
    // 原子写入：先写临时文件再替换，避免写一半崩溃损坏原配置
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, text.data(), (DWORD)text.size(), &written, NULL);
    CloseHandle(h);
    if (!ok || written != text.size()) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

// 构建钩子状态机动作列表（仅启用项），并同步程序路径表（program_id 索引）
static std::vector<ActionMapping> build_actions(const std::vector<Mapping>& all) {
    g_program_paths.clear();
    std::vector<ActionMapping> acts;
    for (const auto& mp : all) {
        if (!mp.enabled) continue;
        ActionMapping a;
        for (int m : mp.source_mods) a.src_mods.push_back((uint32_t)m);
        std::sort(a.src_mods.begin(), a.src_mods.end());
        a.src_vk = (uint32_t)mp.source_vk;
        if (mp.target_is_program) {
            a.is_program = true;
            a.program_id = (int)g_program_paths.size();
            g_program_paths.push_back(mp.target_program);
        } else {
            for (int m : mp.target_mods) a.tgt_mods.push_back((uint32_t)m);
            std::sort(a.tgt_mods.begin(), a.tgt_mods.end());
            a.tgt_vk = (uint32_t)mp.target_vk;
        }
        acts.push_back(a);
    }
    return acts;
}

// ---- 键盘钩子 ----

// 媒体/启动/浏览器键：无标准 VK->VSC 映射（MapVirtualKey 返回 0），
// 仅用 wVk 方式 SendInput 注入在部分 Windows（含 Win10/Win11 部分机器）上无效。
// 这些键的硬件扫描码都是 E0 前缀扩展码，注入时用
// KEYEVENTF_SCANCODE | KEYEVENTF_EXTENDEDKEY + 低字节扫描码（与 AHK 等一致）。
struct MediaScan { uint32_t vk; uint16_t scan; };
static const MediaScan MEDIA_SCANS[] = {
    { VK_VOLUME_MUTE, 0x20 }, { VK_VOLUME_DOWN, 0x2E }, { VK_VOLUME_UP, 0x30 },
    { VK_MEDIA_NEXT_TRACK, 0x19 }, { VK_MEDIA_PREV_TRACK, 0x10 },
    { VK_MEDIA_STOP, 0x24 }, { VK_MEDIA_PLAY_PAUSE, 0x22 },
    { VK_LAUNCH_MAIL, 0x6C }, { VK_LAUNCH_MEDIA_SELECT, 0x6D },
    { VK_LAUNCH_APP1, 0x6B }, { VK_LAUNCH_APP2, 0x21 },
    { VK_BROWSER_BACK, 0x6A }, { VK_BROWSER_FORWARD, 0x69 },
    { VK_BROWSER_REFRESH, 0x67 }, { VK_BROWSER_STOP, 0x68 },
    { VK_BROWSER_SEARCH, 0x65 }, { VK_BROWSER_FAVORITES, 0x66 },
    { VK_BROWSER_HOME, 0x32 },
};

static uint16_t media_scan(uint32_t vk) {
    for (size_t i = 0; i < sizeof(MEDIA_SCANS) / sizeof(MEDIA_SCANS[0]); i++)
        if (MEDIA_SCANS[i].vk == vk) return MEDIA_SCANS[i].scan;
    return 0;
}

static void inject_key(uint32_t vk, bool is_up, void* ctx) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.dwExtraInfo = KEYMAPPER_INJECT_MAGIC;  // 标记自身注入（防递归只跳过自己的）
    uint16_t mscan = media_scan(vk);
    if (mscan) {
        // 媒体/启动/浏览器键：用 E0 前缀扩展扫描码注入（wVk 方式在部分系统无效）
        in.ki.wVk = 0;
        in.ki.wScan = mscan;
        in.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_EXTENDEDKEY;
        if (is_up) in.ki.dwFlags |= KEYEVENTF_KEYUP;
    } else {
        in.ki.wVk = (WORD)vk;
        in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        in.ki.dwFlags = is_up ? KEYEVENTF_KEYUP : 0;
        if (vk_in(EXTENDED_KEYS, EXTENDED_KEYS_COUNT, vk))
            in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    SendInput(1, &in, sizeof(in));
}

// 打开程序动作回调（program_id 索引 g_program_paths）
static void run_program_cb(int id, void* ctx) {
    (void)ctx;
    if (id < 0 || id >= (int)g_program_paths.size()) return;
    const std::wstring& path = g_program_paths[(size_t)id];
    if (path.empty()) return;
    ShellExecuteW(NULL, L"open", path.c_str(), NULL, NULL, SW_SHOWNORMAL);
}

// 监听模式按键事件（钩子回调转发；记录单键/组合，全部松开后通知捕获框）
static bool listen_key_event(uint32_t vk, uint32_t flags) {
    bool is_up = (flags & 0x80) != 0;
    // 不区分注入事件：监听期间本程序不注入任何按键，注入的按键（如自动化
    // 测试 SendInput）也应被记录
    if (is_up) {
        g_listen_held.erase(vk);
        if (vk == VK_ESCAPE && g_esc_down_tick) {
            ULONGLONG held = GetTickCount64() - g_esc_down_tick;
            g_esc_down_tick = 0;
            if (held >= LISTEN_ESC_MS) {
                // 长按 ESC：取消，不记录
                g_listen_result_cancelled = true;
                g_listen_pressed_all.clear();
                g_listen_held.clear();
                g_listen_last_main = 0;
                PostMessageW(g_listen_dlg, WM_LISTEN_DONE, 0, 0);
                return false;
            }
            // 短按 ESC：记录 ESC 为主键
            if (g_listen_last_main == 0) g_listen_last_main = VK_ESCAPE;
        }
        // 全部松开 -> 记录完成
        if (g_listen_held.empty() && !g_listen_pressed_all.empty()) {
            std::vector<int> mods;
            for (uint32_t k : g_listen_pressed_all)
                if (vk_in(MODIFIER_KEYS, MODIFIER_KEYS_COUNT, k) && k != VK_ESCAPE)
                    mods.push_back((int)k);
            // 主键 = 最后按下的非修饰键；若只按了修饰键（如单独按左Shift），
            // 该键作为主键而非修饰键，避免出现"左Shift+左Shift"的重复组合
            uint32_t main_key = g_listen_last_main;
            if (main_key && vk_in(MODIFIER_KEYS, MODIFIER_KEYS_COUNT, main_key)) {
                mods.erase(std::remove(mods.begin(), mods.end(), (int)main_key), mods.end());
            }
            std::sort(mods.begin(), mods.end());
            g_listen_result_mods = mods;
            g_listen_result_main = (int)main_key;
            if (g_listen_result_main == 0 && !g_listen_pressed_all.empty())
                g_listen_result_main = (int)*g_listen_pressed_all.begin();
            g_listen_result_cancelled = false;
            g_listen_pressed_all.clear();
            g_listen_last_main = 0;
            PostMessageW(g_listen_dlg, WM_LISTEN_DONE, 0, 0);
        }
        return false;
    }
    // keydown
    if (vk == VK_ESCAPE) g_esc_down_tick = GetTickCount64();
    g_listen_held.insert(vk);
    g_listen_pressed_all.insert(vk);
    if (!vk_in(MODIFIER_KEYS, MODIFIER_KEYS_COUNT, vk)) g_listen_last_main = vk;
    else if (g_listen_last_main == 0) g_listen_last_main = vk;
    return false;  // 监听不拦截按键
}

static LRESULT CALLBACK HookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        KBDLLHOOKSTRUCT* kbd = (KBDLLHOOKSTRUCT*)lParam;
        if (g_dbg)
            dbg_log(L"hook in: vk=%u(0x%02X) flags=%02X", kbd->vkCode, kbd->vkCode, kbd->flags);
        // 长按 ESC 取消捕获后：吞掉残余的 ESC 按下/重复键（防止 ESC 继续传给系统
        // 导致编辑框/主界面连锁关闭）；但 ESC 松开键必须放行——
        // 若吞掉 keyup，系统按键状态会卡在"按下"，GetAsyncKeyState(ESC) 恒为真，
        // 导致下次按键输入一打开就被定时器误判为长按而立即取消。
        // keyup 到达编辑框/列表无害（它们都不处理 ESC 的 keyup）。
        if (g_swallow_esc) {
            if (kbd->vkCode == VK_ESCAPE) {
                if (kbd->flags & 0x80) {  // ESC 松开：结束吞并并放行
                    g_swallow_esc = false;
                    g_swallow_esc_tick = 0;
                    return CallNextHookEx(NULL, nCode, wParam, lParam);
                }
                return 1;  // 吞掉按下/自动重复
            }
            // 仅真实（非注入）的其他键按下才解除吞并；
            // 注入键（如抢回前台时注入的 Alt）不解除，否则长按 ESC 的
            // 残余重复键可能漏到编辑框再次触发关闭
            if (!(kbd->flags & 0x80) && !(kbd->flags & 0x10)) {
                g_swallow_esc = false;
                g_swallow_esc_tick = 0;
            } else if (GetTickCount64() - g_swallow_esc_tick > 2000) {
                g_swallow_esc = false;  // 超时兜底（防止标志永久卡住）
                g_swallow_esc_tick = 0;
            }
        }
        if (g_listen) {
            listen_key_event(kbd->vkCode, kbd->flags);
            return CallNextHookEx(NULL, nCode, wParam, lParam);  // 监听不拦截
        }
        // 自己注入的事件（dwExtraInfo 带 MAGIC）：直接放行，不参与映射（防递归）
        if (kbd->dwExtraInfo == KEYMAPPER_INJECT_MAGIC)
            return CallNextHookEx(NULL, nCode, wParam, lParam);
        bool consumed = g_hook_state.handle_full(kbd->vkCode, kbd->flags,
                                                 EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                                                 MODIFIER_KEYS, MODIFIER_KEYS_COUNT,
                                                 inject_key, run_program_cb, nullptr,
                                                 (uintptr_t)kbd->dwExtraInfo);
        if (g_dbg)
            dbg_log(L"hook out: vk=%u consumed=%d", kbd->vkCode, consumed ? 1 : 0);
        if (consumed) return 1;
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

static bool install_hook() {
    if (g_hook) return true;
    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, HookProc, g_hInst, 0);
    return g_hook != NULL;
}

static void uninstall_hook() {
    if (g_hook) {
        UnhookWindowsHookEx(g_hook);
        g_hook = NULL;
    }
    g_hook_state.pressed.clear();
    g_hook_state.active_srcs.clear();
    g_hook_state.mod_count.clear();
}

static void update_hook() {
    auto acts = build_actions(load_config(config_path()));
    if (g_dbg) {
        dbg_log(L"update_hook: %zu mappings loaded", acts.size());
        for (size_t i = 0; i < acts.size(); i++)
            dbg_log(L"  [%zu] src_vk=%u src_mods=%zu tgt_vk=%u tgt_mods=%zu prog=%d",
                    i, acts[i].src_vk, acts[i].src_mods.size(),
                    acts[i].tgt_vk, acts[i].tgt_mods.size(), acts[i].is_program ? 1 : 0);
    }
    g_hook_state.set_mappings_actions(std::move(acts));
}

// ---- 界面逻辑 ----

// 组合键显示文本，如 "左Shift+左Win+F23"；单键只显示键名
static std::wstring combo_display(const std::vector<int>& mods, int vk) {
    std::wstring s;
    for (int m : mods) {
        if (!s.empty()) s += L"+";
        s += key_display((uint32_t)m);
    }
    if (vk) {
        if (!s.empty()) s += L"+";
        s += key_display((uint32_t)vk);
    }
    return s;
}

static void refresh_list(HWND list) {
    ListView_DeleteAllItems(list);
    std::vector<Mapping> mappings = load_config(config_path());
    if (mappings.empty()) {
        LVITEMW item = {};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = 0;
        item.pszText = (LPWSTR)L"无内容";
        item.lParam = -1;
        ListView_InsertItem(list, &item);
        return;
    }
    for (size_t i = 0; i < mappings.size(); i++) {
        std::wstring src = combo_display(mappings[i].source_mods, mappings[i].source_vk);
        std::wstring tgt;
        if (mappings[i].target_is_program)
            tgt = L"打开: " + mappings[i].target_program;
        else
            tgt = combo_display(mappings[i].target_mods, mappings[i].target_vk);
        std::wstring text = L"  " + src + L"  \u2192  " + tgt
                          + L"      [" + (mappings[i].enabled ? L"已启用" : L"已停用") + L"]";
        LVITEMW item = {};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = (int)i;
        item.pszText = &text[0];
        item.lParam = (LPARAM)i;
        ListView_InsertItem(list, &item);
    }
}

static void show_main_window(HWND hwnd) {
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(g_hList);
}

static void hide_main_window(HWND hwnd) {
    ShowWindow(hwnd, SW_HIDE);
}

// ---- 新增/编辑对话框 ----

struct EditCtx {
    bool edit_mode = false;
    int src_vk = 0;
    std::vector<int> src_mods;
    int tgt_vk = 0;
    std::vector<int> tgt_mods;
    bool tgt_is_program = false;
    std::wstring tgt_program;
    std::unordered_set<int>* used_sources = nullptr;
    bool ok = false;
    int listen_target = 0;  // 0=无监听, 1=监听源, 2=监听目标
    INT_PTR dialog_result = -1;  // 自建模态循环的返回结果
};

static void fill_combo(HWND combo) {
    SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"请选择");
    for (size_t i = 0; i < COMBO_NAMES_COUNT; i++)
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)u8_to_w(COMBO_NAMES[i]).c_str());
}

static void select_combo_name(HWND combo, uint32_t vk) {
    const char* name = key_name(vk);
    if (!name) return;
    std::wstring wname = u8_to_w(name);
    LRESULT idx = SendMessageW(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)wname.c_str());
    if (idx != CB_ERR) SendMessageW(combo, CB_SETCURSEL, idx, 0);
}

static int combo_selected_vk(HWND combo) {
    LRESULT idx = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    if (idx == CB_ERR || idx == 0) return 0;  // 0 = 请选择
    return (int)key_vk(COMBO_NAMES[idx - 1]);
}

// UIA 无障碍通知（读屏提示）
// 双通道：UIA Notification 事件 + MSAA EVENT_SYSTEM_ALERT（兼容 NVDA/争渡/保益等）
// 注意：处理模式用 ImportantAll —— ImportantMostRecent 会合并相同/较次要通知，
// 导致 5 秒循环的相同提示文本可能被读屏只播报一次
static void uia_notify(HWND hwnd, const wchar_t* text) {
    if (!hwnd || !IsWindow(hwnd) || !text) return;
    dbg_log(L"uia_notify to=%p text=%ls", (void*)hwnd, text);
    // 通道 1：UIA Notification 事件
    IRawElementProviderSimple* provider = NULL;
    if (UiaHostProviderFromHwnd(hwnd, &provider) == S_OK && provider) {
        BSTR btext = SysAllocString(text);
        BSTR bapp = SysAllocString(L"KeyMapper");
        if (btext && bapp) {
            UiaRaiseNotificationEvent(provider, NotificationKind_ActionCompleted,
                                      NotificationProcessing_ImportantAll,
                                      btext, bapp);
        }
        if (btext) SysFreeString(btext);
        if (bapp) SysFreeString(bapp);
        provider->Release();
    }
    // 通道 2：MSAA 系统警报（隐藏播报控件，读屏读取其文本）
    HWND ann = g_hAnnounce;
    if (!ann || !IsWindow(ann)) return;
    SetWindowTextW(ann, text);
    NotifyWinEvent(EVENT_SYSTEM_ALERT, ann, OBJID_CLIENT, CHILDID_SELF);
}

// 进入按键监听模式（点击"按键输入"后，挂在捕获弹框上）
static void start_listen(HWND hDlg, int target) {
    g_listen = true;
    g_listen_dlg = hDlg;
    g_listen_target = target;
    g_listen_held.clear();
    g_listen_pressed_all.clear();
    g_listen_last_main = 0;
    g_esc_down_tick = 0;
    g_swallow_esc = false;
    g_swallow_esc_tick = 0;
    g_listen_result_mods.clear();
    g_listen_result_main = 0;
    g_listen_result_cancelled = false;
    // 每 5 秒循环 UIA 提示；ESC 定时器用于长按取消检测
    SetTimer(hDlg, 1, 5000, NULL);
    SetTimer(hDlg, 2, LISTEN_ESC_MS, NULL);
    uia_notify(hDlg, L"请直接按键输入，取消请长按ESC键");
    dbg_log(L"start_listen target=%d", target);
}

static void stop_listen(HWND hDlg) {
    KillTimer(hDlg, 1);
    KillTimer(hDlg, 2);
    g_listen = false;
    g_listen_dlg = NULL;
    dbg_log(L"stop_listen");
}

// 抢回前台（绕过 Windows 前台锁定）：
// Alt 键技巧 + SetForegroundWindow + SetActiveWindow + BringWindowToTop
static void force_foreground(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = VK_MENU;
    in.ki.dwExtraInfo = KEYMAPPER_INJECT_MAGIC;  // 标记自身注入，避免被映射误处理
    SendInput(1, &in, sizeof(in));
    in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(in));
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    BringWindowToTop(hwnd);
}

// ---- 按键捕获弹框（点击"按键输入"后弹出的独立窗口） ----

static INT_PTR CALLBACK CaptureProc(HWND hDlg, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG: {
        int target = (int)lp;  // 1=监听源, 2=监听目标
        ShowWindow(hDlg, SW_SHOW);
        UpdateWindow(hDlg);
        // 绕过前台锁定，确保捕获框成为前台窗口（否则收不到真实键盘输入）
        keybd_event(VK_MENU, 0, 0, 0);
        keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
        SetForegroundWindow(hDlg);
        SetFocus(hDlg);
        start_listen(hDlg, target);
        dbg_log(L"CaptureProc init target=%d", target);
        return TRUE;
    }
    case WM_TIMER:
        if (wp == 1 && g_listen && g_listen_dlg == hDlg) {
            // 每 5 秒循环 UIA 提示
            uia_notify(hDlg, L"请直接按键输入，取消请长按ESC键");
            return TRUE;
        }
        if (wp == 2 && g_listen && g_listen_dlg == hDlg) {
            // 长按 ESC 检测（定时轮询，ESC 按住未松开时取消）
            if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
                g_listen_result_cancelled = true;
                g_listen_pressed_all.clear();
                g_listen_held.clear();
                g_listen_last_main = 0;
                g_esc_down_tick = 0;
                // ESC 仍按住：置位吞并标志，吞掉后续自动重复与松开事件，
                // 防止 ESC 传给系统导致编辑框/主界面连锁关闭
                g_swallow_esc = true;
                g_swallow_esc_tick = GetTickCount64();
                PostMessageW(hDlg, WM_LISTEN_DONE, 0, 0);
            }
            return TRUE;
        }
        break;
    case WM_LISTEN_DONE: {
        stop_listen(hDlg);
        HWND parent = GetParent(hDlg);
        // 捕获框可见且在前台，此处播报结果读屏最可靠
        if (g_listen_result_cancelled)
            uia_notify(hDlg, L"已取消");
        else if (g_listen_result_main != 0)
            uia_notify(hDlg, g_listen_result_mods.empty() ? L"已记录按键" : L"已记录组合键");
        dbg_log(L"capture done: cancelled=%d main=%d mods=%zu",
                g_listen_result_cancelled ? 1 : 0, g_listen_result_main,
                g_listen_result_mods.size());
        // 关键：销毁捕获框前先把焦点还给编辑框。此刻编辑框与主窗口均被禁用，
        // 若直接销毁捕获框，焦点会悬空落到桌面/其他窗口（Win11 上表现为
        // 整个程序切到后台，只能 Alt+Tab 切回）。先恢复编辑框可用并抢回前台。
        if (IsWindow(parent)) {
            EnableWindow(parent, TRUE);
            force_foreground(parent);
        }
        PostMessageW(parent, WM_CAPTURE_DONE, 0, 0);
        DestroyWindow(hDlg);
        return TRUE;
    }
    case WM_CLOSE:
        // 点 X / Alt+F4：等同长按 ESC 取消
        if (g_listen && g_listen_dlg == hDlg) {
            g_listen_result_cancelled = true;
            g_listen_pressed_all.clear();
            g_listen_held.clear();
            g_listen_last_main = 0;
            g_esc_down_tick = 0;
            PostMessageW(hDlg, WM_LISTEN_DONE, 0, 0);
        }
        return TRUE;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
        return TRUE;  // 吞掉所有按键：LL 钩子负责记录，防止默认处理干扰
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORDLG: {
        if (g_dark && g_brDark) {
            HDC hdc = (HDC)wp;
            SetTextColor(hdc, RGB(230, 230, 230));
            SetBkColor(hdc, RGB(32, 32, 32));
            return (INT_PTR)g_brDark;
        }
        break;
    }
    }
    return FALSE;
}

// 打开按键捕获弹框（模态于编辑框：禁用编辑框，捕获完成/取消后恢复）
static void open_capture(HWND hDlg, int target) {
    EnableWindow(hDlg, FALSE);
    HWND hCap = CreateDialogParamW(g_hInst, MAKEINTRESOURCEW(IDD_CAPTURE), hDlg,
                                   CaptureProc, (LPARAM)target);
    if (!hCap) {
        dbg_log(L"open_capture: CreateDialogParam failed err=%lu", GetLastError());
        EnableWindow(hDlg, TRUE);
        SetFocus(hDlg);
        return;
    }
    // 捕获框为模型式弹框：本线程消息循环继续运行（编辑框已禁用），
    // WM_LISTEN_DONE 到达时捕获框自行销毁并通知编辑框（WM_CAPTURE_DONE）
    dbg_log(L"open_capture ok target=%d", target);
}

// 根据 ctx 刷新源/目标区显示（下拉框、组合文本、单选显隐）
static void refresh_edit_ui(HWND hDlg, EditCtx* ctx) {
    HWND src = GetDlgItem(hDlg, IDC_SRC_COMBO);
    HWND dst = GetDlgItem(hDlg, IDC_DST_COMBO);
    HWND srcTxt = GetDlgItem(hDlg, IDC_SRC_TXT);
    HWND dstTxt = GetDlgItem(hDlg, IDC_DST_TXT);
    // 源
    if (ctx->src_mods.empty()) {
        select_combo_name(src, (uint32_t)ctx->src_vk);
        SetWindowTextW(srcTxt, L"");
    } else {
        SendMessageW(src, CB_SETCURSEL, 0, 0);  // 组合键：下拉框空白
        SetWindowTextW(srcTxt, combo_display(ctx->src_mods, ctx->src_vk).c_str());
    }
    // 按键输入按钮的无障碍文本：组合键时附加组合文本（读屏可听到记录了哪个组合），
    // 如"按键输入-左Shift+左Win+F23"；单键时保持"按键输入"（下拉框已同步显示）
    std::wstring srcBtn = L"按键输入";
    if (!ctx->src_mods.empty())
        srcBtn += L"-" + combo_display(ctx->src_mods, ctx->src_vk);
    SetWindowTextW(GetDlgItem(hDlg, IDC_SRC_INPUT), srcBtn.c_str());
    // 目标区显隐
    int show_key = ctx->tgt_is_program ? SW_HIDE : SW_SHOW;
    int show_prog = ctx->tgt_is_program ? SW_SHOW : SW_HIDE;
    ShowWindow(GetDlgItem(hDlg, IDC_DST_LABEL), show_key);
    ShowWindow(dst, show_key);
    ShowWindow(GetDlgItem(hDlg, IDC_DST_INPUT), show_key);
    ShowWindow(dstTxt, show_key);
    ShowWindow(GetDlgItem(hDlg, IDC_PROG_LABEL), show_prog);
    ShowWindow(GetDlgItem(hDlg, IDC_PROG_PATH), show_prog);
    ShowWindow(GetDlgItem(hDlg, IDC_PROG_BROWSE), show_prog);
    // 目标值
    if (!ctx->tgt_is_program) {
        if (ctx->tgt_mods.empty()) {
            select_combo_name(dst, (uint32_t)ctx->tgt_vk);
            SetWindowTextW(dstTxt, L"");
        } else {
            SendMessageW(dst, CB_SETCURSEL, 0, 0);
            SetWindowTextW(dstTxt, combo_display(ctx->tgt_mods, ctx->tgt_vk).c_str());
        }
        // 目标按键输入按钮无障碍文本（组合键时附加）
        std::wstring dstBtn = L"按键输入";
        if (!ctx->tgt_mods.empty())
            dstBtn += L"-" + combo_display(ctx->tgt_mods, ctx->tgt_vk);
        SetWindowTextW(GetDlgItem(hDlg, IDC_DST_INPUT), dstBtn.c_str());
    }
    CheckRadioButton(hDlg, IDC_RADIO_KEY, IDC_RADIO_PROG,
                     ctx->tgt_is_program ? IDC_RADIO_PROG : IDC_RADIO_KEY);
}

static INT_PTR CALLBACK EditProc(HWND hDlg, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG: {
        EditCtx* ctx = (EditCtx*)lp;
        SetWindowLongPtrW(hDlg, DWLP_USER, (LONG_PTR)ctx);
        SetWindowTextW(hDlg, ctx->edit_mode ? L"编辑映射" : L"新增映射");
        dbg_log(L"EditProc WM_INITDIALOG edit_mode=%d", ctx->edit_mode ? 1 : 0);
        fill_combo(GetDlgItem(hDlg, IDC_SRC_COMBO));
        fill_combo(GetDlgItem(hDlg, IDC_DST_COMBO));
        refresh_edit_ui(hDlg, ctx);
        return TRUE;
    }
    case WM_CAPTURE_DONE: {
        // 捕获弹框已关闭：应用监听结果并恢复编辑框（WM_LISTEN_DONE 已恢复可用并抢前台，
        // 这里幂等再执行一次，并聚焦到相关控件）
        EditCtx* ctx = (EditCtx*)GetWindowLongPtrW(hDlg, DWLP_USER);
        EnableWindow(hDlg, TRUE);
        force_foreground(hDlg);
        if (!g_listen_result_cancelled && g_listen_result_main != 0) {
            if (g_listen_target == 1) {
                ctx->src_vk = g_listen_result_main;
                ctx->src_mods = g_listen_result_mods;
            } else if (g_listen_target == 2) {
                ctx->tgt_vk = g_listen_result_main;
                ctx->tgt_mods = g_listen_result_mods;
                ctx->tgt_is_program = false;  // 按键输入 -> 切回按键映射模式
            }
            refresh_edit_ui(hDlg, ctx);
        }
        // 焦点回到相关控件（源组合框 / 目标组合框或程序路径）
        HWND f = (g_listen_target == 1) ? GetDlgItem(hDlg, IDC_SRC_COMBO)
                : (ctx->tgt_is_program ? GetDlgItem(hDlg, IDC_PROG_PATH)
                                       : GetDlgItem(hDlg, IDC_DST_COMBO));
        SetFocus(f);
        return TRUE;
    }
    case WM_COMMAND: {
        EditCtx* ctx = (EditCtx*)GetWindowLongPtrW(hDlg, DWLP_USER);
        int id = (int)LOWORD(wp);
        if (id == IDC_SRC_INPUT && HIWORD(wp) == BN_CLICKED) {
            open_capture(hDlg, 1);
            return TRUE;
        }
        if (id == IDC_DST_INPUT && HIWORD(wp) == BN_CLICKED) {
            ctx->tgt_is_program = false;
            refresh_edit_ui(hDlg, ctx);
            open_capture(hDlg, 2);
            return TRUE;
        }
        if (id == IDC_RADIO_KEY && HIWORD(wp) == BN_CLICKED) {
            ctx->tgt_is_program = false;
            refresh_edit_ui(hDlg, ctx);
            return TRUE;
        }
        if (id == IDC_RADIO_PROG && HIWORD(wp) == BN_CLICKED) {
            ctx->tgt_is_program = true;
            refresh_edit_ui(hDlg, ctx);
            return TRUE;
        }
        if (id == IDC_PROG_BROWSE && HIWORD(wp) == BN_CLICKED) {
            wchar_t file[MAX_PATH] = L"";
            OPENFILENAMEW ofn = {};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hDlg;
            ofn.lpstrFile = file;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"所有文件\0*.*\0";
            ofn.nFilterIndex = 1;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn)) {
                SetWindowTextW(GetDlgItem(hDlg, IDC_PROG_PATH), file);
                ctx->tgt_program = file;
            }
            return TRUE;
        }
        if (id == IDC_OK && HIWORD(wp) == BN_CLICKED) {
            int s = combo_selected_vk(GetDlgItem(hDlg, IDC_SRC_COMBO));
            if (ctx->src_mods.empty()) {
                if (s == 0) {
                    MessageBoxW(hDlg, L"请选择或输入元按键。", L"提示", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                ctx->src_vk = s;
            }
            if (ctx->used_sources && ctx->used_sources->count(ctx->src_vk)) {
                std::wstring msg = L"该元按键「" + combo_display(ctx->src_mods, ctx->src_vk)
                                 + L"」已被其他条目使用，请选择其他按键。";
                MessageBoxW(hDlg, msg.c_str(), L"提示", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            if (ctx->tgt_is_program) {
                wchar_t buf[MAX_PATH] = L"";
                GetWindowTextW(GetDlgItem(hDlg, IDC_PROG_PATH), buf, MAX_PATH);
                ctx->tgt_program = buf;
                if (ctx->tgt_program.empty()) {
                    MessageBoxW(hDlg, L"请输入或浏览选择程序路径。", L"提示",
                                MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
            } else {
                int t = combo_selected_vk(GetDlgItem(hDlg, IDC_DST_COMBO));
                if (ctx->tgt_mods.empty()) {
                    if (t == 0) {
                        MessageBoxW(hDlg, L"请选择或输入目标按键。", L"提示",
                                    MB_OK | MB_ICONWARNING);
                        return TRUE;
                    }
                    ctx->tgt_vk = t;
                }
                if (!ctx->src_mods.empty() || !ctx->tgt_mods.empty()) {
                    // 组合键不允许完全相同的源/目标组合
                    if (ctx->src_mods == ctx->tgt_mods && ctx->src_vk == ctx->tgt_vk) {
                        MessageBoxW(hDlg, L"元按键和目标按键不能相同，请重新选择。", L"提示",
                                    MB_OK | MB_ICONWARNING);
                        return TRUE;
                    }
                } else if (ctx->src_vk == ctx->tgt_vk) {
                    MessageBoxW(hDlg, L"元按键和目标按键不能相同，请重新选择。", L"提示",
                                MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
            }
            ctx->ok = true;
            ctx->dialog_result = IDOK;
            DestroyWindow(hDlg);
            return TRUE;
        }
        if (id == IDC_CANCEL) {
            stop_listen(hDlg);
            ctx->dialog_result = IDCANCEL;
            DestroyWindow(hDlg);
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLOREDIT: {
        if (g_dark && g_brDark) {
            // 深色模式：背景用深色刷子，同时把文字颜色设为浅色，
            // 否则默认黑字在深底上无法辨认
            HDC hdc = (HDC)wp;
            SetTextColor(hdc, RGB(230, 230, 230));
            SetBkColor(hdc, RGB(32, 32, 32));
            return (INT_PTR)g_brDark;
        }
        break;
    }
    }
    return FALSE;
}

// 判断窗口是否为按钮（含按键输入/浏览/确认/取消/单选）
static bool is_button(HWND hwnd) {
    wchar_t cls[16] = {};
    if (!hwnd || !GetClassNameW(hwnd, cls, 16)) return false;
    return _wcsicmp(cls, L"Button") == 0;
}

// 自建模态对话框循环（替代 DialogBoxParam）：
//   - Tab 手动导航（实测 IsDialogMessage 的 Tab 在部分模板上不可靠）
//   - Enter：焦点在按钮上时直接激活该按钮（否则会被 IsDialogMessage 转成
//     默认按钮 IDOK，导致"按键输入/浏览"等按钮回车无效）
//   - 其余键盘（ESC/方向键）交给 IsDialogMessage
//   - EditProc 通过 DestroyWindow + ctx->dialog_result 结束
static INT_PTR run_dialog_loop(HWND hDlg, HWND owner, EditCtx* ctx) {
    if (owner && IsWindow(owner)) EnableWindow(owner, FALSE);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0 && IsWindow(hDlg)) {
        // Tab 手动导航（实测 IsDialogMessage 的 Tab 在部分模板上不可靠，优先手动处理）
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB) {
            HWND focus = GetFocus();
            HWND next = GetNextDlgTabItem(hDlg, focus,
                                          (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            if (next && next != focus) SetFocus(next);
            continue;
        }
        // 回车：焦点在按钮上时激活该按钮（含按键输入/浏览等），
        // 避免被 IsDialogMessage 转成默认按钮 IDOK
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
            HWND focus = GetFocus();
            if (is_button(focus)) {
                SendMessageW(focus, BM_CLICK, 0, 0);
                continue;
            }
        }
        // 忽略自动重复的 ESC：第一个 ESC 已关闭对话框（IsDialogMessage 转 IDCANCEL），
        // 长按产生的重复键不应再触发任何关闭逻辑（防连锁）
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && (msg.lParam & 0x40000000))
            continue;
        if (IsDialogMessageW(hDlg, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner && IsWindow(owner)) EnableWindow(owner, TRUE);
    return ctx->dialog_result;
}

static bool run_edit_dialog(HWND owner, bool edit_mode, Mapping& m,
                            const std::unordered_set<int>& used_sources) {
    EditCtx ctx;
    ctx.edit_mode = edit_mode;
    ctx.src_vk = m.source_vk;
    ctx.src_mods = m.source_mods;
    ctx.tgt_vk = m.target_vk;
    ctx.tgt_mods = m.target_mods;
    ctx.tgt_is_program = m.target_is_program;
    ctx.tgt_program = m.target_program;
    ctx.used_sources = const_cast<std::unordered_set<int>*>(&used_sources);
    HWND hDlg = CreateDialogParamW(g_hInst, MAKEINTRESOURCEW(IDD_EDIT), owner,
                                   EditProc, (LPARAM)&ctx);
    if (!hDlg) return false;
    ShowWindow(hDlg, SW_SHOW);
    UpdateWindow(hDlg);
    INT_PTR r = run_dialog_loop(hDlg, owner, &ctx);
    dbg_log(L"run_edit_dialog returned r=%lld", (long long)r);
    if (r == IDOK && ctx.ok) {
        m.source_vk = ctx.src_vk;
        m.source_mods = ctx.src_mods;
        m.target_vk = ctx.tgt_vk;
        m.target_mods = ctx.tgt_mods;
        m.target_is_program = ctx.tgt_is_program;
        m.target_program = ctx.tgt_program;
        return true;
    }
    return false;
}

// ---- 列表操作 ----

// 模态对话框关闭后 ListView 选中态可能被清除，这里恢复选中项
static void restore_selection(int keep) {
    int count = ListView_GetItemCount(g_hList);
    if (count <= 0) return;
    if (keep < 0 || keep >= count) keep = 0;
    ListView_SetItemState(g_hList, keep, LVIS_SELECTED | LVIS_FOCUSED,
                          LVIS_SELECTED | LVIS_FOCUSED);
}

static int selected_index(HWND list) {
    LRESULT idx = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (idx == -1) return -1;
    LVITEMW item = {};
    item.mask = LVIF_PARAM;
    item.iItem = (int)idx;
    if (!ListView_GetItem(list, &item)) return -1;
    return (int)item.lParam;
}

static void on_add(HWND hwnd) {
    std::vector<Mapping> mappings = load_config(config_path());
    std::unordered_set<int> used;
    for (const auto& m : mappings) used.insert(m.source_vk);
    int sel = selected_index(g_hList);
    Mapping m;
    m.enabled = true;
    if (run_edit_dialog(hwnd, false, m, used)) {
        mappings.push_back(m);
        if (!save_config(config_path(), mappings)) {
            MessageBoxW(hwnd, L"配置文件保存失败，请检查程序目录是否有写入权限。", L"错误",
                        MB_OK | MB_ICONERROR);
            SetFocus(g_hList);
            return;
        }
        refresh_list(g_hList);
        update_hook();
    }
    SetFocus(g_hList);  // 无论确认/取消，焦点回到列表
    restore_selection(sel);  // 恢复选中，保持键盘操作连续
    dbg_log(L"on_add done, focus=0x%p list=0x%p", (void*)GetFocus(), (void*)g_hList);
}

static void on_edit(HWND hwnd, int index) {
    std::vector<Mapping> mappings = load_config(config_path());
    if (index < 0 || index >= (int)mappings.size()) return;
    std::unordered_set<int> used;
    for (const auto& m : mappings)
        if (m.source_vk != mappings[index].source_vk) used.insert(m.source_vk);
    Mapping m = mappings[index];
    if (run_edit_dialog(hwnd, true, m, used)) {
        mappings[index] = m;
        if (!save_config(config_path(), mappings)) {
            MessageBoxW(hwnd, L"配置文件保存失败。", L"错误", MB_OK | MB_ICONERROR);
            SetFocus(g_hList);
            return;
        }
        refresh_list(g_hList);
        update_hook();
    }
    SetFocus(g_hList);  // 无论确认/取消，焦点回到列表
    restore_selection(index);  // 恢复选中（编辑后条目位置可能变化，优先原位置）
}

static void on_delete(HWND hwnd, int index) {
    dbg_log(L"on_delete enter index=%d", index);
    std::vector<Mapping> mappings = load_config(config_path());
    if (index < 0 || index >= (int)mappings.size()) return;
    int r = MessageBoxW(hwnd, L"是否删除此条目？", L"确认删除",
                        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
    dbg_log(L"on_delete msgbox result=%d", r);
    if (r != IDYES) {
        SetFocus(g_hList);  // 取消删除也要把焦点还给列表
        return;
    }
    mappings.erase(mappings.begin() + index);
    if (!save_config(config_path(), mappings)) {
        MessageBoxW(hwnd, L"配置文件保存失败。", L"错误", MB_OK | MB_ICONERROR);
        SetFocus(g_hList);
        return;
    }
    refresh_list(g_hList);
    update_hook();
    // 删除确认框会夺走焦点，删除后必须把键盘焦点还给列表并恢复选中
    // （优先选原位置的下一个条目，删到末尾则选最后一项）
    int count = (int)mappings.size();
    SetFocus(g_hList);
    if (count > 0) {
        int sel = (index < count) ? index : count - 1;
        restore_selection(sel);
    }
}

static void on_toggle(HWND hwnd, int index) {
    std::vector<Mapping> mappings = load_config(config_path());
    if (index < 0 || index >= (int)mappings.size()) return;
    mappings[index].enabled = !mappings[index].enabled;
    if (!save_config(config_path(), mappings)) {
        MessageBoxW(hwnd, L"配置文件保存失败。", L"错误", MB_OK | MB_ICONERROR);
        return;
    }
    refresh_list(g_hList);
    update_hook();
}

static void show_context_menu(HWND hwnd, int index, int x, int y) {
    std::vector<Mapping> mappings = load_config(config_path());
    if (index < 0 || index >= (int)mappings.size()) return;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"编辑");
    AppendMenuW(menu, MF_STRING, 2, L"删除");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 3, mappings[index].enabled ? L"停用" : L"启用");
    int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, x, y, 0, hwnd, NULL);
    DestroyMenu(menu);
    if (cmd == 1) on_edit(hwnd, index);
    else if (cmd == 2) on_delete(hwnd, index);
    else if (cmd == 3) on_toggle(hwnd, index);
}

// ---- 托盘 ----

// 启动音效：PlaySound 的 SND_RESOURCE 方式对 RCDATA 类型资源返回失败(错误1813)，
// 必须读出资源字节后用 SND_MEMORY 播放
static void play_startup_sound() {
    HRSRC hrs = FindResourceW(g_hInst, MAKEINTRESOURCEW(IDR_WAV), MAKEINTRESOURCEW(RT_RCDATA));
    if (!hrs) {
        dbg_log(L"sound: FindResource failed err=%lu", GetLastError());
        return;
    }
    HGLOBAL hg = LoadResource(g_hInst, hrs);
    const void* data = LockResource(hg);
    if (!data) return;
    BOOL ok = PlaySoundW((LPCWSTR)data, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    dbg_log(L"sound: PlaySound SND_MEMORY -> %s", ok ? L"TRUE" : L"FALSE");
}

static void tray_add() {
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hMain;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(g_dark ? IDI_APP_DARK : IDI_APP_LIGHT));
    lstrcpynW(nid.szTip, APP_NAME, ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(NIM_ADD, &nid);
}

static void tray_remove() {
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hMain;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

static void tray_balloon() {
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hMain;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    lstrcpynW(nid.szInfoTitle, APP_NAME, ARRAYSIZE(nid.szInfoTitle));
    lstrcpynW(nid.szInfo, L"程序已最小化到通知栏，点击托盘图标可重新打开主窗口。",
              ARRAYSIZE(nid.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// 托盘气泡提示（自定义文本，用于自启/日志模式切换反馈）
static void tray_balloon_text(const wchar_t* text) {
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hMain;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    lstrcpynW(nid.szInfoTitle, APP_NAME, ARRAYSIZE(nid.szInfoTitle));
    lstrcpynW(nid.szInfo, text, ARRAYSIZE(nid.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void quit_app(HWND hwnd);  // 定义在下方，restart_app 需要

// 自动重启：启动新实例（--restart）后退出当前实例，使日志模式开关立即生效
static void restart_app(HWND hwnd) {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t cmd[MAX_PATH + 32];
    wsprintfW(cmd, L"\"%s\" --restart", exe);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        // 新实例检测到互斥锁被占且带 --restart 时会等待；这里同步退出释放锁
        quit_app(hwnd);
    } else {
        MessageBoxW(hwnd, L"重启失败，请手动重新启动程序以应用日志模式。",
                    APP_NAME, MB_OK | MB_ICONWARNING);
    }
}

// 托盘菜单：开机自动启动 切换
static void on_toggle_autostart(HWND hwnd) {
    bool on = autostart_get(NULL);
    if (!autostart_set(!on)) {
        MessageBoxW(hwnd, L"设置开机自动启动失败（写入注册表失败）。",
                    APP_NAME, MB_OK | MB_ICONWARNING);
        return;
    }
    tray_balloon_text(on ? L"已取消开机自动启动" : L"已设置开机自动启动，下次开机生效");
}

// 托盘菜单：日志模式 切换（写注册表后自动重启生效）
static void on_toggle_logmode(HWND hwnd) {
    bool on = log_mode_get();
    if (!log_mode_set(!on)) {
        MessageBoxW(hwnd, L"设置日志模式失败（写入注册表失败）。",
                    APP_NAME, MB_OK | MB_ICONWARNING);
        return;
    }
    tray_balloon_text(on ? L"已关闭日志模式，正在重启…" : L"已开启日志模式，正在重启…");
    restart_app(hwnd);
}

// 把键盘焦点/激活状态还给指定窗口（绕过前台锁定：AttachThreadInput 跨线程设置）。
// 兜底：隐藏主窗口无需键盘焦点，若焦点仍留在本线程（跨线程 SetFocus 未生效），
// 清空线程焦点，确保键盘输入不落到隐藏主窗口上
static void restore_focus(HWND target) {
    dbg_log(L"restore_focus enter target=%p cur_focus=%p", (void*)target, (void*)GetFocus());
    if (!target || !IsWindow(target)) {
        SetFocus(NULL);
        dbg_log(L"restore_focus no-target exit focus=%p", (void*)GetFocus());
        return;
    }
    DWORD cur_tid = GetCurrentThreadId();
    DWORD tgt_tid = GetWindowThreadProcessId(target, NULL);
    bool attached = false;
    if (tgt_tid && tgt_tid != cur_tid) {
        attached = AttachThreadInput(cur_tid, tgt_tid, TRUE);
    }
    if (IsWindow(target)) {
        SetActiveWindow(target);
        if (GetFocus() != target) SetFocus(target);
    }
    if (attached) AttachThreadInput(cur_tid, tgt_tid, FALSE);
    SetForegroundWindow(target);  // 同步前台窗口状态（尽力而为）
    // 兜底：GetFocus 非空说明焦点仍在本线程（SetFocus 跨线程未生效），清空之
    if (GetFocus()) SetFocus(NULL);
    dbg_log(L"restore_focus exit focus=%p", (void*)GetFocus());
}

static void show_tray_menu(HWND hwnd) {
    // 托盘上下文菜单要求：调用窗口需为前台窗口，否则菜单无法正常显示/关闭。
    // 注意：SetForegroundWindow 会把键盘焦点给到主窗口（哪怕它处于隐藏状态），
    // 因此先记录弹出前的焦点窗口，菜单关闭后若主窗口仍隐藏则把焦点还回去，
    // 避免出现"看不见主界面但键盘焦点却在主界面上"的问题
    HWND prev_fg = GetForegroundWindow();
    SetForegroundWindow(hwnd);
    // 使自己成为"最后激活的窗口"，保证点击菜单外部时菜单能正常消失
    PostMessageW(hwnd, WM_NULL, 0, 0);

    POINT pt;
    GetCursorPos(&pt);
    // 键盘触发（Application 键/Enter/Shift+F10）时光标可能不在托盘附近，
    // 若光标不在任务栏区域，则把菜单定位到工作区右下角（托盘上方）
    RECT work;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        if (pt.x < work.right - 60 || pt.y < work.bottom - 60) {
            pt.x = work.right - 8;
            pt.y = work.bottom - 8;
        }
    }

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IDM_SHOW, L"打开主窗口");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    // 开机自动启动：展开菜单时读取当前状态，已设置则追加提示
    wchar_t auto_text[64];
    lstrcpynW(auto_text, autostart_get(NULL) ? L"开机自动启动，已设置" : L"开机自动启动",
              ARRAYSIZE(auto_text));
    AppendMenuW(menu, MF_STRING, IDM_AUTOSTART, auto_text);
    // 日志模式：展开菜单时读取当前状态，已启用则追加提示
    wchar_t log_text[64];
    lstrcpynW(log_text, log_mode_get() ? L"日志模式，已启用" : L"日志模式",
              ARRAYSIZE(log_text));
    AppendMenuW(menu, MF_STRING, IDM_LOGMODE, log_text);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_QUIT, L"退出");
    int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(menu);
    if (cmd == IDM_SHOW) {
        show_main_window(hwnd);
    } else {
        if (cmd == IDM_AUTOSTART) on_toggle_autostart(hwnd);
        else if (cmd == IDM_LOGMODE) on_toggle_logmode(hwnd);
        else if (cmd == IDM_QUIT) PostMessageW(hwnd, WM_COMMAND, IDM_QUIT, 0);
        // 非显示类命令（设置切换/取消菜单）：主窗口仍隐藏时，把焦点还给菜单弹出前
        // 的窗口（无效则退到任务栏），修复焦点错误聚焦在隐藏主窗口的问题
        if (cmd != IDM_QUIT && IsWindow(hwnd) && !IsWindowVisible(hwnd)) {
            HWND target = (prev_fg && prev_fg != hwnd && IsWindow(prev_fg)) ? prev_fg : NULL;
            if (!target) target = FindWindowW(L"Shell_TrayWnd", NULL);
            dbg_log(L"tray menu: restore focus to=%p (prev=%p)", (void*)target, (void*)prev_fg);
            restore_focus(target);
        }
    }
}

// ---- 主窗口 ----

static void quit_app(HWND hwnd) {
    uninstall_hook();
    tray_remove();
    DestroyWindow(hwnd);
}

// ListView 子类：支持 Delete 删除、回车编辑、ESC 隐藏
static WNDPROC g_listProc = NULL;

// “新增”按钮子类：非对话框窗口里普通按钮回车不触发，这里补上
static WNDPROC g_btnProc = NULL;

static LRESULT CALLBACK BtnProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN) {
        if (wp == VK_TAB) {
            // 键盘焦点导航：新增按钮 -> 列表
            SetFocus(g_hList);
            return 0;
        }
        if (wp == VK_RETURN) {
            // 回车激活按钮（非对话框窗口普通按钮回车默认无效）
            SendMessageW(hwnd, BM_CLICK, 0, 0);
            return 0;
        }
        if (wp == VK_ESCAPE && !(lp & 0x40000000)) {
            // 忽略自动重复键：长按 ESC 关闭对话框后，重复键不应连带隐藏主界面
            PostMessageW(GetParent(hwnd), WM_HIDE_WINDOW, 0, 0);
            return 0;
        }
    }
    return CallWindowProcW(g_btnProc, hwnd, msg, wp, lp);
}

static LRESULT CALLBACK ListProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN) {
        if (wp == VK_TAB) {
            // 键盘焦点导航：列表 -> 新增按钮
            SetFocus(g_hAdd);
            return 0;
        }
        if (wp == VK_DELETE) {
            int idx = selected_index(hwnd);
            dbg_log(L"ListProc VK_DELETE selected=%d", idx);
            if (idx >= 0) on_delete(GetParent(hwnd), idx);
            return 0;
        }
        if (wp == VK_RETURN) {
            // 键盘操作：回车编辑选中项
            int idx = selected_index(hwnd);
            if (idx >= 0) on_edit(GetParent(hwnd), idx);
            return 0;
        }
        if (wp == VK_ESCAPE && !(lp & 0x40000000)) {
            // 忽略自动重复键：长按 ESC 关闭对话框后，重复键不应连带隐藏主界面
            PostMessageW(GetParent(hwnd), WM_HIDE_WINDOW, 0, 0);
            return 0;
        }
    }
    return CallWindowProcW(g_listProc, hwnd, msg, wp, lp);
}

static void layout_children(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int m = scale_px(12);
    int btnH = scale_px(30);
    int btnW = scale_px(88);
    int gap = scale_px(8);
    int btnX = rc.right - m - btnW;
    int btnY = rc.bottom - m - btnH;
    SetWindowPos(g_hAdd, NULL, btnX, btnY, btnW, btnH, SWP_NOZORDER);
    SetWindowPos(g_hList, NULL, m, m, rc.right - 2 * m,
                 btnY - m - gap, SWP_NOZORDER);
    ListView_SetColumnWidth(g_hList, 0, rc.right - 2 * m - GetSystemMetrics(SM_CXVSCROLL) - 8);
}

static LRESULT CALLBACK MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hList = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER |
                                  LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                  0, 0, 0, 0, hwnd, (HMENU)IDC_LIST, g_hInst, NULL);
        ListView_SetExtendedListViewStyle(g_hList,
                                          LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT);
        LVCOLUMNW col = {};
        col.mask = LVCF_WIDTH | LVCF_FMT;
        col.fmt = LVCFMT_LEFT;
        col.cx = 400;
        ListView_InsertColumn(g_hList, 0, &col);

        g_hAdd = CreateWindowExW(0, L"BUTTON", L"新增",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                 0, 0, 0, 0, hwnd, (HMENU)IDC_ADD, g_hInst, NULL);

        // 无障碍播报隐藏控件（顶层弹出、不显示，供读屏 MSAA 通道读取播报文本）
        g_hAnnounce = CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
                                      -100, -100, 1, 1, NULL, NULL, g_hInst, NULL);

        HDC hdc = GetDC(hwnd);
        HFONT font = CreateFontW(-MulDiv(9, GetDeviceCaps(hdc, LOGPIXELSY), 72),
                                 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        ReleaseDC(hwnd, hdc);
        if (!font) font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        g_font = font;
        SendMessageW(g_hList, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(g_hAdd, WM_SETFONT, (WPARAM)font, TRUE);

        if (g_dark) {
            SendMessageW(g_hList, LVM_SETBKCOLOR, 0, RGB(45, 45, 45));
            SendMessageW(g_hList, LVM_SETTEXTCOLOR, 0, RGB(240, 240, 240));
            SendMessageW(g_hList, LVM_SETTEXTBKCOLOR, 0, RGB(45, 45, 45));
        }
        g_listProc = (WNDPROC)SetWindowLongPtrW(g_hList, GWLP_WNDPROC, (LONG_PTR)ListProc);
        g_btnProc = (WNDPROC)SetWindowLongPtrW(g_hAdd, GWLP_WNDPROC, (LONG_PTR)BtnProc);
        refresh_list(g_hList);
        return 0;
    }
    case WM_SIZE:
        layout_children(hwnd);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = scale_px(420);
        mmi->ptMinTrackSize.y = scale_px(320);
        return 0;
    }
    case WM_SETFOCUS:
        // 主窗口重新获得焦点（前后台切换/Alt+Tab 回来）时，把键盘焦点交还列表，
        // 否则焦点落在窗口框架上，列表的 ESC/Tab/Delete/回车全部失效。
        // 仅在窗口可见时交还：隐藏状态下（托盘驻留、菜单弹出）主窗口不应持有键盘
        // 焦点，否则会出现"看不见主界面但键盘焦点却在主界面上"的问题
        if (IsWindowVisible(hwnd) && g_hList && IsWindow(g_hList)) SetFocus(g_hList);
        return 0;
    case WM_KEYDOWN:
        // 焦点不在列表/按钮上（如落在窗口框架）时，ESC 也隐藏窗口。
        // 忽略自动重复（bit30）：长按 ESC 关闭对话框后，重复键不应连带隐藏主界面
        if (wp == VK_ESCAPE && !(lp & 0x40000000)) {
            hide_main_window(hwnd);
            return 0;
        }
        break;
    case WM_COMMAND:
        dbg_log(L"MainProc WM_COMMAND id=%d", (int)LOWORD(wp));
        if (LOWORD(wp) == IDC_ADD) on_add(hwnd);
        else if (LOWORD(wp) == IDM_SHOW) show_main_window(hwnd);
        else if (LOWORD(wp) == IDM_AUTOSTART) on_toggle_autostart(hwnd);
        else if (LOWORD(wp) == IDM_LOGMODE) on_toggle_logmode(hwnd);
        else if (LOWORD(wp) == IDM_QUIT) quit_app(hwnd);
        else if (LOWORD(wp) == IDCANCEL) hide_main_window(hwnd);  // ESC 经 IsDialogMessage 转发
        return 0;
    case WM_NOTIFY: {
        NMHDR* nm = (NMHDR*)lp;
        if (nm->idFrom == IDC_LIST) {
            if (nm->code == NM_DBLCLK) {
                int idx = selected_index(g_hList);
                if (idx >= 0) on_edit(hwnd, idx);
            } else if (nm->code == NM_RCLICK) {
                NMITEMACTIVATE* nia = (NMITEMACTIVATE*)lp;
                int idx = (nia && nia->iItem >= 0) ? (int)nia->iItem : -1;
                if (idx >= 0) {
                    ListView_SetItemState(g_hList, idx, LVIS_SELECTED | LVIS_FOCUSED,
                                          LVIS_SELECTED | LVIS_FOCUSED);
                    POINT pt;
                    GetCursorPos(&pt);
                    show_context_menu(hwnd, idx, pt.x, pt.y);
                }
            }
        }
        return 0;
    }
    case WM_CONTEXTMENU:
        if ((HWND)wp == g_hList) {
            POINT pt = { LOWORD(lp), HIWORD(lp) };
            int idx = selected_index(g_hList);
            if (idx >= 0 && pt.x != -1) show_context_menu(hwnd, idx, pt.x, pt.y);
        }
        return 0;
    case WM_TRAYICON:
        if (wp == 1) {
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) show_main_window(hwnd);
            else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) show_tray_menu(hwnd);
        }
        return 0;
    case WM_GET_FOCUS:
        return (LRESULT)GetFocus();
    case WM_HIDE_WINDOW:
        hide_main_window(hwnd);
        return 0;
    case WM_CLOSE:
        dbg_log(L"MainProc WM_CLOSE");
        hide_main_window(hwnd);
        if (!g_balloon_shown) {
            g_balloon_shown = true;
            tray_balloon();
        }
        return 0;
    case WM_DESTROY:
        dbg_log(L"MainProc WM_DESTROY");
        if (g_font && g_font != (HFONT)GetStockObject(DEFAULT_GUI_FONT))
            DeleteObject(g_font);
        g_font = NULL;
        if (g_hAnnounce && IsWindow(g_hAnnounce)) DestroyWindow(g_hAnnounce);
        g_hAnnounce = NULL;
        uninstall_hook();
        tray_remove();
        PostQuitMessage(0);
        return 0;
    case WM_ERASEBKGND:
        if (g_dark && g_brDark) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_brDark);
            return 1;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---- 入口 ----

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    g_hInst = hInstance;
    (void)nCmdShow;

    // UIA 无障碍 API 需要 COM 初始化（STA）
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    // 调试日志：日志版（KEYMAPPER_LOG_BUILD）默认开启，启动即写日志；
    // 普通版由注册表"日志模式"开关（托盘菜单可切换）或环境变量 KEYMAPPER_DEBUG=1 控制
    wchar_t env[8] = {};
#ifdef KEYMAPPER_LOG_BUILD
    g_dbg = true;
    (void)env;
#else
    g_dbg = log_mode_get();
    if (!g_dbg && GetEnvironmentVariableW(L"KEYMAPPER_DEBUG", env, 8) > 0 && env[0] == L'1')
        g_dbg = true;
#endif
    dbg_log(L"== KeyMapper v5 start ==");
    dbg_log(L"exe=%ls config=%ls", exe_dir().c_str(), config_path().c_str());

    // 单实例检测：--restart（日志模式切换后的自动重启）时等待旧实例退出后接管
    HANDLE mutex = CreateMutexW(NULL, FALSE, MUTEX_NAME);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        bool restart = wcsstr(GetCommandLineW(), L"--restart") != NULL;
        if (restart) {
            // 旧实例正调用 quit_app 退出，等待其释放互斥锁（等待即获得所有权）；
            // 超时（异常情况）也继续，尽力避免重启失败后程序消失
            WaitForSingleObject(mutex, 10000);
        } else {
            CloseHandle(mutex);
            CoUninitialize();
            return 0;
        }
    }

    // 系统 DPI 缩放
    HDC dc = GetDC(NULL);
    g_scale = GetDeviceCaps(dc, LOGPIXELSX) * 100 / 96;
    ReleaseDC(NULL, dc);

    g_dark = is_dark_mode();
    if (g_dark)
        g_brDark = CreateSolidBrush(RGB(32, 32, 32));

    INITCOMMONCONTROLSEX icc = {};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(g_dark ? IDI_APP_DARK : IDI_APP_LIGHT));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = MAIN_CLASS;
    RegisterClassExW(&wc);

    int w = scale_px(500), h = scale_px(380);
    g_hMain = CreateWindowExW(0, MAIN_CLASS, APP_NAME,
                              WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, w, h,
                              NULL, NULL, g_hInst, NULL);

    // 初始映射
    update_hook();

    // 开机自启路径自检：Run 值路径与当前 exe 不符时更新（防移动后失效/清无效残留）
    autostart_selfcheck();

    // 托盘
    tray_add();

    // 键盘钩子
    wchar_t nohook[8] = {};
    bool skip_hook = GetEnvironmentVariableW(L"KEYMAPPER_NOHOOK", nohook, 8) > 0 && nohook[0] == L'1';
    if (skip_hook) {
        dbg_log(L"hook disabled by env");
    } else if (!install_hook()) {
        show_main_window(g_hMain);
        MessageBoxW(g_hMain,
                    L"键盘钩子安装失败，按键映射功能将无法工作。\n"
                    L"请尝试以管理员身份运行，或检查安全软件是否拦截。",
                    APP_NAME, MB_OK | MB_ICONERROR);
    } else {
        // 启动音效
        play_startup_sound();
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    dbg_log(L"== KeyMapper v5 exit, code=%d ==", (int)msg.wParam);

    if (g_brDark) DeleteObject(g_brDark);
    CloseHandle(mutex);
    CoUninitialize();
    return (int)msg.wParam;
}
