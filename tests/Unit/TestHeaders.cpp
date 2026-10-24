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
 *      2026-10-23  rev5  追加**批次 6 议题四**的契约断言
 *                       （`Batch6WidgetSetBoundsPublicSurfaceIsFrozen`）：钉住
 *                       `XgWidget_SetBounds`（写控件分配矩形 ⇒ 根容器尺寸的公共
 *                       来源）的签名，并以"**调用必失败**"写法钉住"绝不伪成功"
 *                       （桩期与实现期都成立）；同时钉住**既有导出未变**
 *                       （`XgWidget_AskBounds`/`XgWidget_SyncLayoutGeometry`）。
 *      2026-10-23  rev6  追加**批次 6 议题二与议题一**的契约断言
 *                       （`Batch6PluginAbiPublicSurfaceIsFrozen`、
 *                       `Batch6FontSourceInjectionPublicSurfaceIsFrozen`）：
 *                       ① 插件 ABI 面 —— 双符号名（宿主按名取符号 ⇒ 改名即生态
 *                          断裂）、`XgPluginAbiInfo`/`XgPluginAbiVerdict` 的**字段
 *                          偏移**（ABI 的实质是偏移）、`XG_PLUGIN_REJECT_*` 与
 *                          `XG_ARCH_*` 的**枚举值**（枚举值即 ABI）、两个新导出的签名；
 *                       ② 字体源注入面 —— TEXT 段错误码 6/7/8 的**段内序号**
 *                          （只追加不复用）、能力位 `XG_FONT_CAP_*` 的**位值**
 *                          （常量即契约，宿主按位探测）、新增导出的签名；
 *                       两者同样以"**调用必失败**"写法钉住"绝不伪成功"，并钉住
 *                       **既有导出未变**。
 *                       ⚠ **本文件曾被三组并发写**（插件 ABI / 控件根矩形 / 字体源
 *                          注入各写一段）⇒ 违反互斥路权 ⇒ 已**收归负责人独占**
 *                          （AGENTS §3.5）⇒ 收口时按名核对三条钉子**并存、无重复
 *                          include、互不覆盖**。
 *      2026-10-24  rev7  追加**批次 9a 公共面冻结**的契约断言
 *                       （`Batch9aPublicSurfaceAdditionsAreFrozen`）：钉住
 *                       ① `XgPlatform_AskTheme`（主题句柄的**公共取得入口**）的
 *                       **符号存在 ＋ 签名逐字一致**；② `XgHiDpi_Bind`（设备变换的
 *                       **公共绑定入口**）同上；③ `XG_ROLE_TABS_DEFAULT` 的**值**
 *                       （常量即契约）⇒ 与实现侧本就取的 `XG_A11Y_ROLE_TAB_LIST`
 *                       **天然一致**；并以「**纯参数触发的失败路径必须返回真实
 *                       错误码**」钉住"**绝不伪成功**"——本批三者的内部实现**均已
 *                       存在** ⇒ 公共面是**薄转发** ⇒ **不是**"调用必失败"型钉子。
 *      2026-10-24  rev8  追加**批次 9b 公共面冻结（议题三）**的契约断言
 *                       （`Batch9bSurfaceGeometryPublicSurfaceIsFrozen`）：钉住
 *                       ① `XgSurfaceGeometry` **住在公共面**（`XGUI/Platform/Surface.h`）
 *                       ——**字段偏移逐字钉住**（ABI 的实质是偏移；迁移 ⇒ 布局不变）；
 *                       ② 像素序宏 `XG_PIXEL_ORDER_*` 的**值**（常量即契约，且它们
 *                       已随几何类型迁入公共面 ⇒ 值域**可公开解读**）；
 *                       ③ 两个新导出 `XgSurface_AskGeometry` / `XgSurface_Resize`
 *                       的**符号存在 ＋ 签名逐字一致**；④ 以「**纯参数触发的失败
 *                       路径必返回真实错误码**」钉住"绝不伪成功"，并以**逐字节**比对
 *                       钉住"**失败不写出参**"（默认档 E0）。
 *============================================================================*/
#include <stddef.h>
#include <string.h>
#include <thread>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

/* 伞头只聚合 L0 Core 契约（18 篇 §2.2）；其余层按需显式包含。 */
#include "XGUI/App/Application.h"
#include "XGUI/App/Locale.h"
#include "XGUI/App/Loop.h"
#include "XGUI/App/Plugin.h"
#include "XGUI/App/PluginAbi.h"
#include "XGUI/App/Resource.h"
#include "XGUI/Core/Scope.h"
#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/HiDpi.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Theme.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Shell/Backend.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Notify.h"
#include "XGUI/Shell/Shell.h"
#include "XGUI/Shell/TitleBar.h"
#include "XGUI/Shell/Tray.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/FontDb.h"
#include "XGUI/Widget/Tabs.h"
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

