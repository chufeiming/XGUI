/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ sheet 桥接
 *------------------------------------------------------------------------------
 *  文件:   AppSheet.cpp
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / apps
 *  职责:   把示例 sheet 的装配代码接进本台
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本 TU 把示例的 `Main.cpp` include 进来（`main` 改名 ⇒ 不与本台的入口
 *      冲突），然后调用示例暴露的 `BuildSnapshotUi()`。
 *      ⇒ 快照拍的是**示例自己的界面**（表格里的数值来自示例自己的模型）。
 *------------------------------------------------------------------------------
 *  依赖:   examples/sheet/Main.cpp（示例层）
 *  导出:   xsnap::BuildSheet
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#define main xgui_example_sheet_main
#include "examples/sheet/Main.cpp"
#undef main

namespace xsnap {

bool BuildSheet(XgWidget* outRoot, XgLayout* outLayout) {
    return BuildSnapshotUi(outRoot, outLayout);
}

}  // namespace xsnap
