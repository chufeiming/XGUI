/*==============================================================================
 *  XGUI — 示例应用：codeview（代码编辑器）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / codeview / main（应用入口）
 *  职责:   装配代码编辑器：行号、选区、缩进、语法着色、折叠
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **着色规则是"数据"不是"机制"**（26 篇 §2.4）：排版、增量布局、token 化
 *      接口归 Component 的 CodeEditor；**具体的词法规则集是本示例私有的业务数据**。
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
    std::printf("usage: xgui_example_codeview [--out=<path>]\n");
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
            std::printf("[codeview] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }
    (void)outPath;
    std::printf("[codeview] 骨架就绪（E5 示例批次）\n");
    return 0;
}
