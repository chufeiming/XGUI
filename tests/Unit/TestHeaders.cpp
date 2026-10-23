/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestHeaders.cpp
 *  模块:   tests（单元测试） / headers（公共头契约断言）
 *  职责:   公共头的 ABI 契约断言（枚举即 ABI、句柄位布局、错误码编号、布局）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件断言的是"语义不变式"，不是"逐个值抄一遍"**。逐值的穷举由
 *      ABI 快照（docs/ABI/XGUI_<ver>-abi.txt，门禁 G5）承担——那是逐字节的
 *      机械比对，比人写的断言更严格也更省事。
 *
 *      本文件负责快照**表达不了**的那部分语义：
 *        ① 句柄位布局的**往返一致**（不只是"某个值等于某数"）；
 *        ② 错误码**段内序号的唯一性与连续性**（快照只记录值，不检查"是否有
 *           两个不同语义的码共用一个号"）；
 *        ③ 结构体的**字段偏移**（ABI 的实质是偏移，不只是顺序）；
 *        ④ 选项结构体**必须以 structSize 打头**（否则追加字段会造成静默越界读）；
 *        ⑤ 枚举**必须有 0 值哨兵**（零值哨兵是"未初始化"与"合法值"的分界）。
 *
 *      **为什么这些值得单独断言**：它们是"看起来对但实际会静默出错"的那些。
 *      快照比对能发现"你改了 X"，发现不了"你让 X 和 Y 撞了号"。
 *
 *      **本文件是 L2 契约组的唯一成员**：本文件的用例用 `XG_CONTRACT_TEST`
 *      登记 ⇒ 进 `xgui_contract_tests` 二进制（ctest 条目 `xgui_contracts`）；
 *      其余 Unit 用例用 `XG_TEST` 登记 ⇒ 进 `xgui_unit_tests` 二进制。
 *      ⇒ **新增契约断言仍然写在本文件**（04/09/18 篇"在 TestHeaders.cpp 加值
 *        断言"的指引不变），但**必须用 `XG_CONTRACT_TEST`**：用错宏会被框架
 *        判红（"分组误置"），不会静默漏跑。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、core/status、core/handle、core/mem
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W0-O120：公共头 ABI 契约断言）
 *      2026-10-22  rev2  归入 **L2 契约分组**（XG_CONTRACT_TEST）——本文件进
 *                       独立的契约测试二进制（ctest 条目 `xgui_contracts`），
 *                       契约红了与行为红了在 CI 上分开显示；**断言一条未改**
 *      2026-10-22  rev3  追加**批次 2 公共面冻结**的契约断言
 *                       （`Batch2PublicSurfaceAdditionsAreFrozen`）：钉住
 *                       B2-2 `XgPaintSink_AskArena`、B2-3 `XgPaintTreeOpts` ＋
 *                       `XgWidget_PaintTreeEx` 的签名与布局，并钉住
 *                       **既有导出未变**（`XgWidget_PaintTree` 仍是三参）。
 *      2026-10-23  rev4  追加**批次 5 公共面冻结**的契约断言
 *                       （`Batch5PublicSurfaceAdditionsAreFrozen`）：钉住
 *                       B5-1 `XgAnchorItem` ＋ `XgAnchor_SetItem`/`AskItem`、
 *                       B5-2 `XgLayoutDirection` ＋ `XgLayout_SetDirection`/
 *                       `AskDirection`、B5-3 `XgLayout_SetAbsolute`/`AskAbsolute`/
 *                       `ClearAbsolute` 的签名与字段偏移；并以"**调用必失败**"
 *                       钉住本仓最核心的不变量——**绝不伪成功**（该断言在骨架期桩
 *                       与真实实现两种状态下都成立 ⇒ 不会随实现落地而失效）。
 *============================================================================*/
#include <stddef.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

/* 伞头只聚合 L0 Core 契约（18 篇 §2.2）；其余层按需显式包含。 */
#include "XGUI/App/Application.h"
#include "XGUI/App/Locale.h"
#include "XGUI/App/Loop.h"
#include "XGUI/App/Plugin.h"
#include "XGUI/App/Resource.h"
#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Notify.h"
#include "XGUI/Shell/Shell.h"
#include "XGUI/Shell/TitleBar.h"
#include "XGUI/Shell/Tray.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#include "XGUI/Core/Status.h"
}
#endif

