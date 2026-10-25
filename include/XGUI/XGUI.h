/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   XGUI.h
 *  模块:   xgui（伞头） / version
 *  职责:   版本标识与基础契约聚合
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **伞头只聚合，不引入实现**：包含本头即可拿到 L0 Core 契约，其余模块头
 *      由调用方按需包含（避免全量包含拖慢编译，也避免模块间隐式耦合）。
 *
 *      **版本三元组 + ABI 标签分开**：ABI 冻结粒度是 minor（18 篇 §3），故 ABI
 *      版本单独常量化，便于门禁 G5 与快照文件对账。
 *
 *      **骨架期约定**：尚未实现的 API 一律返回 XG_NOT_IMPLEMENTED（MILD 级），
 *      绝不返回伪成功——否则并行开发期会出现"编译过、行为错"的假绿灯。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/diag、core/thread、core/class
 *  导出:   XGUI_VERSION_*、XGUI_ABI_VERSION、XgVersion_Ask
 *  不变量: ABI 版本随 minor 递增；骨架期所有未实现 API 返回 XG_NOT_IMPLEMENTED
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段一：基础契约聚合）
 *      2026-10-22  rev2  **升 minor 0.5.0 → 0.6.0**（批次 2 公共面冻结落地）：
 *                      公共面**纯追加**（`XgPaintSink_AskArena` ＋
 *                      `XgPaintTreeOpts`/`XgWidget_PaintTreeEx`），**不改任何既有
 *                      签名** ⇒ 按 18 篇 §3 的"ABI 冻结粒度 = minor"口径，
 *                      同一个版本名不得对应两套 ABI ⇒ 随之升 minor 并重拍快照。
 *      2026-10-23  rev3  **升 minor 0.6.0 → 0.7.0**（批次 3 公共面冻结落地）：
 *                      公共面**纯追加**（`XgSurface_AskPixelBuffer`：CPU 可见像素
 *                      缓冲的唯一公共通路 ⇒ 宿主此前**无法**从离屏表面取像素），
 *                      另补 `XgWindow_Show` 的 `XG_UNSUPPORTED` 一档（后端没有
 *                      窗口系统时**明确拒绝**，不谎报可见；**纯文档**、不改签名）。
 *      2026-10-23  rev4  **升 minor 0.7.0 → 0.8.0**（批次 4 公共面冻结落地）：
 *                      公共面**纯追加**（`XgWidget_SyncLayoutGeometry`：把 L6 布局
 *                      算出的几何**回写**到 L7 控件 bounds 的唯一公共通路 ⇒
 *                      在此之前控件 bounds 恒 0×0 ⇒ 默认绘制器一条命令都不产出
 *                      ⇒ 公共面「样式 → 绘制」链结构性不可达，缺口 D-13/D-16），
 *                      **不改任何既有签名**。
 *      2026-10-23  rev5  **升 minor 0.8.0 → 0.9.0**（批次 5 公共面冻结落地）：
 *                      公共面**纯追加**（`XGUI/Layout/Anchor.h` 新头：
 *                      `XgAnchorItem` ＋ `XgAnchor_SetItem`/`AskItem` ⇒ 让
 *                      `XG_LAYOUT_KIND_ANCHOR` 这个**早已在公共面承诺、却在实现侧
 *                      恒返回 XG_UNSUPPORTED** 的枚举值第一次有属性入口；
 *                      `XgLayoutDirection` ＋ `XgLayout_SetDirection`/`AskDirection`
 *                      ⇒ RTL 逻辑方向的公共入口；`XgLayout_SetAbsolute`/
 *                      `AskAbsolute`/`ClearAbsolute` ⇒ 绝对定位的公共入口），
 *                      **不改任何既有签名** ⇒ 按 18 篇 §3 的"ABI 冻结粒度 = minor"
 *                      口径，同一个版本名不得对应两套 ABI ⇒ 随之升 minor 并重拍快照。
 *      2026-10-24  rev6  **升 minor 0.9.0 → 0.10.0**（批次 6 公共面冻结落地）：
 *                      公共面**纯追加**（`XGUI/App/PluginAbi.h` 新头：插件 ABI 的能力
 *                      等级与注册契约；`XGUI/Text/Font.h` ＋ `XGUI/Text/FontDb.h` 的字体
 *                      源注入面；`XGUI/Widget/Widget.h` 的 `XgWidget_SetBounds` ——
 *                      控件根矩形的唯一公共写入面），**不改任何既有签名** ⇒ 随之升
 *      2026-10-24  rev7  **升 minor 0.10.0 → 0.11.0**（批次 7 公共面落地）：**纯追加**
 *                      `XGUI/Core/Scope.h` ＋ `XGUI/Shell/Backend.h`；**不改既有签名**。
 *                      minor 并重拍快照（旧基线不留）。
 *      2026-10-24  rev8  **升 minor 0.11.0 → 0.12.0**（批次 9a 公共面冻结落地）：
 *                      **纯追加**三条——`XgPlatform_AskTheme`（`XGUI/Platform/Theme.h`）、
 *                      `XgHiDpi_Bind`（`XGUI/Platform/HiDpi.h`）、
 *                      `XG_ROLE_TABS_DEFAULT`（`XGUI/Widget/Tabs.h`），
 *                      **不改任何既有签名/枚举值/结构体字段** ⇒ 随之重拍快照
 *                      （旧基线不留：同版本名只对应一套 ABI）。
 *      2026-10-24  rev9  **升 minor 0.12.0 → 0.13.0**（批次 9b 公共面冻结落地 · 议题三）：
 *                      `XGUI/Platform/Surface.h` **纯追加**——几何类型 `XgSurfaceGeometry`
 *                      由**层内私有头迁入**（公共面是**唯一定义处** ⇒ 不造"同名两份
 *                      真相"；字段名/顺序/类型**逐字不变** ⇒ 布局不变）＋ 像素序宏
 *                      `XG_PIXEL_ORDER_*` 一并迁入（通道序代码已是公共 ABI）＋ 两个
 *                      新导出 `XgSurface_AskGeometry` / `XgSurface_Resize`（薄转发，
 *                      **不落桩**），**不改任何既有签名/枚举值/字段** ⇒ 随之重拍快照
 *                      （旧基线不留：同版本名只对应一套 ABI）。
 *      2026-10-25  rev11 **升 minor 0.14.0 → 0.15.0**（W-CAP64 能力位 64 位查询面）：
 *                      `XGUI/Platform/Platform.h` **纯追加** `XgPlatform_AskCaps64`
 *                      / `XgPlatform_HasCap64`（域 4 的位 32–39 由此可查 ⇒ 此前
 *                      "宏在公共面却查不到"的静默陷阱消除）＋ 既有两个 32 位接口的
 *                      契约**明文写出 32 位限制**（**签名与语义一字未动** ⇒
 *                      既有调用方零影响），**不改任何既有签名/枚举值/字段**
 *                      ⇒ 随之重拍快照（旧基线不留：同版本名只对应一套 ABI）。
 *      2026-10-25  rev10 **升 minor 0.13.0 → 0.14.0**（W-COLOR 彩色字体 COLR/CBDT）：
 *                      `XGUI/Text/Font.h` **纯追加**枚举 `XgGlyphBitmapFormat`
 *                      （彩色位图的数据格式：PNG / 原始 BGRA）＋ `XGUI/Text/Glyph.h`
 *                      **纯追加**`XG_TEXT_FLAG_COLOR_GLYPH`（彩色**默认关闭**的显式
 *                      开关）、`XgColorLayer` / `XgColorPaletteEntry` / `XgColorBitmap`
 *                      三个结构体与 `XgGlyph_AskColorLayers` / `AskColorPalette` /
 *                      `AskColorBitmap` 三个导出（06 篇 §3.5），**不改任何既有签名/
 *                      枚举值/结构体字段** ⇒ 随之重拍快照（旧基线不留）。
 *============================================================================*/
