/*==============================================================================
 *  XGUI — 示例应用：ideshell（IDE 外壳）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / ideshell / main（应用入口）
 *  职责:   装配 IDE 外壳：解决方案树、文档标签页、错误列表、命令面板
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **命令面板与错误列表是本示例的价值点**（26 篇 §4）：命令面板 = 模糊匹配
 *      + 抢占焦点（用 Component 的 CommandPalette 机制）；错误列表 = 虚拟化 +
 *      排序 + 筛选（用 L7 的 Table/View 控件）。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Core/Status.h、XGUI/Widget/Widget.h（公共面）
 *  导出:   main
 *  不变量: 无
 *  线程:   单线程（主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架（E5 示例批次 B4）
 *============================================================================*/
#include <cstdio>
#include <string>

namespace {

void PrintUsage() {
    std::printf("usage: xgui_example_ideshell [--out=<path>]\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string outPath;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg.rfind("--out=", 0) == 0) {
            outPath = arg.substr(6);
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else {
            std::printf("[ideshell] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }
    (void)outPath;
    std::printf("[ideshell] 骨架就绪（E5 示例批次）\n");
    return 0;
}
