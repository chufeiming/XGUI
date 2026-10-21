/*==============================================================================
 *  XGUI — 示例应用：sheet（电子表格）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / sheet / main（应用入口）
 *  职责:   装配电子表格：稀疏单元格表、公式引擎（私有）、依赖图、循环检测
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **公式引擎是本示例的私有业务语义**（26 篇 §2.4）："`=SUM(A1:A9)` 是什么"
 *      是业务决定 ⇒ 留在 `examples/sheet`，**不进 Component、不进核心库**。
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
    std::printf("usage: xgui_example_sheet [--out=<path>]\n");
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
            std::printf("[sheet] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }
    (void)outPath;
    std::printf("[sheet] 骨架就绪（E5 示例批次）\n");
    return 0;
}