/* ── 批次 6 议题二：通用插件 ABI（19 篇 §2.3）的新增公共面契约 ───────────────── */

XG_CONTRACT_TEST(Headers, Batch6PluginAbiPublicSurfaceIsFrozen) {
    /* ⚠ 本用例是**批次 6 议题二**（19 篇 §2.3）的契约钉子：
     *   ① 新头 `XGUI/App/PluginAbi.h`：**唯一格式**（复用已冻结的 `XgPluginDesc` /
     *      `XgHostApi` / `XgPluginEntryFn`，**签名一个字不改**）+ **双符号**
     *      （唯一必需的代码符号 `xg_plugin_entry_v1` ＋ 可选的只读数据符号
     *      `xg_plugin_abi_info_v1`）；
     *   ② `XgPluginAbiInfo` / `XgPluginAbiVerdict` 的**字段偏移**（ABI 的实质是偏移）；
     *   ③ `XG_PLUGIN_REJECT_*` / `XG_ARCH_*` 的**枚举值**（枚举值即 ABI）；
     *   ④ 两个新导出的**签名**（赋值即编译期类型检查）。
     *   全部**纯追加**：既有签名一条未动（末尾另有一段把"既有导出未变"钉住）。 */

    /* ① 双符号的名字被钉住（宿主按名取符号 ⇒ 改名 = 生态断裂）。 */
    CHECK(strcmp(XG_PLUGIN_ENTRY_SYMBOL, "xg_plugin_entry_v1") == 0);
    CHECK(strcmp(XG_PLUGIN_ABI_INFO_SYMBOL, "xg_plugin_abi_info_v1") == 0);

    /* ② `XgPluginAbiInfo`：`structSize` 打头（范围判定的载体）+ 四个等宽字段。 */
    static_assert(offsetof(XgPluginAbiInfo, structSize) == 0,
                  "XgPluginAbiInfo::structSize 必须打头");
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiInfo, structSize)), 0);
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiInfo, abiVersion)),
             static_cast<long long>(sizeof(uint32_t)));
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiInfo, archLevel)),
             static_cast<long long>(offsetof(XgPluginAbiInfo, abiVersion) + sizeof(uint32_t)));
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiInfo, flags)),
             static_cast<long long>(offsetof(XgPluginAbiInfo, archLevel) + sizeof(uint32_t)));
    /* 相邻字段**等宽**（uint32）⇒ 中间插入新字段不会让它们错位。 */
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiInfo, flags) -
                 static_cast<long long>(offsetof(XgPluginAbiInfo, archLevel))),
             static_cast<long long>(sizeof(uint32_t)));

    /* ③ `XgPluginAbiVerdict`：`structSize` 打头 + 八个等宽字段。 */
    static_assert(offsetof(XgPluginAbiVerdict, structSize) == 0,
                  "XgPluginAbiVerdict::structSize 必须打头");
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiVerdict, structSize)), 0);
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiVerdict, rejectReason)),
             static_cast<long long>(sizeof(uint32_t)));
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginAbiVerdict, providedExtensions)),
             static_cast<long long>(offsetof(XgPluginAbiVerdict, structSize) +
                                    static_cast<long long>(sizeof(uint32_t)) * 7));

    /* ④ 枚举值即 ABI：拒绝原因与指令集档位的值被钉住（只追加，不得重排）。 */
    CHECK_EQ(XG_PLUGIN_REJECT_NONE, 0);
    CHECK_EQ(XG_PLUGIN_REJECT_VERSION_INCOMPATIBLE, 1);
    CHECK_EQ(XG_PLUGIN_REJECT_VERSION_TOO_NEW, 2);
    CHECK_EQ(XG_PLUGIN_REJECT_METADATA_CONFLICT, 3);
    CHECK_EQ(XG_PLUGIN_REJECT_STRUCT_TOO_SMALL, 4);
    CHECK_EQ(XG_PLUGIN_REJECT_ARCH_UNKNOWN, 5);
    CHECK_EQ(XG_PLUGIN_REJECT_ARCH_UNSUPPORTED, 6);
    CHECK_EQ(XG_PLUGIN_REJECT_CAPABILITY_MISSING, 7);
    CHECK_EQ(XG_PLUGIN_REJECT_SYMBOL_MISSING, 8);
    CHECK_EQ(XG_PLUGIN_REJECT_POLICY, 9);
    CHECK_EQ(XG_PLUGIN_REJECT_COUNT, 10);
    CHECK_EQ(XG_ARCH_UNKNOWN, 0);
    CHECK_EQ(XG_ARCH_PORTABLE, 1);
    CHECK_EQ(XG_ARCH_BASELINE, 2);
    CHECK_EQ(XG_ARCH_EXTENDED, 3);
    CHECK_EQ(XG_ARCH_COUNT, 4);

    /* ⑤ 新增导出的**签名**被钉住（赋值即编译期类型检查：签名一变就编不过）。 */
    XgStatus (*verify)(uint32_t, uint32_t, uint32_t, const XgPluginAbiInfo*, const XgPluginDesc*,
                        XgPluginAbiVerdict*) = &XgPluginAbi_Verify;
    const char* (*explain)(uint32_t) = &XgPluginAbi_Explain;
    /* ⚠ **不能**断言"函数地址非空"（**恒真**：取址必非空 ⇒ 恒真断言是假绿灯）⇒
     *   改为**真的调用它**，断言公开面在参数非法时**明确失败**（而不是"碰巧没崩"）。
     *   ⭐ 这条断言在"骨架期桩"与"真实实现"两种状态下**都成立**：
     *     桩期返回 `XG_NOT_IMPLEMENTED`（MILD，绝不伪成功），
     *     真实实现期对空裁决指针返回 `XG_BAD_PARAM` ⇒ 两者都是**失败**。 */
    CHECK(!XG_SUCCEEDED(verify(0u, 0u, 0u, nullptr, nullptr, nullptr)));
    /* 拒绝原因文本：域外原因也**恒非 NULL**（调用方不必判空 ⇒ 不判空也不会崩）。 */
    const char* text = explain(static_cast<uint32_t>(XG_PLUGIN_REJECT_COUNT) + 100u);
    CHECK(text != nullptr);
    CHECK(text[0] != '\0');

    /* ⑥ **既有导出未变**：`XgPlugin_*` 四个导出仍是原签名（没有把新 ABI 塞进旧
     *    签名，也没有另起一套平行类型），冻结面的插件描述布局也未动。 */
    XgStatus (*registerExt)(XgPluginId, XgExtensionPoint, const void*, uint32_t) =
        &XgPlugin_RegisterExtension;
    XgStatus (*askExt)(XgExtensionPoint, const void**, uint32_t*) = &XgPlugin_AskExtension;
    XgStatus (*registerCap)(XgPluginId, uint32_t) = &XgPlugin_RegisterCapability;
    XgStatus (*askCap)(XgPluginId, uint32_t*) = &XgPlugin_AskCapability;
    CHECK(!XG_SUCCEEDED(registerExt(XG_HANDLE_NULL, XG_EXTENSION_POINT_PLATFORM, nullptr, 0u)));
    CHECK(!XG_SUCCEEDED(askExt(XG_EXTENSION_POINT_PLATFORM, nullptr, nullptr)));
    CHECK(!XG_SUCCEEDED(registerCap(XG_HANDLE_NULL, 0u)));
    CHECK(!XG_SUCCEEDED(askCap(XG_HANDLE_NULL, nullptr)));
    static_assert(offsetof(XgPluginDesc, providedCaps) < sizeof(XgPluginDesc),
                  "XgPluginDesc::providedCaps 必须在结构体内");
    CHECK_EQ(static_cast<long long>(offsetof(XgPluginDesc, providedCaps)),
             static_cast<long long>(sizeof(XgPluginDesc) - sizeof(uint32_t)));
}