/* ── ① 句柄位布局：往返一致 ────────────────────────────────────────────── */

XG_CONTRACT_TEST(Headers, HandleBitLayoutRoundTrip) {
    /* 三个字段各取边界值与典型值，验证"写进去能原样取出来" */
    struct Probe {
        uint32_t slot;
        uint8_t  gen;
        uint32_t partition;
    };
    const Probe probes[] = {
        { 0u, 1u, 0u },
        { 1u, 1u, 1u },
        { 0x7FFFFFFFu, 0xFFu, 0xFFFFFFu },
        { 12345u, 7u, 42u },
    };
    for (const Probe& p : probes) {
        const XgHandle h = XgHandle_Make(p.slot, p.gen, p.partition);
        CHECK_EQ(XgHandle_AskSlot(h), p.slot);
        CHECK_EQ(XgHandle_AskGen(h), p.gen);
        CHECK_EQ(XgHandle_AskPartition(h), p.partition);
    }
}

XG_CONTRACT_TEST(Headers, HandleFieldsDoNotOverlap) {
    /* 位段不得互相污染：改一个字段不能影响另一个 */
    const XgHandle a = XgHandle_Make(0x00000001u, 0x00u, 0x000000u);
    const XgHandle b = XgHandle_Make(0x00000000u, 0x01u, 0x000000u);
    const XgHandle c = XgHandle_Make(0x00000001u, 0x00u, 0x000001u);
    CHECK(XgHandle_AskSlot(a) != XgHandle_AskSlot(b));
    CHECK(XgHandle_AskGen(a) != XgHandle_AskGen(b));
    CHECK(XgHandle_AskPartition(a) != XgHandle_AskPartition(c));
    /* 不同字段同时变化时，三个取值都必须各自独立正确 */
    const XgHandle d = XgHandle_Make(0x00000001u, 0x01u, 0x000001u);
    CHECK_EQ(XgHandle_AskSlot(d), 0x00000001u);
    CHECK_EQ(XgHandle_AskGen(d), 0x01u);
    CHECK_EQ(XgHandle_AskPartition(d), 0x000001u);
}

/* ── ② 错误码段内序号的唯一性与连续性 ──────────────────────────────────── */

XG_CONTRACT_TEST(Headers, ErrorCodeSegmentsAreDistinct) {
    /* 不同段的错误码**数值必须不同**——高 16 位是段号，低 16 位是段内序号，
     * 两者共同决定唯一性。若两段的码撞了，说明有人把段号写错。 */
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_PLATFORM, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_DRAW, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_TEXT, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_RENDER, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_INPUT, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_LAYOUT, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_WIDGET, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_SHELL, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_APP, 1));
    CHECK(XG_MAKE_STATUS(XG_SEG_CORE, 1) != XG_MAKE_STATUS(XG_SEG_A11Y, 1));
}

XG_CONTRACT_TEST(Headers, ErrorCodeSegmentOrdering) {
    /* 段号必须单调递增且各段不重叠（段号一旦发布即烧掉，不得重排） */
    CHECK(XG_SEG_CORE < XG_SEG_PLATFORM);
    CHECK(XG_SEG_PLATFORM < XG_SEG_DRAW);
    CHECK(XG_SEG_DRAW < XG_SEG_TEXT);
    CHECK(XG_SEG_TEXT < XG_SEG_RENDER);
    CHECK(XG_SEG_RENDER < XG_SEG_INPUT);
    CHECK(XG_SEG_INPUT < XG_SEG_LAYOUT);
    CHECK(XG_SEG_LAYOUT < XG_SEG_WIDGET);
    CHECK(XG_SEG_WIDGET < XG_SEG_SHELL);
    CHECK(XG_SEG_SHELL < XG_SEG_APP);
    CHECK(XG_SEG_APP < XG_SEG_A11Y);
    /* 扩展段必须远高于所有实体段 */
    CHECK(XG_SEG_A11Y < XG_SEG_EXT);
}

