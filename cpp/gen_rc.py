# -*- coding: utf-8 -*-
"""生成 app.rc（UTF-16LE 编码，含中文资源）"""
import os

RC = r'''#include <windows.h>

#define IDI_APP_LIGHT 100
#define IDI_APP_DARK  101
#define IDR_WAV       102
#define IDD_EDIT      103
#define IDD_CAPTURE   104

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

IDI_APP_LIGHT ICON "icon_light.ico"
IDI_APP_DARK  ICON "icon_dark.ico"
IDR_WAV       RCDATA "..\\6.wav"
1             RT_MANIFEST "app.manifest"

IDD_EDIT DIALOGEX 0, 0, 356, 108
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "编辑映射"
FONT 9, "Microsoft YaHei UI", 400, 0, 0x86
BEGIN
    LTEXT "元按键:", IDC_SRC_LABEL, 8, 12, 45, 10
    COMBOBOX IDC_SRC_COMBO, 58, 9, 140, 220, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP
    PUSHBUTTON "按键输入", IDC_SRC_INPUT, 204, 8, 56, 15, WS_GROUP | WS_TABSTOP
    LTEXT "", IDC_SRC_TXT, 266, 11, 84, 12
    CONTROL "按键映射", IDC_RADIO_KEY, "Button", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 58, 30, 70, 12
    CONTROL "打开程序", IDC_RADIO_PROG, "Button", BS_AUTORADIOBUTTON, 132, 30, 70, 12
    LTEXT "目标按键:", IDC_DST_LABEL, 8, 54, 45, 10
    COMBOBOX IDC_DST_COMBO, 58, 51, 140, 220, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP
    PUSHBUTTON "按键输入", IDC_DST_INPUT, 204, 50, 56, 15, WS_GROUP | WS_TABSTOP
    LTEXT "", IDC_DST_TXT, 266, 53, 84, 12
    LTEXT "程序路径:", IDC_PROG_LABEL, 8, 54, 45, 10
    EDITTEXT IDC_PROG_PATH, 58, 51, 140, 14, ES_AUTOHSCROLL | WS_TABSTOP | WS_GROUP
    PUSHBUTTON "浏览", IDC_PROG_BROWSE, 204, 50, 56, 15, WS_GROUP | WS_TABSTOP
    CONTROL "确认保存", IDOK, "Button", BS_DEFPUSHBUTTON | WS_GROUP | WS_TABSTOP, 98, 84, 66, 15
    CONTROL "取消", IDCANCEL, "Button", BS_PUSHBUTTON | WS_GROUP | WS_TABSTOP, 172, 84, 54, 15
END

IDD_CAPTURE DIALOGEX 0, 0, 240, 58
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "按键输入"
FONT 9, "Microsoft YaHei UI", 400, 0, 0x86
BEGIN
    LTEXT "请直接按键输入，取消请长按ESC键", IDC_CAPTURE_TXT, 16, 18, 208, 24
END

VS_VERSION_INFO VERSIONINFO
 FILEVERSION 0,7,0,0
 PRODUCTVERSION 0,7,0,0
 FILEFLAGSMASK 0x3fL
#ifdef _DEBUG
 FILEFLAGS 0x1L
#else
 FILEFLAGS 0x0L
#endif
 FILEOS 0x40004L
 FILETYPE 0x1L
 FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "080404b0"
        BEGIN
            VALUE "CompanyName", "WorkBuddy"
            VALUE "FileDescription", "键盘按键映射工具"
            VALUE "FileVersion", "V0.07"
            VALUE "InternalName", "KeyMapper"
            VALUE "OriginalFilename", "KeyMapper.exe"
            VALUE "ProductName", "按键映射器"
            VALUE "ProductVersion", "V0.07"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x0804, 1200
    END
END
'''


def main():
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "app.rc")
    with open(out, "w", encoding="utf-16le") as f:
        f.write("\ufeff" + RC)
    print("app.rc generated (UTF-16LE)")


if __name__ == "__main__":
    main()