/* ── 批次 6 议题四：根容器矩形的公共来源（18 篇 §2.3.4）的新增公共面契约 ───────── */

XG_CONTRACT_TEST(Headers, Batch6WidgetSetBoundsPublicSurfaceIsFrozen) {
    /* ⚠ 本用例是**批次 6 议题四**（18 篇 §2.3.4 议题四）的契约钉子：
     *   ① 新增导出 `XgWidget_SetBounds`（写控件分配矩形 ⇒ 根容器尺寸的**公共
     *      来源**；公共面此前**没有任何写控件分配矩形的入口**）；
     *   ② 新增导出的**签名**被钉住（赋值即编译期类型检查：签名一变就编不过）；
     *   ③ "**调用必失败**"写法（空句柄/空矩形 ⇒ 必须失败）⇒ 钉住本仓最核心的
     *      不变量——**绝不伪成功**；该断言在**桩期与实现期都成立** ⇒ 不会随实现
     *      落地而失效（18 篇 §2.3.4 的"落盘形态"条）。
     *   纯追加：既有签名一条未动（末尾另有一段把"既有导出未变"钉住）。 */

    /* ① 新增导出的**签名**被钉住（赋值即编译期类型检查：签名一变就编不过）。 */
    XgStatus (*setBounds)(XgWidget, const XgRectF*) = &XgWidget_SetBounds;

    /* ② ⚠ **不能**断言"函数地址非空"（**恒真**：取址必非空 ⇒ 恒真断言是假绿灯）
     *   ⇒ 改为**真的调用它**，断言公开面在参数非法时**明确失败**（而不是"碰巧没崩"）。
     *   ⭐ 这条断言在"骨架期桩"与"真实实现"两种状态下**都成立**：
     *     桩期返回 `XG_NOT_IMPLEMENTED`（MILD，绝不伪成功），
     *     真实实现期对空矩形/空句柄返回 `XG_BAD_PARAM` ⇒ 两者都是**失败**。 */
    XgRectF rect = XgRectF_Make(0.0f, 0.0f, 10.0f, 10.0f);
    CHECK(!XG_SUCCEEDED(setBounds(XG_HANDLE_NULL, &rect)));
    CHECK(!XG_SUCCEEDED(setBounds(XG_HANDLE_NULL, nullptr)));

    /* ③ **既有导出未变**：`XgWidget_AskBounds` 仍是两参（写能力是**新增**的对偶，
     *    不是把写能力塞进旧签名）；`XgWidget_SyncLayoutGeometry` 原样两参
     *    （方案 (b)"放宽 AskGeometry"已裁定为"暂不做"⇒ 这里一并钉住它未变）。 */
    XgStatus (*askBounds)(XgWidget, XgRectF*) = &XgWidget_AskBounds;
    XgStatus (*syncGeometry)(XgWidget, XgLayout) = &XgWidget_SyncLayoutGeometry;
    CHECK(!XG_SUCCEEDED(askBounds(XG_HANDLE_NULL, nullptr)));
    CHECK(!XG_SUCCEEDED(syncGeometry(XG_HANDLE_NULL, XG_HANDLE_NULL)));
}