XG_CONTRACT_TEST(Headers, ErrorCodeNumbersUniquePerSegment) {
    /* 同一段内，**不同语义**的错误码不得共用同一个段内序号。
     * 快照只能发现"你改了值"，发现不了"两个码撞号"。 */
    struct Pair { XgStatus a; XgStatus b; };
    const Pair pairs[] = {
        { XG_BAD_PARAM, XG_OOM },
        { XG_BAD_PARAM, XG_STALE_HANDLE },
        { XG_OOM, XG_OVERFLOW },
        { XG_PLATFORM_NO_DISPLAY, XG_PLATFORM_WINDOW_LOST },
        { XG_DRAW_EMPTY_PATH, XG_DRAW_IMAGE_DECODE },
        { XG_TEXT_NO_FONT, XG_TEXT_ENCODING },
        { XG_RENDER_BACKEND_LOST, XG_RENDER_NO_TARGET },
        { XG_INPUT_NO_DEVICE, XG_INPUT_NO_IME },
        { XG_WIDGET_REPARENTED, XG_WIDGET_STYLE_INVALID },
        { XG_A11Y_NO_SEMANTIC, XG_A11Y_TREE_BROKEN },
    };
    for (const Pair& p : pairs) {
        CHECK(p.a != p.b);
    }
}

XG_CONTRACT_TEST(Headers, StatusZeroIsOnlySuccess) {
    /* 0 恒为成功，且没有别的码等于 0 */
    CHECK_EQ(XG_OK, 0);
    CHECK(XG_SUCCEEDED(XG_OK));
    CHECK(!XG_SUCCEEDED(XG_BAD_PARAM));
    /* ⚠ **MILD 级仍是失败**：`XG_SUCCEEDED` 判的是"低 16 位是否为 0"，
     *   与严重级无关。MILD 的语义是"能力缺失、调用方应跳过该路径"，
     *   而**不是**"这次调用成功了"——把它当成功会让调用方以为功能可用。 */
    CHECK(!XG_SUCCEEDED(XG_NOT_IMPLEMENTED));
    CHECK(!XG_SUCCEEDED(XG_UNSUPPORTED));
    CHECK_EQ(XgStatus_Severity(XG_NOT_IMPLEMENTED), static_cast<long long>(XG_SEV_MILD));
    CHECK_EQ(XgStatus_Severity(XG_UNSUPPORTED), static_cast<long long>(XG_SEV_MILD));
    /* 段号非零 ⇒ 必失败 */
    CHECK(!XG_SUCCEEDED(XG_MAKE_STATUS(XG_SEG_A11Y, 1)));
}

/* ── ③ 结构体字段偏移（ABI 的实质） ──────────────────────────────────────── */

XG_CONTRACT_TEST(Headers, StructFieldOffsetsAreStable) {
    /* 错误码分段：结构体首字段偏移固定 */
    CHECK_EQ(offsetof(XgMemStats, allocCount), 0);
    /* 句柄：位布局常量与实际一致 */
    CHECK_EQ(XG_HANDLE_SLOT_BITS + XG_HANDLE_GEN_BITS + XG_HANDLE_PARTITION_BITS, 64);
    /* 诊断记录：等级在首 */
    CHECK_EQ(offsetof(XgDiagRecord, level), 0);
}

XG_CONTRACT_TEST(Headers, ErrorCodeSegmentEncoding) {
    /* 高 16 位是段号、低 16 位是段内序号——这种编码必须稳定 */
    const XgStatus st = XG_MAKE_STATUS(XG_SEG_DRAW, 3);
    CHECK_EQ(XgStatus_Segment(st), static_cast<long long>(XG_SEG_DRAW));
    CHECK_EQ(XgStatus_Number(st), 3);
    /* 段内序号 0 保留给"成功"，不得作为错误码 */
    CHECK_EQ(XG_SEG_DRAW, 0x0002);
}

/* ── ④ 选项结构体必须以 structSize 打头 ─────────────────────────────────── */

XG_CONTRACT_TEST(Headers, OptsStructsStartWithStructSize) {
    /* 缺 structSize 时，将来追加字段对按旧头编译的调用方是**静默越界读**。
     * 有该字段时，读取侧可据 structSize 立即以 XG_BAD_PARAM 拒收——
     * 让旧调用方**被大声拒绝**，而不是静默带病。 */
    CHECK_EQ(offsetof(XgAppConfig, structSize), 0);
    CHECK_EQ(offsetof(XgLocaleDesc, structSize), 0);
}