#ifndef XGUI_XGUI_H
#define XGUI_XGUI_H

/* ── 基础契约聚合（伞头只聚合公共头，不含实现） ── */
#include "XGUI/Core/Class.h"   ///< 对象类枚举与亲和查询
#include "XGUI/Core/Diag.h"    ///< 断言与诊断
#include "XGUI/Core/Handle.h"  ///< 对象句柄与位布局
#include "XGUI/Core/Mem.h"     ///< 分配器注入与 Arena
#include "XGUI/Core/Status.h"  ///< 错误码与严重级
#include "XGUI/Core/Thread.h"  ///< 线程标识与亲和性

/// 主版本号：允许不兼容变更（ABI 可破）
#define XGUI_VERSION_MAJOR 0
/// 次版本号：ABI 冻结粒度（18 篇 §3：随 minor tag 入库快照）
#define XGUI_VERSION_MINOR 15
/// 修订号：仅缺陷修复与内部实现调整
#define XGUI_VERSION_PATCH 0

/// ABI 版本常量（高 16 位主版本 + 低 16 位次版本）
/// 用途：插件/存档在加载时与运行时库对账，避免版本错配静默出错
#define XGUI_ABI_VERSION ((XGUI_VERSION_MAJOR << 16) | XGUI_VERSION_MINOR)

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 版本查询（三者均可空，忽略不关心的分量）。[STABLE]
 * @param[out] major 主版本号（可空）。
 * @param[out] minor 次版本号（可空）。
 * @param[out] patch 修订号（可空）。
 * @return 无。
 * @note 纯查表，无副作用。
 */
void XgVersion_Ask(int32_t* major, int32_t* minor, int32_t* patch);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_XGUI_H */
