/*==============================================================================
 *  XGUI — 示例应用：ribbon（Office 功能区）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / ribbon / main（应用入口）
 *  职责:   装配 Office 功能区：标签页→分组→条目、命令状态绑定、溢出折叠
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **机制归 Component，示例只负责"用"**（26 篇 §2.4）：折叠计算、命令状态
 *      绑定、溢出集合由 `src/Component/Ribbon` 提供；本示例定义**自己的命令
 *      语义**（"保存""打印"是什么是本应用的事），并提供窄/宽两种宽度下的
 *      折叠布局快照。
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
    std::printf("usage: xgui_example_ribbon [--out=<path>]\n");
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
            std::printf("[ribbon] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }
    (void)outPath;
    std::printf("[ribbon] 骨架就绪（E5 示例批次）\n");
    return 0;
}
