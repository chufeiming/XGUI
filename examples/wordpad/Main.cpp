/*==============================================================================
 *  XGUI — 示例应用：wordpad（文档编辑器）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / wordpad / main（应用入口）
 *  职责:   装配文档编辑器：段落序列 + 字符样式区间（run）+ 嵌入对象表、查找替换
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **富文本模型是本示例私有的业务语义**（26 篇 §2.3）："段落 + run + 嵌入
 *      对象表"是文档应用的领域模型；**与纯文本文档共用底层编辑核心**。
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
    std::printf("usage: xgui_example_wordpad [--out=<path>]\n");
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
            std::printf("[wordpad] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }
    (void)outPath;
    std::printf("[wordpad] 骨架就绪（E5 示例批次）\n");
    return 0;
}
