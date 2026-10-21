/*==============================================================================
 *  XGUI — 示例应用：textpad（最小文本编辑器）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / textpad / main（应用入口）
 *  职责:   装配最小文本编辑器：打开/保存、光标选区、编辑操作序列、撤销重做、查找替换
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它是"示例"不是"演示"**（26 篇 §0）：输入 = 用户文本文件，输出 = 编辑后的
 *      文本文件。业务语义（编辑操作序列、撤销栈、IME 组合串）留在本示例**私有**；
 *      控件一律用 L7 既有控件与 Component 机制。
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
#include <cstring>
#include <string>

namespace {

void PrintUsage() {
    std::printf("usage: xgui_example_textpad [--out=<path>] [--file=<path>]\n");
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
            std::printf("[textpad] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }
    (void)outPath;
    std::printf("[textpad] 骨架就绪（E5 示例批次）\n");
    return 0;
}
