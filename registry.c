/* =====================================================================
 *  NovaOS -- application registry
 *  Every entry becomes a Kickoff menu item; those flagged on_desktop
 *  also get an icon on the desktop.
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "apps.h"

/* defined in sheets.c */
void app_register_sheets(void);

static const app_entry_t apps[] = {
    /* 名称              exec        说明                             颜色       图标           桌面    启动函数 */
    { "终端",            "nsh",      "命令行外壳",                    0xFF27AE60, ICON_TERMINAL, 1, app_terminal },
    { "文件管理器",      "dolphin",  "浏览 NovaFS 文件系统",          0xFF3DAEE9, ICON_FOLDER,   1, app_files },
    { "NovaBrowser",     "browser",  "图形化网页浏览器",              0xFF3DAEE9, ICON_BROWSER,  1, app_browser },
    { "文本编辑器",      "kate",     "编辑文本文件",                  0xFFFDBC4B, ICON_EDITOR,   1, app_editor },
    { "画图",            "paint",    "绘制并保存 BMP 图片",           0xFFDA4453, ICON_PAINT,    1, app_paint },
    { "图片查看器",      "gwenview", "查看 BMP 图片",                 0xFF9B59B6, ICON_IMAGE,    0, app_images },
    { "计算器",          "kcalc",    "算术运算",                      0xFF27AE60, ICON_CALC,     1, app_calc },
    { "系统监视器",      "ksysguard","资源与窗口",                    0xFF3DAEE9, ICON_MONITOR,  1, app_monitor },
    { "系统设置",        "systemsettings", "配置 NovaOS",             0xFF9AA0A6, ICON_SETTINGS, 1, app_settings },
    { "网络",            "netcfg",   "连接详情",                      0xFF27AE60, ICON_NETWORK,  0, app_network },
    { "时钟",            "clock",    "指针式时钟",                    0xFFFDBC4B, ICON_CLOCK,    0, app_clock },
    { "帮助中心",        "help",     "使用文档",                      0xFF3DAEE9, ICON_HELP,     1, app_help },
    { "关于本机",        "about",    "关于本系统",                    0xFF3DAEE9, ICON_ABOUT,    0, app_about },
    { "贪吃蛇",          "snake",    "经典街机游戏",                  0xFF27AE60, ICON_GAME,     1, app_snake },
    { "扫雷",            "kmines",   "经典扫雷",                      0xFFDA4453, ICON_GAME,     1, app_mines },
};

#define APP_COUNT ((int)(sizeof(apps) / sizeof(apps[0])))

void apps_register_all(void)
{
    for (int i = 0; i < APP_COUNT; i++)
        app_register(&apps[i]);

    /* NovaSheets registers itself (it owns its app_entry_t) */
    app_register_sheets();
}

void apps_launch_default(void)
{
    /* 用户进入桌面后看到的第一个窗口 */
    app_terminal();
}
