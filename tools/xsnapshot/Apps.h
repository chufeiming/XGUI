/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ 示例入口表
 *------------------------------------------------------------------------------
 *  文件:   Apps.h
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / apps
 *  职责:   六个示例的"装配到可截图状态"入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      每个示例一个**桥接翻译单元**（`App<Name>.cpp`）：它把示例自己的
 *      `Main.cpp` **include 进本 TU**，并调用示例暴露的 `BuildSnapshotUi()`
 *      ⇒ 快照拍的是**示例自己的界面**，而不是台子里重抄一遍的界面。
 *
 *      ⚠ **为什么是 include 而不是链接**：示例的 `main()` 与它的装配代码在
 *      同一个翻译单元里；若改为链接示例的目标文件，本台会与它**各有一个
 *      `main`** ⇒ 链接冲突。include 的代价是示例的 `main` 也被编译进本台
 *      （改名为 `xgui_example_<name>_main`）——它**不会被调用**。
 *      ⇒ 后续若示例把装配代码抽成独立的头（`Ui.h`），这里换成 include 头即可。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI 公共面（widget/layout）
 *  导出:   xsnap::AppEntry、xsnap::AppTable、xsnap::AppCount
 *  不变量: 入口表覆盖 26 篇 §2.3 的六个示例
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#ifndef XGUI_TOOLS_XSNAPSHOT_APPS_H
#define XGUI_TOOLS_XSNAPSHOT_APPS_H

#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/Widget.h"

namespace xsnap {

/// 一个示例的快照入口。
struct AppEntry {
    const char* name;                                       ///< 示例名（基线文件名）
    bool (*build)(XgWidget* outRoot, XgLayout* outLayout);  ///< 装配"可截图"状态
};

/// 六个示例的入口表（顺序 = 报告顺序 = 基线文件顺序）。
const AppEntry* AppTable();

/// 入口表长度。
int32_t AppCount();

}  // namespace xsnap

#endif /* XGUI_TOOLS_XSNAPSHOT_APPS_H */