XG_CONTRACT_TEST(Headers, Batch6FontSourceInjectionPublicSurfaceIsFrozen) {
    /* ⚠ 本用例是**批次 6 议题一**（18 篇 §2.3.1）的契约钉子：
     *   ① 三个新增错误码的**段内序号**（TEXT 6/7/8，只追加不复用）；
     *   ② 新增导出的**签名**（赋值即编译期类型检查）；
     *   ③ 以"**调用必失败**"写法钉住"**绝不伪成功**"——该断言在骨架期桩
     *      （`XG_NOT_IMPLEMENTED`）与真实实现两种状态下**都成立**，
     *      不会随实现落地而失效；
     *   ④ 钉住**既有导出未变**（既有字体查询与字体库导出的签名一个字未改）。 */

    /* ① 错误码编号：新增三个**只追加**（既有 1..5 一个未动）。 */
    CHECK_EQ(XG_TEXT_NO_FONT, XG_MAKE_STATUS(XG_SEG_TEXT, 1));
    CHECK_EQ(XG_TEXT_ENCODING, XG_MAKE_STATUS(XG_SEG_TEXT, 2));
    CHECK_EQ(XG_TEXT_TOO_LONG, XG_MAKE_STATUS(XG_SEG_TEXT, 3));
    CHECK_EQ(XG_TEXT_LAYOUT_LIMIT, XG_MAKE_STATUS(XG_SEG_TEXT, 4));
    CHECK_EQ(XG_TEXT_GLYPH_MISSING, XG_MAKE_STATUS(XG_SEG_TEXT, 5));
    CHECK_EQ(XG_TEXT_FONT_PARSE, XG_MAKE_STATUS(XG_SEG_TEXT, 6));
    CHECK_EQ(XG_TEXT_FONT_LIMIT, XG_MAKE_STATUS(XG_SEG_TEXT, 7));
    CHECK_EQ(XG_TEXT_FONT_UNSUPPORTED, XG_MAKE_STATUS(XG_SEG_TEXT, 8));

    /* ② 能力位（常量即契约：位值不可重排，宿主按位探测）。 */
    CHECK_EQ(XG_FONT_CAP_MEMORY, 0x0001u);
    CHECK_EQ(XG_FONT_CAP_PATH, 0x0002u);
    CHECK_EQ(XG_FONT_CAP_TRUETYPE, 0x0004u);
    CHECK_EQ(XG_FONT_CAP_OUTLINE, 0x0008u);
    CHECK_EQ(XG_FONT_CAP_DB_SOURCE, 0x0010u);

    /* ③ 新增导出的**签名**被钉住（赋值即编译期类型检查：签名一变就编不过）。 */
    XgStatus (*askCaps)(uint32_t*) = &XgFont_AskCapabilities;
    XgStatus (*openMemory)(const uint8_t*, size_t, XgFont*) = &XgFont_OpenMemory;
    XgStatus (*askLastError)(XgTextErrorInfo*) = &XgFont_AskLastOpenError;
    XgStatus (*openPath)(const char*, XgFont*) = &XgFont_OpenPath;
    XgStatus (*closeFont)(XgFont) = &XgFont_Close;
    XgStatus (*askOutline)(XgFont, uint32_t, XgArena*, XgPath**) = &XgFont_AskOutline;
    XgStatus (*addSource)(XgFontDb*, const uint8_t*, size_t) = &XgFontDb_AddSource;
    XgStatus (*addSourcePath)(XgFontDb*, const char*) = &XgFontDb_AddSourcePath;

    /* ⚠ **调用必失败**：每条都必须是**失败**（不是"碰巧没崩"）。
     *   桩期返回 `XG_NOT_IMPLEMENTED`（MILD，绝不伪成功）；
     *   实现期对非法参数返回 `XG_BAD_PARAM`、对不可用能力返回
     *   `XG_UNSUPPORTED` ⇒ 两者都是**失败** ⇒ 断言恒成立。 */
    XgFont font = XG_HANDLE_NULL;
    CHECK(!XG_SUCCEEDED(askCaps(nullptr)));
    CHECK(!XG_SUCCEEDED(openMemory(nullptr, 0u, &font)));
    CHECK(!XG_SUCCEEDED(openMemory(nullptr, 0u, nullptr)));
    CHECK(!XG_SUCCEEDED(askLastError(nullptr)));
    CHECK(!XG_SUCCEEDED(openPath("some/font.ttf", &font)));
    CHECK(!XG_SUCCEEDED(openPath(nullptr, &font)));
    CHECK(!XG_SUCCEEDED(closeFont(XG_HANDLE_NULL)));
    CHECK(!XG_SUCCEEDED(askOutline(XG_HANDLE_NULL, 0u, nullptr, nullptr)));
    CHECK(!XG_SUCCEEDED(addSource(nullptr, nullptr, 0u)));
    CHECK(!XG_SUCCEEDED(addSourcePath(nullptr, "some/font.ttf")));

    /* ④ **既有导出未变**：字体查询与字体库导出仍是原签名。 */
    XgStatus (*askDesc)(XgFont, XgFontDesc*) = &XgFont_AskDesc;
    XgStatus (*askMetrics)(XgFont, float, XgFontMetrics*) = &XgFont_AskMetrics;
    XgStatus (*askGlyphId)(XgFont, uint32_t, uint32_t*) = &XgFont_AskGlyphId;
    XgStatus (*askErrorInfo)(XgFont, XgTextErrorInfo*) = &XgFont_AskErrorInfo;
    XgStatus (*dbOpen)(XgFontDb**) = &XgFontDb_Open;
    XgStatus (*dbMatch)(XgFontDb*, const XgFontDesc*, XgHandle*) = &XgFontDb_Match;
    XgStatus (*dbAskFamily)(XgFontDb*, const char*, XgHandle*, int32_t, int32_t*) =
        &XgFontDb_AskFamily;
    CHECK(!XG_SUCCEEDED(askDesc(XG_HANDLE_NULL, nullptr)));
    CHECK(!XG_SUCCEEDED(askMetrics(XG_HANDLE_NULL, 0.0f, nullptr)));
    CHECK(!XG_SUCCEEDED(askGlyphId(XG_HANDLE_NULL, 0u, nullptr)));
    CHECK(!XG_SUCCEEDED(askErrorInfo(XG_HANDLE_NULL, nullptr)));
    CHECK(!XG_SUCCEEDED(dbOpen(nullptr)));
    CHECK(!XG_SUCCEEDED(dbMatch(nullptr, nullptr, nullptr)));
    CHECK(!XG_SUCCEEDED(dbAskFamily(nullptr, nullptr, nullptr, 0, nullptr)));

    /* ⑤ 轮廓载体是 **L2 的 `XgPath`**（不另立与 Path 平行的点序列格式）：
     *   公共面上**不存在**自有的字形点/轮廓结构体 ⇒ 只有一处轮廓格式。
     *   （`XgPath` 是**不透明类型** ⇒ 公共面没有暴露其布局，宿主也拿不到
     *   内部点数组——格式的唯一性由"公共面只有 `XgPath` 一种轮廓载体"保证。） */
    XgStatus (*askOutlineByPath)(XgFont, uint32_t, XgArena*, XgPath**) = &XgFont_AskOutline;
    CHECK(!XG_SUCCEEDED(askOutlineByPath(XG_HANDLE_NULL, 0u, nullptr, nullptr)));
}


