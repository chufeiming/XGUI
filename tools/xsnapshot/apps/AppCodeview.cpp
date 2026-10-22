/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ codeview 桥接
 *------------------------------------------------------------------------------
 *  文件:   AppCodeview.cpp
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / apps
 *  职责:   把示例 codeview 的装配代码接进本台
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本 TU 把示例的 `Main.cpp` include 进来（`main` 改名 ⇒ 不与本台的入口
 *      冲突），然后调用示例暴露的 `BuildSnapshotUi()`。
 *      ⇒ 快照拍的是**示例自己的界面**（含 Component 的代码编辑器）。
 *------------------------------------------------------------------------------
 *  依赖:   examples/codeview/Main.cpp（示例层）
 *  导出:   xsnap::BuildCodeview
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#define main xgui_example_codeview_main
#include "examples/codeview/Main.cpp"
#undef main

namespace xsnap {

bool BuildCodeview(XgWidget* outRoot, XgLayout* outLayout) {
    return BuildSnapshotUi(outRoot, outLayout);
}

}  // namespace xsnap