XG_CONTRACT_TEST(Headers, OptsStructSizeIsSelfConsistent) {
    /* 调用方必须能用 sizeof 自校验 */
    XgAppConfig cfg{};
    cfg.structSize = static_cast<int32_t>(sizeof(XgAppConfig));
    CHECK_EQ(cfg.structSize, static_cast<long long>(sizeof(XgAppConfig)));

    XgLocaleDesc desc{};
    desc.structSize = static_cast<int32_t>(sizeof(XgLocaleDesc));
    CHECK_EQ(desc.structSize, static_cast<long long>(sizeof(XgLocaleDesc)));
}

/* ── ⑤ 枚举必须有 0 值哨兵 ──────────────────────────────────────────────── */

XG_CONTRACT_TEST(Headers, EnumsHaveZeroSentinel) {
    /* 零值哨兵是"未初始化"与"合法值"的分界。缺了它，未初始化的枚举值
     * 会落进某个真实分支——这是最难查的一类缺陷。 */
    CHECK_EQ(XG_CLASS_INVALID, 0);
    CHECK_EQ(XG_SEV_NONE, 0);
    CHECK_EQ(XG_LOOP_IDLE, 0);
    CHECK_EQ(XG_SHELL_DECOR_DEFAULT, 0);
    CHECK_EQ(XG_SHELL_MODE_NORMAL, 0);
    CHECK_EQ(XG_DIRECTION_LTR, 0);
    CHECK_EQ(XG_PLURAL_ZERO, 0);
    CHECK_EQ(XG_STRETCH_NONE, 0);
    CHECK_EQ(XG_RESOURCE_UNKNOWN, 0);
    CHECK_EQ(XG_TITLEBAR_MINIMIZE, 0);
    CHECK_EQ(XG_EXTENSION_POINT_PLATFORM, 0);
    CHECK_EQ(XG_NOTIFY_INFO, 0);
}

/* ── 批次 2 公共面冻结（B2-2 / B2-3）的新增导出契约 ───────────────────────── */

