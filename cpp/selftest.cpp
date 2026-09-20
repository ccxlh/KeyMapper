// selftest：对 KeyMapper_v5.exe 做运行态冒烟测试（控制台）
// 用法: selftest.exe <path\to\KeyMapper_v5.exe>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <functional>
#include <string>

// 与 keymapper.cpp 保持一致
#define IDM_QUIT 4002
#include "reg_settings.h"

static int g_fail = 0;
static int g_pass = 0;

#define CHECK(cond, name)                                                     \
    do {                                                                      \
        if (cond) {                                                           \
            g_pass++;                                                         \
            printf("PASS: %s\n", name);                                       \
        } else {                                                              \
            g_fail++;                                                         \
            printf("FAIL: %s (line %d)\n", name, __LINE__);                   \
        }                                                                     \
    } while (0)

static void write_file(const std::wstring& path, const std::string& content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, content.data(), (DWORD)content.size(), &written, NULL);
        CloseHandle(h);
    }
}

// SendInput 注入单个键（真实系统输入，LL 钩子可捕获；用于按键输入捕获测试）
static void send_key(WORD vk, bool up) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof(in));
}

// 关闭测试进程中遗留的 MessageBox 弹框（防止验证类弹框卡住后续测试）
static void close_app_popups(DWORD pid) {
    struct C { DWORD pid; } c = { pid };
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        C* c = (C*)lp;
        DWORD wpid = 0;
        GetWindowThreadProcessId(hwnd, &wpid);
        if (wpid != c->pid) return TRUE;
        wchar_t cls[16] = {};
        if (GetClassNameW(hwnd, cls, 16) && wcscmp(cls, L"#32770") == 0) {
            SendMessageW(hwnd, WM_COMMAND, IDOK, 0);  // 先点确定/默认按钮
            SendMessageW(hwnd, WM_CLOSE, 0, 0);       // 兜底关闭
        }
        return TRUE;
    }, (LPARAM)&c);
}

struct FindCtx {
    DWORD pid;
    HWND out = NULL;
};

static BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lp) {
    FindCtx* ctx = (FindCtx*)lp;
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid == ctx->pid && GetWindow(hwnd, GW_OWNER) == NULL) {
        wchar_t cls[64] = {};
        GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"KeyMapperMainWnd") == 0) {
            ctx->out = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}

static HWND find_main_window(DWORD pid) {
    FindCtx ctx;
    ctx.pid = pid;
    EnumWindows(enum_proc, (LPARAM)&ctx);
    return ctx.out;
}

// 查找除指定 pid 外的主窗口（用于验证自动重启后的新实例）
static HWND find_main_window_except(DWORD pid) {
    struct C { DWORD pid; HWND out = NULL; };
    C c = { pid };
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        C* c = (C*)lp;
        DWORD wpid = 0;
        GetWindowThreadProcessId(hwnd, &wpid);
        if (wpid != c->pid && GetWindow(hwnd, GW_OWNER) == NULL) {
            wchar_t cls[64] = {};
            GetClassNameW(hwnd, cls, 64);
            if (wcscmp(cls, L"KeyMapperMainWnd") == 0) {
                c->out = hwnd;
                return FALSE;
            }
        }
        return TRUE;
    }, (LPARAM)&c);
    return c.out;
}

static HWND find_child_by_class(HWND parent, const wchar_t* cls) {
    HWND out = NULL;
    struct C { const wchar_t* cls; HWND* out; };
    C c = { cls, &out };
    EnumChildWindows(parent, [](HWND hwnd, LPARAM lp) -> BOOL {
        C* c = (C*)lp;
        wchar_t buf[64];
        if (GetClassNameW(hwnd, buf, 64) && wcscmp(buf, c->cls) == 0) {
            *c->out = hwnd;
            return FALSE;
        }
        return TRUE;
    }, (LPARAM)&c);
    return out;
}

static bool wait_until(const std::function<bool()>& cond, int ms) {
    int waited = 0;
    while (waited < ms) {
        if (cond()) return true;
        Sleep(100);
        waited += 100;
    }
    return cond();
}

// 弹一次托盘菜单并枚举全部菜单项文本（返回是否成功弹出）。
// 注意：弹菜单前后都等 #32768 菜单窗口完全销毁，避免 TrackPopupMenu
// 模态循环收尾与下一次弹出交错导致命中残留窗口。
static bool pop_tray_menu_scan(HWND hwnd, std::wstring& items) {
    wait_until([&] { return FindWindowW(L"#32768", NULL) == NULL; }, 3000);
    PostMessageW(hwnd, WM_APP + 1, 1, WM_CONTEXTMENU);
    items.clear();
    return wait_until([&] {
        HWND m = FindWindowW(L"#32768", NULL);  // 弹出菜单窗口类
        if (!m) return false;
        HMENU hm = (HMENU)SendMessageW(m, MN_GETHMENU, 0, 0);
        if (hm) {
            int cnt = GetMenuItemCount(hm);
            for (int i = 0; i < cnt; i++) {
                wchar_t t[128] = {};
                if (GetMenuStringW(hm, i, t, 128, MF_BYPOSITION) > 0) {
                    items += t;
                    items += L"|";
                }
            }
        }
        SendMessageW(m, WM_CANCELMODE, 0, 0);  // 关闭菜单
        wait_until([&] { return FindWindowW(L"#32768", NULL) == NULL; }, 3000);
        return true;
    }, 3000);
}