/* ── 批次 7 议题一：跨层作用域代号（epoch）的公共面契约 ───────────────────── */

XG_CONTRACT_TEST(Headers, Batch7ScopeEpochPublicSurfaceIsFrozen) {
    /* ① 新增导出的**签名**被钉住（赋值即编译期类型检查：签名一变就编不过）。 */
    XgStatus (*push)(XgScopeEpoch*) = &XgScope_Push;
    XgStatus (*pop)(void) = &XgScope_Pop;
    XgStatus (*reg)(XgHandle, XgScopeDestroyFn, void*) = &XgScope_Register;

    /* ② 常量即契约（宏体进 ABI 快照 ⇒ 值不可改）。 */
    CHECK_EQ(XG_SCOPE_NO_EPOCH, 0);
    CHECK_EQ(XG_SCOPE_MAX_DEPTH, 8u);

    /* ③ ⚠ **不能**断言"函数地址非空"（**恒真** ⇒ 恒真断言是假绿灯）⇒ 改为
     *    **真的调用它**，断言公开面在参数非法时**明确失败**。
     *  ⭐ 这两条在"骨架期桩"与"真实实现"两种状态下**都成立**：
     *    桩期返回 `XG_NOT_IMPLEMENTED`（MILD，绝不伪成功）；
     *    实现期对空出参 / 空销毁回调返回 `XG_BAD_PARAM` ⇒ 两者都是**失败**。 */
    CHECK(!XG_SUCCEEDED(push(nullptr)));
    CHECK(!XG_SUCCEEDED(reg(XG_HANDLE_NULL, nullptr, nullptr)));

    /* ④ `Pop` 的必失败形态：**空栈时**必须失败。
     *  ⚠ 作用域栈是**线程私有** ⇒ 空栈前置必须**构造出来**而不是假设：
     *    在**新建线程**上调用 ⇒ 该线程的作用域栈必为空（栈深 0）。
     *    桩态：恒 `XG_NOT_IMPLEMENTED`；实现态：空栈 ⇒ `XG_BAD_PARAM` ⇒ 两态都是失败。 */
    XgStatus popStatus = XG_OK;
    std::thread probe([&popStatus, pop]() { popStatus = pop(); });
    probe.join();
    CHECK(!XG_SUCCEEDED(popStatus));

    /* ⑤ **既有导出未变**：既有 Core 导出签名一条未动（epoch 是**新增面**，不是
     *    塞进旧签名）——**赋值即编译期类型检查**（签名一变就编不过）。
     *    ⚠ **不要**在此断言 `XgStatus_Segment(...)` 的返回值：`XgStatus` 是
     *    `int32_t` 的别名 ⇒ `XG_SUCCEEDED(段号)` **恒真**（段号 0 == XG_OK）⇒
     *    那是一条**恒真断言 = 假绿灯**。既有错误码的段内序号由 **ABI 快照**钉
     *    （`tools/abi.py --check` 比对 MACRO 条目）⇒ 不在运行时重复断言。 */
    int32_t (*askSegment)(XgStatus) = &XgStatus_Segment;
    (void)askSegment;

    /* ⑥ **失败不写出参**（AGENTS §3.2）——**状态无关**写法：桩态与实现态都成立。
     *    骨架期桩恒 `XG_NOT_IMPLEMENTED` ⇒ 走"失败"分支；真实实现落地后走"成功"
     *    分支 ⇒ 两条断言恒有内容、不恒真。
     *    ⚠ 这条钉子对"桩在失败路径写出参"（旧生成器策略：置零/置 NULL/memset）
     *    **有牙**：旧策略下失败分支必红（出参被洗成 0 ≠ 哨兵值）⇒ 政策被改坏
     *    立刻判红，而不是悄悄通过。 */
    XgScopeEpoch epochBefore = static_cast<XgScopeEpoch>(0x5A5A5A5A5A5A5A5Aull);
    XgScopeEpoch epochOut = epochBefore;
    const XgStatus pushStatus = push(&epochOut);
    if (XG_SUCCEEDED(pushStatus)) {
        CHECK_NE(epochOut, epochBefore);   /* 成功 ⇒ 出参必被写（真实实现） */
    } else {
        CHECK_EQ(epochOut, epochBefore);   /* 失败 ⇒ 出参逐位未变（桩 / 参数非法） */
    }
}