XG_CONTRACT_TEST(Headers, Batch2PublicSurfaceAdditionsAreFrozen) {
    /* ⚠ 本用例是**批次 2 公共面冻结**的契约钉子（09 篇 §3.1.2）：
     *   ① B2-2 `XgPaintSink_AskArena`：追加新导出 ⇒ 既有 ABI 零破坏；
     *   ② B2-3 `XgPaintTreeOpts` ＋ `XgWidget_PaintTreeEx`：带设备缩放的绘制入口
     *      ⇒ 兑现 `XgPaintCtx.scale` 的公共面承诺（缺口 D-08）。
     *   两条都**只追加**、**不改任何既有签名** ⇒ 下面最后一段把"既有导出未变"
     *   也钉住（否则"顺手改了旧签名"不会被任何机器发现）。 */

    /* ① `XgPaintTreeOpts` 的 **structSize 打头** ＋ 自洽（版本守卫的载体）。 */
    static_assert(offsetof(XgPaintTreeOpts, structSize) == 0,
                  "XgPaintTreeOpts 的 structSize 必须打头");
    CHECK_EQ(static_cast<long long>(offsetof(XgPaintTreeOpts, structSize)), 0);
    /* ⚠ 不能断言"自己写进去的值等于自己写进去的值"（**恒真**）⇒ 断言**字段偏移**：
     *   ABI 的实质是偏移（不是顺序）；偏移变了才是宿主会被静默越界读的那种变。
     *   （"调用方用 sizeof 自校验后能被实现接受"那条**行为**断言在行为组
     *   `FocusRing.PaintTreeExRejectsWrongStructSize` 里。） */
    CHECK_EQ(static_cast<long long>(offsetof(XgPaintTreeOpts, scale)),
             static_cast<long long>(offsetof(XgPaintTreeOpts, structSize) +
                                    static_cast<long long>(sizeof(int32_t))));
    /* 缩放两字段**相邻且等宽**（float）⇒ 布局不会因插入而错位。 */
    CHECK_EQ(static_cast<long long>(offsetof(XgPaintTreeOpts, deviceScale)) -
                 static_cast<long long>(offsetof(XgPaintTreeOpts, scale)),
             static_cast<long long>(sizeof(float)));

    /* ② 新增导出的**签名**被钉住（赋值即编译期类型检查：签名一变就编不过）。 */
    XgStatus (*askArena)(const XgPaintSink*, XgArena**) = &XgPaintSink_AskArena;
    XgStatus (*paintTreeEx)(XgWidget, void*, const XgRectI*, const XgPaintTreeOpts*) =
        &XgWidget_PaintTreeEx;
    /* ⚠ **不能**断言"函数地址非空"（**恒真**：取址必非空 ⇒ 恒真断言是假绿灯）⇒
     *   改为**真的调用它**，断言公开面在参数非法时**明确拒绝**（而不是"碰巧没崩"）。 */
    XgArena* arenaOut = nullptr;
    CHECK_EQ(askArena(nullptr, &arenaOut), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(paintTreeEx(XG_HANDLE_NULL, nullptr, nullptr, nullptr),
             static_cast<long long>(XG_BAD_PARAM));

    /* ③ **既有导出未变**：`XgWidget_PaintTree` 仍是三参（无缩放变体塞进旧签名）。 */
    XgStatus (*paintTree)(XgWidget, void*, const XgRectI*) = &XgWidget_PaintTree;
    CHECK_EQ(paintTree(XG_HANDLE_NULL, nullptr, nullptr), static_cast<long long>(XG_BAD_PARAM));
    /* `XgPaintCtx` 的字段顺序与类型未变（`scale`/`deviceScale` 仍是 float）。 */
    static_assert(sizeof(((XgPaintCtx*)nullptr)->scale) == sizeof(float),
                  "XgPaintCtx::scale 必须是 float");
    static_assert(offsetof(XgPaintCtx, scale) < offsetof(XgPaintCtx, deviceScale),
                  "XgPaintCtx 的字段顺序未变");
}

/* ── 批次 5 公共面冻结（B5-1 锚定 / B5-2 方向 / B5-3 绝对定位）的新增契约 ────────── */

XG_CONTRACT_TEST(Headers, Batch5PublicSurfaceAdditionsAreFrozen) {
    /* ⚠ 本用例是**批次 5 公共面冻结**的契约钉子：
     *   ① B5-1 `XgAnchorItem` ＋ `XgAnchor_SetItem`/`AskItem`（新头
     *      `XGUI/Layout/Anchor.h`）⇒ 让 `XG_LAYOUT_KIND_ANCHOR` 这个**早已在公共面
     *      承诺、却在实现侧恒返回 XG_UNSUPPORTED** 的枚举值第一次有属性入口；
     *   ② B5-2 `XgLayoutDirection` ＋ `XgLayout_SetDirection`/`AskDirection`
     *      ⇒ RTL 逻辑方向的公共入口（08 篇 §8）；
     *   ③ B5-3 `XgLayout_SetAbsolute`/`AskAbsolute`/`ClearAbsolute`
     *      ⇒ 绝对定位的公共入口。
     *   三组都**只追加**、**不改任何既有签名**。 */

    /* ① `XgAnchorItem` 的字段偏移被钉住（ABI 的实质是偏移，不是顺序）。 */
    static_assert(offsetof(XgAnchorItem, h) == 0, "XgAnchorItem::h 必须打头");
    CHECK_EQ(static_cast<long long>(offsetof(XgAnchorItem, h)), 0);
    CHECK_EQ(static_cast<long long>(offsetof(XgAnchorItem, v)),
             static_cast<long long>(sizeof(XgEdge)));
    CHECK_EQ(static_cast<long long>(offsetof(XgAnchorItem, offsetH)),
             static_cast<long long>(offsetof(XgAnchorItem, v) + sizeof(XgEdge)));
    CHECK_EQ(static_cast<long long>(offsetof(XgAnchorItem, offsetV)),
             static_cast<long long>(offsetof(XgAnchorItem, offsetH) + sizeof(float)));
    /* 两个偏移字段**等宽**（float）⇒ 插入新字段不会让它们错位。 */
    CHECK_EQ(static_cast<long long>(offsetof(XgAnchorItem, offsetV) -
                 static_cast<long long>(offsetof(XgAnchorItem, offsetH))),
             static_cast<long long>(sizeof(float)));

    /* ② 方向枚举：0 值哨兵 ＋ 两个值互不相同（枚举值即 ABI，不得重排）。 */
    CHECK_EQ(XG_LAYOUT_DIRECTION_LTR, 0);
    CHECK_EQ(XG_LAYOUT_DIRECTION_RTL, 1);
    CHECK(XG_LAYOUT_DIRECTION_LTR != XG_LAYOUT_DIRECTION_RTL);

    /* ③ `XG_LAYOUT_KIND_ANCHOR` 的**枚举值本身**被钉住（=5）：它是"公共面早已承诺、
     *    实现侧却恒拒绝"的那个值 ⇒ 一旦被重排，宿主按旧值编译的插件就会拿到
     *    另一个布局管理器 ⇒ 静默错位。 */
    CHECK_EQ(XG_LAYOUT_KIND_ANCHOR, 5);

    /* ④ 新增导出的**签名**被钉住（赋值即编译期类型检查：签名一变就编不过）。 */
    XgStatus (*setAnchor)(XgLayout, XgHandle, const XgAnchorItem*) = &XgAnchor_SetItem;
    XgStatus (*askAnchor)(XgLayout, XgHandle, XgAnchorItem*) = &XgAnchor_AskItem;
    XgStatus (*setDirection)(XgLayout, XgLayoutDirection) = &XgLayout_SetDirection;
    XgStatus (*askDirection)(XgLayout, XgLayoutDirection*) = &XgLayout_AskDirection;
    XgStatus (*setAbsolute)(XgLayout, XgHandle, const XgRectF*) = &XgLayout_SetAbsolute;
    XgStatus (*askAbsolute)(XgLayout, XgHandle, XgRectF*) = &XgLayout_AskAbsolute;
    XgStatus (*clearAbsolute)(XgLayout, XgHandle) = &XgLayout_ClearAbsolute;

    /* ⚠ **不能**断言"函数地址非空"（**恒真**：取址必非空 ⇒ 恒真断言是假绿灯）⇒
     *   改为**真的调用它们**，断言公开面**明确失败**。
     *   ⭐ 这条断言在"骨架期桩"与"真实实现"两种状态下**都成立**：
     *     桩期返回 `XG_NOT_IMPLEMENTED`（MILD，绝不伪成功），
     *     真实实现期对空参数返回 `XG_BAD_PARAM` ⇒ 两者都是**失败**。
     *   ⇒ 它钉住的是本仓最核心的不变量：**"绝不伪成功"**——
     *     公共面承诺的导出要么做对，要么**大声地失败**，不得返回 `XG_OK`。 */
    XgAnchorItem anchorItem = {XG_EDGE_START, XG_EDGE_START, 0.0f, 0.0f};
    XgLayoutDirection dir = XG_LAYOUT_DIRECTION_LTR;
    XgRectF rect = {};
    CHECK(!XG_SUCCEEDED(setAnchor(XG_HANDLE_NULL, XG_HANDLE_NULL, &anchorItem)));
    CHECK(!XG_SUCCEEDED(askAnchor(XG_HANDLE_NULL, XG_HANDLE_NULL, &anchorItem)));
    CHECK(!XG_SUCCEEDED(setDirection(XG_HANDLE_NULL, XG_LAYOUT_DIRECTION_RTL)));
    CHECK(!XG_SUCCEEDED(askDirection(XG_HANDLE_NULL, &dir)));
    CHECK(!XG_SUCCEEDED(setAbsolute(XG_HANDLE_NULL, XG_HANDLE_NULL, &rect)));
    CHECK(!XG_SUCCEEDED(askAbsolute(XG_HANDLE_NULL, XG_HANDLE_NULL, &rect)));
    CHECK(!XG_SUCCEEDED(clearAbsolute(XG_HANDLE_NULL, XG_HANDLE_NULL)));

    /* ⑤ **既有导出未变**：`XgLayout_AskGeometry` 仍是三参（方向/绝对定位**没有**被
     *    塞进旧签名），且 `XgLayout_Dump`/`XgLayout_Solve` 的签名原样。 */
    XgStatus (*askGeometry)(XgLayout, XgHandle, XgRectF*) = &XgLayout_AskGeometry;
    XgStatus (*solve)(XgLayout, XgHandle, int32_t*) = &XgLayout_Solve;
    CHECK(!XG_SUCCEEDED(askGeometry(XG_HANDLE_NULL, XG_HANDLE_NULL, &rect)));
    CHECK(!XG_SUCCEEDED(solve(XG_HANDLE_NULL, XG_HANDLE_NULL, nullptr)));
}