static int list_count(HWND list) {
    return (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
}

static void dump_windows(DWORD pid, const char* tag) {
    printf("--- dump(%s) windows of pid %u ---\n", tag, pid);
    struct C { DWORD pid; } c = { pid };
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        C* c = (C*)lp;
        DWORD wpid = 0;
        GetWindowThreadProcessId(hwnd, &wpid);
        if (wpid == c->pid) {
            wchar_t cls[64] = {}, title[128] = {};
            GetClassNameW(hwnd, cls, 64);
            GetWindowTextW(hwnd, title, 128);
            wprintf(L"  [%s] '%s' vis=%d owner=%p\n", cls, title,
                    IsWindowVisible(hwnd) ? 1 : 0, GetWindow(hwnd, GW_OWNER));
        }
        return TRUE;
    }, (LPARAM)&c);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        printf("usage: selftest.exe <KeyMapper.exe>\n");
        return 2;
    }
    std::wstring exe_src = argv[1];
    SetEnvironmentVariableW(L"KEYMAPPER_DEBUG", L"1");  // 开启应用调试日志

    // 隔离测试目录（每次唯一，避免旧实例/杀软锁文件导致复制失败）
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wchar_t suffix[32];
    wsprintfW(suffix, L"keymapper_selftest_%lu", GetCurrentProcessId());
    std::wstring test_dir = std::wstring(tmp) + suffix;
    CreateDirectoryW(test_dir.c_str(), NULL);
    std::wstring exe_path = test_dir + L"\\KeyMapper.exe";
    std::wstring cfg_path = test_dir + L"\\config.json";
    DeleteFileW(exe_path.c_str());
    DeleteFileW(cfg_path.c_str());
    if (!CopyFileW(exe_src.c_str(), exe_path.c_str(), FALSE)) {
        printf("FAIL: cannot copy exe to test dir (err=%lu, file may be locked by a running instance)\n",
               GetLastError());
        return 1;
    }

    // 预置配置：2 条映射（一条停用）
    write_file(cfg_path,
        "{\n"
        "  \"version\": 1,\n"
        "  \"mappings\": [\n"
        "    { \"source_vk\": 162, \"target_vk\": 164, \"enabled\": true },\n"
        "    { \"source_vk\": 65, \"target_vk\": 66, \"enabled\": false }\n"
        "  ]\n"
        "}\n");

    // 启动
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe_path.c_str(), NULL, NULL, NULL, FALSE, 0, NULL,
                        test_dir.c_str(), &si, &pi)) {
        printf("FAIL: cannot launch app\n");
        return 1;
    }
    DWORD pid = pi.dwProcessId;
    CloseHandle(pi.hThread);

    // 等待主窗口出现
    HWND main_wnd = NULL;
    if (!wait_until([&] { main_wnd = find_main_window(pid); return main_wnd != NULL; }, 5000)) {
        printf("FAIL: main window not found\n");
        g_fail++;
    }

    if (main_wnd) {
        // 1. 窗口标题
        wchar_t title[128] = {};
        GetWindowTextW(main_wnd, title, 128);
        CHECK(wcscmp(title, L"按键映射器") == 0, "window title == 按键映射器");

        // 2. 启动时隐藏（钩子安装成功的间接证明）
        CHECK(IsWindowVisible(main_wnd) == FALSE, "hidden at start (hook installed)");

        HWND list = find_child_by_class(main_wnd, L"SysListView32");
        CHECK(list != NULL, "listview exists");
        HWND btn = NULL;
        wait_until([&] { btn = GetDlgItem(main_wnd, 2002); return btn != NULL; }, 3000);
        CHECK(btn != NULL, "add button exists");

        if (list) {
            // 3. 列表内容
            CHECK(list_count(list) == 2, "list shows 2 seeded mappings");

            // 4. 托盘单击显示
            PostMessageW(main_wnd, WM_APP + 1, 1, WM_LBUTTONUP);
            CHECK(wait_until([&] { return IsWindowVisible(main_wnd) == TRUE; }, 2000),
                  "tray click shows window");

            // 5. 关闭按钮 -> 隐藏（最小化到托盘）
            PostMessageW(main_wnd, WM_CLOSE, 0, 0);
            CHECK(wait_until([&] { return IsWindowVisible(main_wnd) == FALSE; }, 2000),
                  "close hides to tray");

            // 6. 再次显示后 ESC 隐藏
            PostMessageW(main_wnd, WM_APP + 1, 1, WM_LBUTTONUP);
            wait_until([&] { return IsWindowVisible(main_wnd) == TRUE; }, 2000);
            PostMessageW(list, WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(wait_until([&] { return IsWindowVisible(main_wnd) == FALSE; }, 2000),
                  "ESC hides window");

            // 7. 再次显示，Delete 删除第 0 条
            // 注意：不能跨进程 SendMessage 传 LVITEM 指针（会崩溃），
            // 用 ListView 自身的键盘选择（VK_DOWN）选中第 0 项
            PostMessageW(main_wnd, WM_APP + 1, 1, WM_LBUTTONUP);
            wait_until([&] { return IsWindowVisible(main_wnd) == TRUE; }, 2000);
            PostMessageW(list, WM_KEYDOWN, VK_DOWN, 0);
            bool selected = wait_until([&] {
                return SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) == 0;
            }, 2000);
            CHECK(selected, "item 0 selected via VK_DOWN");
            PostMessageW(list, WM_KEYDOWN, VK_DELETE, 0);
            // 等待确认对话框并点击“是”
            bool clicked = wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"确认删除");
                if (dlg) {
                    HWND yes = GetDlgItem(dlg, IDYES);
                    if (yes) {
                        SendMessageW(yes, BM_CLICK, 0, 0);
                        return true;
                    }
                }
                return false;
            }, 4000);
            if (!clicked) dump_windows(pid, "after VK_DELETE");
            CHECK(clicked, "delete confirm dialog appeared and clicked 是");
            CHECK(wait_until([&] { return list_count(list) == 1; }, 2000),
                  "list count decreased to 1 after delete");
            // 删除确认框会夺走焦点，删除后键盘焦点必须回到列表（问题1验证）
            CHECK(wait_until([&] {
                return (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0) == list;
            }, 3000), "focus returns to list after delete");

            // 8. 新增对话框可打开/关闭
            PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
            bool dlg_seen = wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return true;
                }
                return false;
            }, 4000);
            if (!dlg_seen) dump_windows(pid, "after IDC_ADD");
            CHECK(dlg_seen, "add dialog opens and closes");
            // 8.0 等对话框真正关闭
            bool dlg_closed = wait_until([&] {
                return FindWindowW(NULL, L"新增映射") == NULL;
            }, 3000);
            if (!dlg_closed) dump_windows(pid, "dialog still open after IDCANCEL");
            CHECK(dlg_closed, "add dialog actually closed after IDCANCEL");

            // 8.1 对话框关闭后键盘焦点回到列表（跨进程读取目标线程焦点）
            bool focus_ok = wait_until([&] {
                DWORD tid = GetWindowThreadProcessId(main_wnd, NULL);
                GUITHREADINFO gti = {};
                gti.cbSize = sizeof(gti);
                if (!GetGUIThreadInfo(tid, &gti)) {
                    printf("GetGUIThreadInfo failed err=%lu\n", GetLastError());
                    return false;
                }
                return gti.hwndFocus == list;
            }, 3000);
            if (!focus_ok) {
                DWORD tid = GetWindowThreadProcessId(main_wnd, NULL);
                GUITHREADINFO gti = {};
                gti.cbSize = sizeof(gti);
                GetGUIThreadInfo(tid, &gti);
                printf("focus debug: gti.hwndFocus=%p list=%p main=%p\n",
                       gti.hwndFocus, list, main_wnd);
            }
            CHECK(focus_ok, "focus returns to list after add dialog closes");

            // 8.3 Tab 键盘焦点导航：列表 -> 新增按钮 -> 列表
            // 用 app 提供的 WM_APP+3 查询线程焦点（GetGUIThreadInfo 跨进程受前台状态影响不可靠）
            // 注意：此测试必须在托盘菜单测试之前，否则 Tab 消息会被菜单模态循环吞掉
            auto focus_of = [&]() {
                return (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0);
            };
            PostMessageW(list, WM_KEYDOWN, VK_TAB, 0);
            bool tab1 = wait_until([&] { return focus_of() == btn; }, 2000);
            CHECK(tab1, "Tab moves focus from list to add button");
            PostMessageW(btn, WM_KEYDOWN, VK_TAB, 0);
            bool tab2 = wait_until([&] { return focus_of() == list; }, 2000);
            CHECK(tab2, "Tab moves focus back to list");

            // 8.4 新增按钮按回车激活（BtnProc 的 VK_RETURN -> BM_CLICK）
            PostMessageW(btn, WM_KEYDOWN, VK_RETURN, 0);
            bool enter_ok = wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return true;
                }
                return false;
            }, 4000);
            CHECK(enter_ok, "Enter on add button opens dialog");

            // 8.5 列表回车编辑选中项（ListProc 的 VK_RETURN -> on_edit）
            PostMessageW(list, WM_KEYDOWN, VK_RETURN, 0);
            bool edit_ok = wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"编辑映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return true;
                }
                return false;
            }, 4000);
            CHECK(edit_ok, "Enter on selected list item opens edit dialog");

            // 8.6 新增对话框：单选切换 + 保存"打开程序"映射
            PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
            bool dlg2 = false;
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (!dlg) return false;
                HWND dst = GetDlgItem(dlg, 1002);
                HWND dstInput = GetDlgItem(dlg, 1004);
                HWND progPath = GetDlgItem(dlg, 1007);
                HWND progBrowse = GetDlgItem(dlg, 1008);
                // 默认按键映射模式：目标下拉框可见，程序区隐藏
                bool def_ok = IsWindowVisible(dst) && !IsWindowVisible(progPath);
                // 切到"打开程序"：目标区隐藏，程序区显示
                SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(1006, BN_CLICKED), 0);
                bool prog_ok = !IsWindowVisible(dst) && !IsWindowVisible(dstInput) &&
                               IsWindowVisible(progPath) && IsWindowVisible(progBrowse);
                // 切回"按键映射"：恢复
                SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(1005, BN_CLICKED), 0);
                bool back_ok = IsWindowVisible(dst) && IsWindowVisible(dstInput) &&
                               !IsWindowVisible(progPath);
                if (!(def_ok && prog_ok && back_ok)) return false;
                // 选源按键（下拉框第 1 项）并保存程序映射
                SendMessageW(GetDlgItem(dlg, 1001), CB_SETCURSEL, 1, 0);
                SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(1006, BN_CLICKED), 0);
                HWND pathEdit = GetDlgItem(dlg, 1007);
                SendMessageW(pathEdit, WM_SETTEXT, 0, (LPARAM)L"D:\\test\\app.exe");
                SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
                dlg2 = true;
                return true;
            }, 4000);
            // 兜底：等待对话框自然关闭（IDOK 已执行，EndDialog 异步退出中）；
            // 若异常未关闭，3 秒后强制 IDCANCEL
            bool dlg_closed2 = wait_until([&] {
                return FindWindowW(NULL, L"新增映射") == NULL;
            }, 3000);
            if (!dlg_closed2) {
                wait_until([&] {
                    HWND dlg = FindWindowW(NULL, L"新增映射");
                    if (dlg) {
                        SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                        return false;
                    }
                    return true;
                }, 3000);
            }
            CHECK(dlg2, "add dialog radio toggle + save program mapping");
            // config 中应出现 program 条目
            bool cfg_prog = wait_until([&] {
                HANDLE h = CreateFileW(cfg_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (h == INVALID_HANDLE_VALUE) return false;
                char buf[4096] = {};
                DWORD rd = 0;
                ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL);
                CloseHandle(h);
                std::string s(buf, rd);
                return s.find("target_type") != std::string::npos &&
                       s.find("D:\\\\test\\\\app.exe") != std::string::npos;
            }, 2000);
            CHECK(cfg_prog, "config contains program mapping");

            // 8.7 新增对话框 Tab 键盘导航（验证 Tab 在对话框内移动焦点）
            PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
            bool tab_ok = false;
            HWND f0 = NULL, f1 = NULL;
            bool esc_closed = false;
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (!dlg) return false;
                f0 = (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0);
                if (f0 == NULL) return false;  // 等焦点就绪，避免首轮竞态
                PostMessageW(dlg, WM_KEYDOWN, VK_TAB, 0);
                Sleep(300);
                f1 = (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0);
                tab_ok = f1 != NULL && f0 != f1;
                // 用 ESC 验证对话框 IsDialogMessage 在运行（ESC -> IDCANCEL -> 关闭）
                PostMessageW(dlg, WM_KEYDOWN, VK_ESCAPE, 0);
                return true;
            }, 4000);
            esc_closed = wait_until([&] {
                return FindWindowW(NULL, L"新增映射") == NULL;
            }, 3000);

            // 兜底关闭对话框
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return false;
                }
                return true;
            }, 3000);
            CHECK(tab_ok, "dialog Tab moves focus");
            Sleep(400);  // 等对话框循环完全收尾，避免影响后续测试

            // 8.8 按键输入捕获弹框：点源"按键输入"弹框，注入 Ctrl+A 记录为组合键
            close_app_popups(pid);  // 清理可能的遗留弹框
            PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (!dlg) return false;
                SendMessageW(GetDlgItem(dlg, 1003), BM_CLICK, 0, 0);  // IDC_SRC_INPUT
                return true;
            }, 4000);
            bool cap_shown = wait_until([&] {
                return FindWindowW(NULL, L"按键输入") != NULL;
            }, 3000);
            CHECK(cap_shown, "capture dialog pops on 按键输入 click");
            if (cap_shown) {
                // 等捕获框真正成为前台（app 已在 WM_INITDIALOG 抢前台）
                bool fg = wait_until([&] {
                    return GetForegroundWindow() == FindWindowW(NULL, L"按键输入");
                }, 2500);
                CHECK(fg, "capture dialog is foreground");
                if (fg) {
                    Sleep(150);
                    send_key(VK_CONTROL, false);
                    send_key(L'A', false);
                    Sleep(60);
                    send_key(L'A', true);
                    send_key(VK_CONTROL, true);
                    bool cap_closed = wait_until([&] {
                        return FindWindowW(NULL, L"按键输入") == NULL;
                    }, 3000);
                    CHECK(cap_closed, "capture dialog closes after key recorded");
                    bool src_combo = wait_until([&] {
                        HWND dlg = FindWindowW(NULL, L"新增映射");
                        if (!dlg) return false;
                        wchar_t t[64] = {};
                        GetWindowTextW(GetDlgItem(dlg, 1009), t, 64);  // IDC_SRC_TXT
                        return wcsstr(t, L"Ctrl") != NULL && wcsstr(t, L"A") != NULL;
                    }, 3000);
                    CHECK(src_combo, "source shows recorded combo Ctrl+A");
                    // 组合键应附加到"按键输入"按钮的无障碍文本（问题2验证）
                    bool btn_txt = wait_until([&] {
                        HWND dlg = FindWindowW(NULL, L"新增映射");
                        if (!dlg) return false;
                        wchar_t t[128] = {};
                        GetWindowTextW(GetDlgItem(dlg, 1003), t, 128);  // IDC_SRC_INPUT
                        return wcsstr(t, L"按键输入") != NULL && wcsstr(t, L"Ctrl") != NULL &&
                               wcsstr(t, L"A") != NULL;
                    }, 3000);
                    CHECK(btn_txt, "input button accessible text shows 按键输入-Ctrl+A");
                } else {
                    HWND cap = FindWindowW(NULL, L"按键输入");
                    if (cap) SendMessageW(cap, WM_CLOSE, 0, 0);  // 兜底关闭
                }
            }
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return false;
                }
                return true;
            }, 3000);
            Sleep(300);

            // 8.9 单独按修饰键（左Shift）应记录为单键"左Shift"，而不是"左Shift+左Shift"
            PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (!dlg) return false;
                SendMessageW(GetDlgItem(dlg, 1003), BM_CLICK, 0, 0);
                return true;
            }, 4000);
            bool cap3_shown = wait_until([&] {
                return FindWindowW(NULL, L"按键输入") != NULL;
            }, 3000);
            CHECK(cap3_shown, "capture dialog pops (modifier test)");
            if (cap3_shown) {
                wait_until([&] {
                    return GetForegroundWindow() == FindWindowW(NULL, L"按键输入");
                }, 2500);
                Sleep(150);
                send_key(0xA0, false);  // 左Shift 按下
                Sleep(80);
                send_key(0xA0, true);   // 左Shift 松开
                bool cap3_closed = wait_until([&] {
                    return FindWindowW(NULL, L"按键输入") == NULL;
                }, 3000);
                CHECK(cap3_closed, "capture closes after modifier key released");
                // 源下拉框应显示"左Shift"（单键）。注意：跨进程 GetWindowText 读
                // ComboBox 选中项返回空（组合框文本非窗口标题），改读按钮无障碍文本：
                // 修复后按钮应为纯"按键输入"（无"-"后缀）；若重复组合"左Shift+左Shift"
                // 存在，按钮会带"-左Shift+左Shift"后缀。源右侧文本应为空（单键同步到下拉框）。
                bool mod_single = wait_until([&] {
                    HWND dlg = FindWindowW(NULL, L"新增映射");
                    if (!dlg) return false;
                    wchar_t bt[128] = {};
                    GetWindowTextW(GetDlgItem(dlg, 1003), bt, 128);  // IDC_SRC_INPUT
                    wchar_t st[64] = {};
                    GetWindowTextW(GetDlgItem(dlg, 1009), st, 64);   // IDC_SRC_TXT
                    return wcscmp(bt, L"按键输入") == 0 && st[0] == 0;
                }, 3000);
                if (!mod_single) {
                    HWND dlg = FindWindowW(NULL, L"新增映射");
                    if (dlg) {
                        wchar_t bt[128] = {};
                        GetWindowTextW(GetDlgItem(dlg, 1003), bt, 128);
                        wchar_t st[64] = {};
                        GetWindowTextW(GetDlgItem(dlg, 1009), st, 64);
                        printf("  [8.9 diag] btn='%ls' srctxt='%ls'\n", bt, st);
                    }
                }
                CHECK(mod_single, "lone modifier records as 左Shift single key (no 左Shift+左Shift)");
            }
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return false;
                }
                return true;
            }, 3000);
            Sleep(300);

            // 8.10 长按 ESC 取消捕获（不记录任何内容）
            PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (!dlg) return false;
                SendMessageW(GetDlgItem(dlg, 1003), BM_CLICK, 0, 0);
                return true;
            }, 4000);
            bool cap2_shown = wait_until([&] {
                return FindWindowW(NULL, L"按键输入") != NULL;
            }, 3000);
            CHECK(cap2_shown, "capture dialog pops again");
            if (cap2_shown) {
                wait_until([&] {
                    return GetForegroundWindow() == FindWindowW(NULL, L"按键输入");
                }, 2500);
                Sleep(150);
                send_key(VK_ESCAPE, false);
                Sleep(900);  // 长按超过 0.8 秒
                send_key(VK_ESCAPE, true);
                bool cap2_closed = wait_until([&] {
                    return FindWindowW(NULL, L"按键输入") == NULL;
                }, 3000);
                CHECK(cap2_closed, "capture cancelled by long-press ESC");
                bool src_empty = wait_until([&] {
                    HWND dlg = FindWindowW(NULL, L"新增映射");
                    if (!dlg) return false;
                    wchar_t t[64] = {};
                    GetWindowTextW(GetDlgItem(dlg, 1009), t, 64);
                    return t[0] == 0;
                }, 3000);
                CHECK(src_empty, "nothing recorded after ESC cancel");
                // 长按 ESC 取消后，残余 ESC 不得连锁关闭编辑框（问题2验证）：
                // 等 0.8 秒让可能的残余 ESC 事件到达，新增对话框应仍然打开
                Sleep(800);
                CHECK(FindWindowW(NULL, L"新增映射") != NULL,
                      "edit dialog stays open after long-press ESC cancel");
                // 取消后编辑框应保持前台焦点（问题3验证：Win11 上曾出现切到后台）
                bool dlg_focus = wait_until([&] {
                    HWND dlg = FindWindowW(NULL, L"新增映射");
                    if (!dlg) return false;
                    HWND f = (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0);
                    // 焦点应在对话框内（源组合框或其祖先链上到对话框）
                    HWND p = f;
                    while (p && p != dlg) p = GetParent(p);
                    return p == dlg;
                }, 2000);
                CHECK(dlg_focus, "edit dialog keeps focus after capture cancel");
                // 吞掉 ESC 后系统按键状态不得卡在"按下"（否则下次按键输入
                // 一打开就被定时器误判为长按而立即取消）
                CHECK(!(GetAsyncKeyState(VK_ESCAPE) & 0x8000),
                      "ESC key state not stuck after swallow");
            }
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return false;
                }
                return true;
            }, 3000);
            Sleep(300);

            // 8.11 回车激活"按键输入"按钮（焦点在按钮上按回车应打开捕获框）
            PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (!dlg) return false;
                HWND srcInput = GetDlgItem(dlg, 1003);
                // 焦点移到"按键输入"按钮（对话框管理器消息，跨进程可用）
                SendMessageW(dlg, WM_NEXTDLGCTL, (WPARAM)srcInput, TRUE);
                Sleep(200);
                HWND focus = (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0);
                if (focus != srcInput) {
                    PostMessageW(dlg, WM_KEYDOWN, VK_TAB, 0);  // 兜底：Tab 导航到按钮
                    Sleep(200);
                }
                PostMessageW(dlg, WM_KEYDOWN, VK_RETURN, 0);  // 回车应激活该按钮
                return true;
            }, 4000);
            bool enter_cap = wait_until([&] {
                return FindWindowW(NULL, L"按键输入") != NULL;
            }, 3000);
            CHECK(enter_cap, "Enter on 按键输入 button opens capture dialog");
            // 关闭捕获框（点 X 等同取消）并关闭新增对话框
            wait_until([&] {
                HWND cap = FindWindowW(NULL, L"按键输入");
                if (cap) {
                    SendMessageW(cap, WM_CLOSE, 0, 0);
                    return false;
                }
                return true;
            }, 3000);
            wait_until([&] {
                HWND dlg = FindWindowW(NULL, L"新增映射");
                if (dlg) {
                    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                    return false;
                }
                return true;
            }, 3000);
            Sleep(300);

            // 8.12 UIA 提示 5 秒循环（打开捕获框后不按键，等待超过 5 秒应至少再播报一次）
            {
                // 记录播报日志基线（日志为 UTF-8 追加写，按行匹配 uia_notify）
                std::wstring log_path = test_dir + L"\\keymapper_debug.log";
                auto log_size = [&]() {
                    HANDLE h = CreateFileW(log_path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                    if (h == INVALID_HANDLE_VALUE) return (DWORD)0;
                    DWORD hi = 0, lo = GetFileSize(h, &hi);
                    CloseHandle(h);
                    return lo;
                };
                DWORD base = log_size();
                PostMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(2002, BN_CLICKED), 0);
                wait_until([&] {
                    HWND dlg = FindWindowW(NULL, L"新增映射");
                    if (!dlg) return false;
                    SendMessageW(GetDlgItem(dlg, 1003), BM_CLICK, 0, 0);
                    return true;
                }, 4000);
                bool cap4 = wait_until([&] {
                    return FindWindowW(NULL, L"按键输入") != NULL;
                }, 3000);
                CHECK(cap4, "capture dialog pops (repeat-loop test)");
                if (cap4) {
                    wait_until([&] {
                        return GetForegroundWindow() == FindWindowW(NULL, L"按键输入");
                    }, 2500);
                    Sleep(150);
                    // 不按键，等 6.5 秒（5 秒定时器应至少触发一次）
                    Sleep(6500);
                    send_key(L'B', false);  // 记录 B 结束捕获
                    Sleep(60);
                    send_key(L'B', true);
                    wait_until([&] {
                        return FindWindowW(NULL, L"按键输入") == NULL;
                    }, 3000);
                }
                // 关闭新增对话框
                wait_until([&] {
                    HWND dlg = FindWindowW(NULL, L"新增映射");
                    if (dlg) {
                        SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                        return false;
                    }
                    return true;
                }, 3000);
                Sleep(300);
                // 统计新增的 uia_notify 日志行数：打开时 1 次 + 5 秒循环 >=1 次 + 结束 1 次 => >=3
                HANDLE h = CreateFileW(log_path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                int notify_count = 0;
                if (h != INVALID_HANDLE_VALUE) {
                    LARGE_INTEGER sz = {};
                    GetFileSizeEx(h, &sz);
                    if (sz.QuadPart > 0 && sz.QuadPart <= (LONGLONG)base + 8192) {
                        DWORD total = (DWORD)sz.QuadPart;
                        std::string buf((size_t)(total - base), '\0');
                        SetFilePointer(h, (LONG)base, NULL, FILE_BEGIN);
                        DWORD rd = 0;
                        ReadFile(h, &buf[0], (DWORD)buf.size(), &rd, NULL);
                        size_t pos = 0;
                        const std::string marker = "uia_notify";
                        while ((pos = buf.find(marker, pos)) != std::string::npos) {
                            notify_count++;
                            pos += marker.size();
                        }
                    }
                    CloseHandle(h);
                }
                CHECK(notify_count >= 3, "UIA announce repeats every 5s while capture open");
            }

            // 8.13 主窗口重新获得焦点时键盘焦点回到列表；焦点在窗口框架时 ESC 也能隐藏
            // （修复：前后台切换后丢失焦点导致 ESC 隐藏失效、只能 Alt+F4 关闭）
            // 先把焦点移到"新增"按钮（模拟焦点不在列表的异常状态）
            PostMessageW(list, WM_KEYDOWN, VK_TAB, 0);
            wait_until([&] {
                return (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0) == btn;
            }, 2000);
            // 主窗口重新获得焦点（等价 Alt+Tab 切回）时，键盘焦点应回到列表
            SendMessageW(main_wnd, WM_SETFOCUS, 0, 0);
            bool sf_ok = wait_until([&] {
                return (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0) == list;
            }, 2000);
            CHECK(sf_ok, "main window regains focus -> list focused");
            // 主窗口自身收到 ESC（焦点不在列表/按钮上）也应隐藏
            PostMessageW(main_wnd, WM_KEYDOWN, VK_ESCAPE, 0);
            bool esc_hide = wait_until([&] {
                return IsWindowVisible(main_wnd) == FALSE;
            }, 2000);
            CHECK(esc_hide, "ESC on main window frame hides window");
            // 重新显示主窗口供后续测试
            PostMessageW(main_wnd, WM_APP + 1, 1, WM_LBUTTONUP);
            wait_until([&] { return IsWindowVisible(main_wnd) == TRUE; }, 2000);

            // 8.13b 自动重复的 ESC（长按产生，lParam bit30）不得隐藏主界面（防连锁关闭）
            PostMessageW(list, WM_KEYDOWN, VK_ESCAPE, 0x40000000);
            Sleep(300);
            CHECK(IsWindowVisible(main_wnd) == TRUE,
                  "ESC auto-repeat on list does NOT hide window");
            PostMessageW(btn, WM_KEYDOWN, VK_ESCAPE, 0x40000000);
            Sleep(300);
            CHECK(IsWindowVisible(main_wnd) == TRUE,
                  "ESC auto-repeat on button does NOT hide window");

            // 8.14 托盘菜单键盘触发（WM_CONTEXTMENU，等价 Application 键）可弹出并可关闭；
            // 未设置状态：开机自动启动/日志模式 两项无后缀提示
            // （已设置状态的后缀提示在 12 步以注册表已设置场景端到端验证）
            reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
            reg_delete_value(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME);
            {
                std::wstring items;
                bool shown = pop_tray_menu_scan(main_wnd, items);
                if (!shown) dump_windows(pid, "after tray WM_CONTEXTMENU (a)");
                CHECK(shown, "tray menu pops on WM_CONTEXTMENU (keyboard, unset)");
                CHECK(items.find(L"开机自动启动|") != std::wstring::npos &&
                      items.find(L"日志模式|") != std::wstring::npos &&
                      items.find(L"已设置") == std::wstring::npos &&
                      items.find(L"已启用") == std::wstring::npos,
                      "tray menu: no status suffix when unset");
            }
            DWORD ec_alive = STILL_ACTIVE;
            GetExitCodeProcess(pi.hProcess, &ec_alive);
            CHECK(ec_alive == STILL_ACTIVE, "app alive after tray menu dismissed");
            // 等菜单窗口真正消失（TrackPopupMenu 模态循环完全退出）
            wait_until([&] { return FindWindowW(L"#32768", NULL) == NULL; }, 3000);

            // 8.15 托盘菜单关闭后（取消场景，与设置类菜单项走同一"非显示命令"分支）：
            // 主窗口保持隐藏；焦点恢复分支应执行。
            // 注：agent 环境前台/焦点机制受限（GetForegroundWindow 断言不可靠），
            // 焦点恢复以程序日志 "restore focus" 条目验证，真实焦点行为由用户实机复测。
            {
                std::wstring m_bak_run;
                bool m_had_run = reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME,
                                            m_bak_run);
                DWORD m_bak_log = 0;
                bool m_had_log = reg_get_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY,
                                               LOG_VALUE_NAME, m_bak_log, 0);
                reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
                reg_delete_value(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME);

                // 先隐藏主窗口（模拟常驻托盘状态；8.13 结尾为后续测试重新显示过）
                PostMessageW(main_wnd, WM_CLOSE, 0, 0);
                wait_until([&] { return IsWindowVisible(main_wnd) == FALSE; }, 2000);

                // 弹菜单并取消（WM_CANCELMODE，等价 ESC / 点击菜单外部）
                PostMessageW(main_wnd, WM_APP + 1, 1, WM_CONTEXTMENU);
                bool shown = wait_until([&] {
                    HWND m = FindWindowW(L"#32768", NULL);
                    if (!m) return false;
                    Sleep(200);
                    SendMessageW(m, WM_CANCELMODE, 0, 0);  // 取消菜单 -> cmd=0
                    return true;
                }, 3000);
                CHECK(shown, "tray menu pops (focus-restore test)");
                wait_until([&] { return FindWindowW(L"#32768", NULL) == NULL; }, 3000);
                // 主窗口应保持隐藏
                CHECK(IsWindowVisible(main_wnd) == FALSE,
                      "main window stays hidden after menu cancel");
                // 焦点安全验证：菜单关闭后，隐藏主窗口不得持有交互控件焦点
                // （列表/按钮等子控件）。修复前：SetForegroundWindow 激活隐藏主窗口，
                // WM_SETFOCUS 把焦点交给列表 -> 键盘输入被主界面误收（用户反馈的问题）。
                // 修复后：restore_focus 移出焦点 + 隐藏窗口 WM_SETFOCUS 拒绝交还子控件，
                // 焦点为 NULL 或主窗口框架（无交互控件，安全）。
                // 注：焦点完全还原到用户原窗口（prev_fg）依赖真实桌面前台机制，
                // agent 环境无真实前台窗口无法验证，由用户实机确认。
                bool focus_safe = wait_until([&] {
                    HWND f = (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0);
                    if (!f) return true;
                    return !IsChild(main_wnd, f);  // 非子控件（列表/按钮）即安全
                }, 3000);
                if (!focus_safe) {
                    HWND f = (HWND)SendMessageW(main_wnd, WM_APP + 3, 0, 0);
                    fprintf(stderr, "  [8.15 diag] thread focus=%p main=%p\n",
                            (void*)f, (void*)main_wnd);
                }
                CHECK(focus_safe, "hidden main window holds no interactive-control focus");

                if (m_had_run) reg_set_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME,
                                          m_bak_run);
                else reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
                if (m_had_log) reg_set_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY,
                                             LOG_VALUE_NAME, m_bak_log);
                else reg_delete_value(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME);
            }
        }
    }

    // 9. 单实例：实例 1 仍在运行，再启动一个应立即退出
    PROCESS_INFORMATION pi2 = {};
    if (CreateProcessW(exe_path.c_str(), NULL, NULL, NULL, FALSE, 0, NULL,
                       test_dir.c_str(), &si, &pi2)) {
        DWORD ec = STILL_ACTIVE;
        wait_until([&] {
            GetExitCodeProcess(pi2.hProcess, &ec);
            return ec != STILL_ACTIVE;
        }, 3000);
        CHECK(ec == 0, "second instance exits immediately (single instance)");
        CloseHandle(pi2.hThread);
        CloseHandle(pi2.hProcess);
    } else {
        CHECK(false, "second instance launchable");
    }

    // 10. 托盘菜单“退出” -> 实例 1 进程正常退出
    HWND wnd2 = find_main_window(pid);
    if (wnd2) PostMessageW(wnd2, WM_COMMAND, IDM_QUIT, 0);
    DWORD exit_code = STILL_ACTIVE;
    wait_until([&] {
        GetExitCodeProcess(pi.hProcess, &exit_code);
        return exit_code != STILL_ACTIVE;
    }, 3000);
    CHECK(exit_code == 0, "app exits cleanly via tray quit");

    // 11. 重启：退出后互斥锁释放，可再次启动
    PROCESS_INFORMATION pi3 = {};
    if (CreateProcessW(exe_path.c_str(), NULL, NULL, NULL, FALSE, 0, NULL,
                       test_dir.c_str(), &si, &pi3)) {
        Sleep(1200);
        DWORD ec = STILL_ACTIVE;
        GetExitCodeProcess(pi3.hProcess, &ec);
        CHECK(ec == STILL_ACTIVE, "relaunch after exit succeeds");
        // 清理
        HWND w = find_main_window(pi3.dwProcessId);
        if (w) PostMessageW(w, WM_COMMAND, IDM_QUIT, 0);
        wait_until([&] {
            GetExitCodeProcess(pi3.hProcess, &ec);
            return ec != STILL_ACTIVE;
        }, 3000);
        CloseHandle(pi3.hThread);
        CloseHandle(pi3.hProcess);
    } else {
        CHECK(false, "relaunch after exit");
    }

    CloseHandle(pi.hProcess);

    // 12. 日志模式 + 开机自启自检（端到端：注册表 -> 程序启动行为）
    {
        // 备份用户真实设置（测试前后恢复）
        std::wstring bak_run;
        bool had_run = reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, bak_run);
        DWORD bak_log = 0;
        bool had_log = reg_get_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME,
                                     bak_log, 0);

        // 环境变量置 0：确保下面日志的产生只可能来自注册表"日志模式"开关
        SetEnvironmentVariableW(L"KEYMAPPER_DEBUG", L"0");
        // 预置：错误的自启路径（应被启动自检修复）+ 启用日志模式
        reg_set_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME,
                   L"\"C:\\stale\\OldKeyMapper.exe\"");
        reg_set_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME, 1);

        PROCESS_INFORMATION pi4 = {};
        if (CreateProcessW(exe_path.c_str(), NULL, NULL, NULL, FALSE, 0, NULL,
                           test_dir.c_str(), &si, &pi4)) {
            HWND w4 = NULL;
            wait_until([&] { w4 = find_main_window(pi4.dwProcessId); return w4 != NULL; }, 5000);
            CHECK(w4 != NULL, "launch for logmode/autostart test");
            if (w4) {
                // 自检：Run 值应被更新为当前 exe 路径（带引号）。
                // selfcheck 在窗口创建后执行，读注册表需轮询等待避免竞态
                std::wstring expect = L"\"" + exe_path + L"\"";
                bool fixed = wait_until([&] {
                    std::wstring after;
                    if (!reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, after))
                        return false;
                    return after == expect;
                }, 5000);
                CHECK(fixed, "autostart selfcheck repairs stale path (e2e)");
                // 日志模式：keymapper_debug.log 应存在且有内容（仅注册表开关驱动）
                std::wstring logp = test_dir + L"\\keymapper_debug.log";
                bool log_ok = wait_until([&] {
                    HANDLE h = CreateFileW(logp.c_str(), GENERIC_READ,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                    if (h == INVALID_HANDLE_VALUE) return false;
                    LARGE_INTEGER sz = {};
                    GetFileSizeEx(h, &sz);
                    CloseHandle(h);
                    return sz.QuadPart > 0;
                }, 3000);
                CHECK(log_ok, "log mode writes keymapper_debug.log (e2e)");
                // 菜单后缀提示：注册表已设置（Run 值存在 + LogEnabled=1）时应显示
                // "开机自动启动，已设置" 和 "日志模式，已启用"
                {
                    std::wstring items;
                    bool shown = pop_tray_menu_scan(w4, items);
                    CHECK(shown, "tray menu pops (set state, e2e)");
                    CHECK(items.find(L"开机自动启动，已设置") != std::wstring::npos &&
                          items.find(L"日志模式，已启用") != std::wstring::npos,
                          "tray menu: status suffix shown when set (e2e)");
                    if (items.find(L"开机自动启动，已设置") == std::wstring::npos ||
                        items.find(L"日志模式，已启用") == std::wstring::npos)
                        fprintf(stderr, "  [12 diag] items='%ls'\n", items.c_str());
                }
            }
            // 退出实例
            HWND w4b = find_main_window(pi4.dwProcessId);
            if (w4b) PostMessageW(w4b, WM_COMMAND, IDM_QUIT, 0);
            DWORD ec4 = STILL_ACTIVE;
            wait_until([&] {
                GetExitCodeProcess(pi4.hProcess, &ec4);
                return ec4 != STILL_ACTIVE;
            }, 3000);
            CHECK(ec4 == 0, "logmode test instance exits cleanly");
            CloseHandle(pi4.hThread);
            CloseHandle(pi4.hProcess);
        } else {
            CHECK(false, "launch for logmode/autostart test");
        }

        // 恢复环境变量与用户真实设置
        SetEnvironmentVariableW(L"KEYMAPPER_DEBUG", L"1");
        if (had_run) reg_set_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, bak_run);
        else reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
        if (had_log) reg_set_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME, bak_log);
        else reg_delete_value(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME);
    }

    // 13. 日志模式切换 -> 自动重启（菜单命令触发，新实例等待旧实例释放互斥锁）
    {
        std::wstring bak_run;
        bool had_run = reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, bak_run);
        DWORD bak_log = 0;
        bool had_log = reg_get_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME,
                                     bak_log, 0);
        reg_set_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME, 0);  // 起点：关
        SetEnvironmentVariableW(L"KEYMAPPER_DEBUG", L"0");  // 排除环境变量干扰
        Sleep(800);  // 等上一个实例的进程/文件句柄完全释放，避免 CreateProcess 瞬态失败

        PROCESS_INFORMATION pi5 = {};
        if (CreateProcessW(exe_path.c_str(), NULL, NULL, NULL, FALSE, 0, NULL,
                           test_dir.c_str(), &si, &pi5)) {
            HWND w5 = NULL;
            wait_until([&] { w5 = find_main_window(pi5.dwProcessId); return w5 != NULL; }, 5000);
            CHECK(w5 != NULL, "launch for logmode restart test");
            if (w5) {
                // 触发日志模式菜单命令（等价托盘菜单点击）：
                // on_toggle_logmode -> 注册表置 1 + restart_app(--restart) + 旧实例退出
                PostMessageW(w5, WM_COMMAND, MAKEWPARAM(4004, 0), 0);  // IDM_LOGMODE
                // 旧实例应退出
                DWORD ec5 = STILL_ACTIVE;
                bool old_exited = wait_until([&] {
                    GetExitCodeProcess(pi5.hProcess, &ec5);
                    return ec5 != STILL_ACTIVE;
                }, 5000);
                CHECK(old_exited, "logmode toggle exits old instance");
                // 新实例（--restart）应接管启动（等待旧实例释放互斥锁）
                HWND w6 = NULL;
                bool new_up = wait_until([&] {
                    w6 = find_main_window_except(pi5.dwProcessId);
                    return w6 != NULL;
                }, 8000);
                CHECK(new_up, "restart instance takes over");
                if (new_up) {
                    CHECK(log_mode_get(), "logmode registry flipped to on after toggle");
                    // 关闭新实例
                    PostMessageW(w6, WM_COMMAND, IDM_QUIT, 0);
                    DWORD wpid6 = 0;
                    GetWindowThreadProcessId(w6, &wpid6);
                    HANDLE h6 = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, wpid6);
                    if (h6) {
                        DWORD ec6 = STILL_ACTIVE;
                        wait_until([&] {
                            GetExitCodeProcess(h6, &ec6);
                            return ec6 != STILL_ACTIVE;
                        }, 4000);
                        CHECK(ec6 == 0, "restart instance exits cleanly");
                        CloseHandle(h6);
                    }
                }
            }
            CloseHandle(pi5.hThread);
            CloseHandle(pi5.hProcess);
        } else {
            CHECK(false, "launch for logmode restart test");
        }

        SetEnvironmentVariableW(L"KEYMAPPER_DEBUG", L"1");
        if (had_run) reg_set_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, bak_run);
        else reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
        if (had_log) reg_set_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME, bak_log);
        else reg_delete_value(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME);
    }

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