/* ── 批次 7 议题二：弹出流程的宿主注入面（呈现者 ＋ 嵌套循环驱动者） ────────── */

XG_CONTRACT_TEST(Headers, Batch7PopupInjectionPublicSurfaceIsFrozen) {
    /* ① 新增导出的**签名**被钉住（赋值即编译期类型检查）。 */
    XgStatus (*setPresenter)(const XgMenuPresenterDesc*) = &XgMenu_SetPresenter;
    XgStatus (*setDriver)(const XgMenuNestedLoopDesc*) = &XgMenu_SetNestedLoopProvider;

    /* ② 注册项的**字段偏移**被钉住（`structSize` **打头** ⇒ 范围判定的载体）。 */
    static_assert(offsetof(XgMenuPresenterDesc, structSize) == 0,
                  "XgMenuPresenterDesc::structSize 必须打头");
    static_assert(offsetof(XgMenuNestedLoopDesc, structSize) == 0,
                  "XgMenuNestedLoopDesc::structSize 必须打头");
    static_assert(offsetof(XgMenuPopupRequest, structSize) == 0,
                  "XgMenuPopupRequest::structSize 必须打头");

    /* ③ ⚠ "**调用必失败**"写法：桩期恒 `XG_NOT_IMPLEMENTED`；实现期对空注册项 /
     *    `structSize` 偏小返回 `XG_BAD_PARAM` ⇒ 两态都是**失败**。
     *    ⭐ 这两条**不依赖任何前置状态**（纯参数触发）⇒ 最稳的必失败形态。 */
    CHECK(!XG_SUCCEEDED(setPresenter(nullptr)));
    CHECK(!XG_SUCCEEDED(setDriver(nullptr)));
    XgMenuPresenterDesc bad;
    bad.structSize = 0u;      /* 偏小 ⇒ 范围判定拒收 */
    bad.fn = nullptr;
    bad.user = nullptr;
    CHECK(!XG_SUCCEEDED(setPresenter(&bad)));

    /* ④ **既有导出未变**：`XgMenu_ShowContext` 仍是四参（注入面是**新增**的对偶，
     *    没有把呈现者/驱动者塞进旧签名）；其 `XG_UNSUPPORTED` 档未变。 */
    XgStatus (*showContext)(XgMenu, XgWindow, int32_t, int32_t) = &XgMenu_ShowContext;
    CHECK(!XG_SUCCEEDED(showContext(XG_HANDLE_NULL, XG_HANDLE_NULL, 0, 0)));
}

/* ── 批次 9a 议题一/二/四：三条纯追加公共面的契约 ─────────────────────────── */

XG_CONTRACT_TEST(Headers, Batch9aPublicSurfaceAdditionsAreFrozen) {
    /* ① 新增导出的**符号存在 ＋ 签名逐字一致**被钉住（赋值即编译期类型检查：
     *    签名一变就编不过）。
     *   议题一 `XgPlatform_AskTheme`（`XGUI/Platform/Theme.h`）：主题句柄的**公共
     *    取得入口**（此前主题链对宿主"是死的"——六个 `XgPlatformTheme_*` 查询都要
     *    先有主题句柄，而公共面**取不到**它）。
     *   议题二 `XgHiDpi_Bind`（`XGUI/Platform/HiDpi.h`）：设备变换的**公共绑定入口**
     *    （此前窗口实现方必须调层内私有的 `XgI_HiDpiBind` ⇒ HiDPI 全线不可用）。 */
    XgStatus (*askTheme)(XgHandle*) = &XgPlatform_AskTheme;
    XgStatus (*bind)(XgHandle, const XgDeviceTransform*) = &XgHiDpi_Bind;

    /* ② 议题四 `XG_ROLE_TABS_DEFAULT`：**常量即契约** ⇒ 断言其**值**
     *    （宏体即 `XG_A11Y_ROLE_TAB_LIST` ⇒ 与实现侧本就取的值**天然一致**；
     *    宏体亦进 ABI 快照 ⇒ 值被机械钉住）。 */
    CHECK_EQ(XG_ROLE_TABS_DEFAULT, XG_A11Y_ROLE_TAB_LIST);

    /* ③ ⚠ **绝不伪成功**：本批三者的内部实现**均已存在** ⇒ 公共面是**薄转发**
     *    ⇒ **不是**"调用必失败"型钉子（那会与真实实现直接矛盾）。改为钉
     *    「**失败路径必返回真实错误码**」：下面两条**纯参数触发**、**不依赖任何
     *    平台前置状态**（无后端/有后端都是同一码）⇒ 实现若伪成功（返 XG_OK）即红。 */
    CHECK_EQ(askTheme(nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(bind(XG_HANDLE_NULL, nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* ④ **失败不写出参**（AGENTS §3.2）：**状态无关**写法（桩态/实现态/有无后端
     *    都成立）：成功 ⇒ 出参必被写；失败 ⇒ 出参**逐位**未被改写
     *    （缺陷实现"失败时置零/置 NULL"必红）。 */
    const XgHandle sentinel = XgHandle_Make(0x5A5Au, 0x5Au, 0x5A5A5Au);
    XgHandle themeOut = sentinel;
    const XgStatus themeStatus = askTheme(&themeOut);
    if (XG_SUCCEEDED(themeStatus)) {
        CHECK_NE(themeOut, sentinel);   /* 成功 ⇒ 出参必被写 */
    } else {
        CHECK_EQ(themeOut, sentinel);   /* 失败 ⇒ 出参逐位未变 */
    }

    /* ⑤ **既有导出未变**（本批是**纯追加**，不是改既有签名）：既有主题查询与
     *    变换查询**仍是原签名**（赋值即编译期类型检查）。
     *    ⚠ 此处**不断言**其返回值（既有查询的失败码属各自契约，由行为测试覆盖）。 */
    XgStatus (*askPalette)(XgHandle, XgPalette*) = &XgPlatformTheme_AskPalette;
    XgStatus (*askTransform)(XgHandle, XgDeviceTransform*) = &XgHiDpi_AskTransform;
    (void)askPalette;
    (void)askTransform;
}

/* ── 批次 9b 议题三：几何类型迁入公共面 ＋ 两个新导出 ─────────────────────── */

XG_CONTRACT_TEST(Headers, Batch9bSurfaceGeometryPublicSurfaceIsFrozen) {
    /* ① **类型归属**：`XgSurfaceGeometry` 现在**住在公共面**
     *    （`XGUI/Platform/Surface.h`）⇒ 下面这些 `offsetof` / 赋值即编译期检查：
     *    若它仍只存在于层内私有头（`src/Platform/Internal/Backend.h`），本用例
     *    **编不过** ⇒ "公共面是**唯一定义处**"被机器钉住（私有头只 include 它）。 */
    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));

    /* ② **字段布局逐字钉住**（ABI 的实质是**偏移**）：迁移 ⇒ 布局不变 ⇒
     *    相对偏移链（与机器字长无关）＋ 末字段 `size_t` 的对齐。
     *    ⚠ 用**相对偏移**而非绝对偏移 ⇒ 32/64 位机器都成立（绝对偏移是架构事实，
     *    不该写进契约）。 */
    CHECK_EQ(offsetof(XgSurfaceGeometry, width), 0);
    CHECK_EQ(offsetof(XgSurfaceGeometry, height),
             offsetof(XgSurfaceGeometry, width) + sizeof(uint32_t));
    CHECK_EQ(offsetof(XgSurfaceGeometry, bytesPerPixel),
             offsetof(XgSurfaceGeometry, height) + sizeof(uint32_t));
    CHECK_EQ(offsetof(XgSurfaceGeometry, stride),
             offsetof(XgSurfaceGeometry, bytesPerPixel) + sizeof(uint32_t));
    CHECK_EQ(offsetof(XgSurfaceGeometry, format),
             offsetof(XgSurfaceGeometry, stride) + sizeof(uint32_t));
    CHECK_EQ(offsetof(XgSurfaceGeometry, pixelOrder),
             offsetof(XgSurfaceGeometry, format) + sizeof(uint32_t));
    CHECK_EQ(offsetof(XgSurfaceGeometry, rebuildCount),
             offsetof(XgSurfaceGeometry, pixelOrder) + sizeof(uint32_t));
    /* 末字段是 `size_t` ⇒ 整体大小 ＝ 末字段偏移 ＋ 其大小（尾随填充由对齐补齐）。 */
    CHECK_EQ(sizeof(XgSurfaceGeometry),
             offsetof(XgSurfaceGeometry, byteSize) + sizeof(size_t));
    CHECK(offsetof(XgSurfaceGeometry, byteSize) >=
          offsetof(XgSurfaceGeometry, rebuildCount) + sizeof(uint32_t));

    /* ③ 像素序宏的**值**（常量即契约）：它们随几何类型一并迁入公共面 ⇒
     *    通道序代码是**公共 ABI** ⇒ 值域**可公开解读**（不留在层内私有面）。 */
    CHECK_EQ(XG_PIXEL_ORDER_RGBA, 1u);
    CHECK_EQ(XG_PIXEL_ORDER_BGRA, 2u);

    /* ④ 两个新导出的**符号存在 ＋ 签名逐字一致**（赋值即编译期类型检查：
     *    签名一变就编不过）。 */
    XgStatus (*askGeometry)(XgHandle, XgSurfaceGeometry*) = &XgSurface_AskGeometry;
    XgStatus (*resize)(XgHandle, uint32_t, uint32_t, XgSurfaceGeometry*) = &XgSurface_Resize;

    /* ⑤ ⚠ **绝不伪成功**：两个导出的内部实现**均已存在** ⇒ 公共面是**薄转发**
     *    ⇒ **不是**"调用必失败"型钉子。改为钉「**纯参数/纯句柄触发的失败路径
     *    必返回真实错误码**」：下面三条**不依赖任何平台前置状态**（无后端/有后端
     *    都是同一码）⇒ 实现若伪成功（返 XG_OK）即红。 */
    CHECK_EQ(askGeometry(XG_HANDLE_NULL, nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(askGeometry(XG_HANDLE_NULL, &geom), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(resize(XG_HANDLE_NULL, 0u, 0u, nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* ⑥ **失败不写出参**（AGENTS §3.2 默认档 E0）：**逐字节**比对（不是"值没变
     *    就算"）⇒ 缺陷实现"失败时置零/填垃圾"必红。 */
    unsigned char expect[sizeof(XgSurfaceGeometry)];
    memset(expect, 0xA5, sizeof(expect));
    memset(&geom, 0xA5, sizeof(geom));
    CHECK(!XG_SUCCEEDED(askGeometry(XG_HANDLE_NULL, &geom)));
    CHECK_EQ(memcmp(&geom, expect, sizeof(expect)), 0);

    /* ⑦ **既有导出未变**（本批是**纯追加** ＋ **纯迁移**）：既有表面导出**仍是原
     *    签名**（赋值即编译期类型检查）⇒ 既有 ABI 零破坏。 */
    XgStatus (*askFormat)(XgHandle, uint32_t*) = &XgSurface_AskFormat;
    XgStatus (*askPixelBuffer)(XgHandle, const void**, uint32_t*) = &XgSurface_AskPixelBuffer;
    (void)askFormat;
    (void)askPixelBuffer;
}
