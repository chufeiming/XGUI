/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDpiLayout.cpp
 *  模块:   tests（集成测试） / integration（L4 链路⑤ DPI 变化→布局重算→渲染）
 *  职责:   L1 HiDpi 取整策略 → L6 布局重算 → L4 设备空间命令的跨层链路集成测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层**：L1 Platform（缩放因子与取整策略）+ L6 Layout（重算后的
 *      几何）+ L4 Render（设备空间里的绘制命令）。
 *      **"分数缩放下的对齐与像素锐度"落到两条可判的契约上**：
 *        ① 取整策略必须落到**确定的档位**上（NONE / INTEGER / HALF / QUARTER
 *           四档各自的精确结果），且 QUARTER 档的结果**恒为 1/4 的整数倍**
 *           ——这是字形位图缩放的质量前提（HiDpi.h 的 @note）。
 *        ② **绘制上下文的缩放口径**：普通入口 `XgWidget_PaintTree`（不带可选
 *           参数）**恒为单位缩放 1.0**；带缩放入口 `XgWidget_PaintTreeEx`
 *           （`XgPaintTreeOpts`）则按请求下发 `scale` / `deviceScale`
 *           （`scale <= 0` 视为 1.0、`deviceScale <= 0` 跟随 `scale`）⇒ 断言的是
 *           **"请求什么缩放、绘制上下文里就是什么缩放"这条真链路**，不是"两个口径
 *           一致"（后者恒真、不可证伪）。
 *
 *      **"像素锐度"在设备空间里可判**：绘制回调发出的逻辑矩形必须原样进入
 *      设备空间的命令流（scale = 1 时是恒等）。
 *      ⚠ **缺口台账（见 tests/Integration/README.md 的 G-01..G-08）**：
 *        ① **D-08｜已修复（提交 11823d5，2026-10-23）**：公共面补齐了带缩放的
 *           绘制入口 `XgWidget_PaintTreeEx` + `XgPaintTreeOpts`
 *           （include/XGUI/Widget/Widget.h）⇒ 缩放**不再**只能写死 1.0 ⇒ 本文件
 *           的绘制用例已从"锁常量"升级为**带 scale 的正向断言**。
 *        ② **G-05｜DPI → 布局：公共面无接口 ⇒ 整条链路不可测**（仍然成立）：
 *           · `XgHiDpi_AskScaleFactor` / `AskTransform` / `MapToPhysical` /
 *             `MapToLogical` 都需要"窗口 + **已绑定的设备变换**"，而**引擎里
 *             没有任何路径绑定设备变换**（全仓只有单元测试调内部口
 *             `XgI_HiDpiBind`）⇒ 这些公共 API 在真实路径上恒返回悬空句柄。
 *           · `XgDisplay_AskScaleFactor` 需要 `XgDisplay` 句柄，而公共面
 *             **给不出显示器句柄**（`XgPlatform_AskDisplay` 只给描述快照；句柄
 *             在内部口 `XgI_PlatformDisplayHandle`，src/Platform/Platform.cpp:150
 *             自注"公共面无此 API：契约缺口"）。
 *           · 布局层也没有任何 scale/DPI 入参（include/XGUI/Layout/ 下无此类
 *             参数）⇒ "DPI 变化 → 布局重算"在公共面**不可构造**。
 *           ⇒ 原占位用例 `LayoutRecomputeAfterScaleChangeKeepsLogicalGeometry`
 *             **已删除**：它只比较了两次 `XgHiDpi_RoundScale` 的**局部返回值**，
 *             布局层从未收到任何 DPI 输入 ⇒ `rectEqual` 必真（假通过）。
 *
 *      ⚠ **窗口级链路依赖平台后端**：无后端时 `XgWindow_Create` 返回
 *        `XG_PLATFORM_NO_BACKEND`（MILD）⇒ 窗口上的缩放因子不可得。本文件
 *        对此**环境相关**部分只断言"失败必须是能力缺失码、不得是崩溃"，
 *        平台无关的取整策略才是本文件的主判据。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Platform/HiDpi.h"
#include "XGUI/Platform/Window.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Widget.h"

using xguiint::FlatTree;
using xguiint::PaintProbe;

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、取整策略：确定档位 + 1/4 整数倍不变量
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDpi, RoundScaleFallsOnDeterministicSteps) {
    /* raw → {NONE, INTEGER, HALF, QUARTER} 的精确期望值（实测自 04 篇 §6.4）。 */
    struct Expect {
        float raw;
        float none;
        float integer;
        float half;
        float quarter;
    };
    const Expect table[] = {
        {1.000f, 1.000f, 1.000f, 1.000f, 1.000f},
        {1.250f, 1.250f, 2.000f, 1.500f, 1.250f},
        {1.375f, 1.375f, 2.000f, 1.500f, 1.500f},
        {1.500f, 1.500f, 2.000f, 1.500f, 1.500f},
        {1.750f, 1.750f, 2.000f, 2.000f, 1.750f},
        {2.000f, 2.000f, 2.000f, 2.000f, 2.000f},
    };

    for (const Expect& e : table) {
        float none = 0.0f;
        float integer = 0.0f;
        float half = 0.0f;
        float quarter = 0.0f;
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_NONE, &none),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_INTEGER, &integer),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_HALF, &half),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_QUARTER, &quarter),
                 static_cast<long long>(XG_OK));

        CHECK_NEAR(none, e.none, 1e-6);
        CHECK_NEAR(integer, e.integer, 1e-6);
        CHECK_NEAR(half, e.half, 1e-6);
        CHECK_NEAR(quarter, e.quarter, 1e-6);

        /* INTEGER 档恒为整数。 */
        CHECK_NEAR(integer - static_cast<float>(static_cast<int32_t>(integer)), 0.0, 1e-6);
        /* HALF 档恒为 0.5 的整数倍。 */
        CHECK_NEAR(half * 2.0f - static_cast<float>(static_cast<int32_t>(half * 2.0f)), 0.0, 1e-6);
        /* QUARTER 档恒为 0.25 的整数倍（字形缩放质量的前提）。 */
        CHECK_NEAR(quarter * 4.0f - static_cast<float>(static_cast<int32_t>(quarter * 4.0f)), 0.0,
                   1e-6);
    }
}

XG_TEST(IntegrationDpi, QuarterStepIsAlwaysAQuarterMultiple) {
    /* 连续扫 100 个原始比例 ⇒ QUARTER 档的结果必须**恒**落在 1/4 步进上。 */
    for (int32_t step = 0; step < 100; ++step) {
        const float raw = 1.0f + static_cast<float>(step) * 0.037f;
        float quarter = 0.0f;
        CHECK_EQ(XgHiDpi_RoundScale(raw, XG_ROUND_QUARTER, &quarter),
                 static_cast<long long>(XG_OK));
        const float quarters = quarter * 4.0f;
        CHECK_NEAR(quarters - static_cast<float>(static_cast<int32_t>(quarters)), 0.0, 1e-4);
        /* 取整不得把量级改掉（不得把 1.x 取成 0 或 3）。 */
        CHECK(quarter >= 1.0f);
        CHECK(quarter <= 4.75f);
        /* 取整到最近的 1/4 ⇒ 与原值的偏差**不超过 1/8**（可证伪：取整档位
         * 写错、或改成向下/向上取整，这条立刻红）。 */
        CHECK(quarter >= raw - 0.125f);
        CHECK(quarter <= raw + 0.125f);
    }
}

XG_TEST(IntegrationDpi, RoundScaleRejectsInvalidInput) {
    float out = 0.0f;
    /* 比例必须为正。 */
    CHECK_EQ(XgHiDpi_RoundScale(0.0f, XG_ROUND_QUARTER, &out),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgHiDpi_RoundScale(-1.0f, XG_ROUND_QUARTER, &out),
             static_cast<long long>(XG_BAD_PARAM));
    /* 档位越界。 */
    CHECK_EQ(XgHiDpi_RoundScale(1.5f, 4u, &out), static_cast<long long>(XG_BAD_PARAM));
    /* 出参为空。 */
    CHECK_EQ(XgHiDpi_RoundScale(1.5f, XG_ROUND_QUARTER, nullptr),
             static_cast<long long>(XG_BAD_PARAM));

    /* 对照组：合法输入必须成功并给出**精确的**取整结果（1.5 落在 1/4 步进上）。 */
    CHECK_EQ(XgHiDpi_RoundScale(1.5f, XG_ROUND_QUARTER, &out),
             static_cast<long long>(XG_OK));
    CHECK(out == 1.5f);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、DPI 变化 → 布局重算：**公共面无接口，占位用例已删除**（见文件头 G-05）
 *
 *    删掉的理由（实测，不是推测）：布局层（include/XGUI/Layout/）没有任何
 *    scale/DPI 入参，公共面也没有任何可用的 DPI 查询入口 ⇒ "DPI 变化"这件事
 *    在公共面**无法构造**。原用例把两次 `XgHiDpi_RoundScale` 的局部返回值
 *    当成"缩放变化"，而布局从未收到任何缩放输入 ⇒ 几何必然逐位相同 ⇒
 *    `rectEqual` 恒真（假通过）。留着它只会制造"已覆盖 DPI→布局"的错觉。
 * ═══════════════════════════════════════════════════════════════════════════ */

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、渲染：设备空间里的像素锐度（普通入口 = 单位缩放；带缩放入口 = 请求什么
 *            就下发什么）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDpi, PaintPipelineAppliesTheRequestedScaleThroughThePublicEntry) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    PaintProbe probe;
    probe.emitPerCall = 1;
    probe.emitOrigin = 0;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);

    /* ① 普通入口（不带可选参数）：缩放口径**恒为单位缩放 1.0**
     *    （公共头明文承诺"opts == nullptr 时与 XgWidget_PaintTree 逐条一致"）。
     *    1.0f 在二进制里可精确表示 ⇒ 用等值比较，不用容差。 */
    {
        XgPaintSink* sink = nullptr;
        CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
        probe.reset();
        CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));
        CHECK(probe.scale == 1.0f);
        CHECK(probe.deviceScale == 1.0f);

        /* 逻辑矩形原样进入设备空间的命令流（scale = 1 时是恒等变换）。
         * ⚠ **命令数必须逐条钉死**：本树只有 childA 装了绘制回调（发 1 条命令）；
         *   root(PANEL) 与 childB(BUTTON) 走 kind 默认绘制器，而**控件层的 bounds
         *   恒为 0×0**（布局层算出的几何没有回写到控件层，见 TestThemeStyle.cpp
         *   的 G-03）⇒ 默认绘制器走"未完成布局"分支、不产出命令。 */
        XgPaintCmdStream stream;
        std::memset(&stream, 0, sizeof(stream));
        CHECK_EQ(XgPaintSink_Freeze(sink, &stream), static_cast<long long>(XG_OK));
        CHECK_EQ(stream.count, 1u);
        XgPaintCmd cmd;
        std::memset(&cmd, 0, sizeof(cmd));
        CHECK_EQ(XgPaintCmdStream_Ask(&stream, 0, &cmd), static_cast<long long>(XG_OK));
        CHECK_EQ(static_cast<long long>(cmd.type),
                 static_cast<long long>(XG_PAINT_CMD_FILL_RECT));
        CHECK_EQ(cmd.payload.fillRect.rect.origin.x, 0);
        CHECK_EQ(cmd.payload.fillRect.rect.origin.y, 2);
        CHECK_EQ(cmd.payload.fillRect.rect.size.width, 7);
        CHECK_EQ(cmd.payload.fillRect.rect.size.height, 5);
    }

    /* ② 带缩放入口：请求的 `scale` 必须**真的进到绘制上下文里**
     *    （否则宿主拿到缩放因子也无处可用 —— 这正是 D-08 的兑现点）。
     *    `deviceScale <= 0` ⇒ **跟随 scale**（公共头契约）。 */
    {
        XgPaintSink* sink = nullptr;
        CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
        XgPaintTreeOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgPaintTreeOpts));
        opts.scale = 2.0f;
        opts.deviceScale = 0.0f;
        probe.reset();
        CHECK_EQ(XgWidget_PaintTreeEx(tree.root, sink, &viewport, &opts),
                 static_cast<long long>(XG_OK));
        CHECK(probe.scale == 2.0f);
        CHECK(probe.deviceScale == 2.0f);
    }

    /* ③ `scale <= 0` 视为 1.0；而**显式给的 deviceScale 不被 scale 覆盖**
     *    （分数缩放下设备像素缩放与逻辑缩放可以不同）。 */
    {
        XgPaintSink* sink = nullptr;
        CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
        XgPaintTreeOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgPaintTreeOpts));
        opts.scale = 0.0f;
        opts.deviceScale = 1.5f;
        probe.reset();
        CHECK_EQ(XgWidget_PaintTreeEx(tree.root, sink, &viewport, &opts),
                 static_cast<long long>(XG_OK));
        CHECK(probe.scale == 1.0f);
        CHECK(probe.deviceScale == 1.5f);
    }

    /* ④ 版本守卫：`structSize` 不等于 `sizeof(XgPaintTreeOpts)` ⇒ **拒绝**
     *    （XG_BAD_PARAM）——宁可拒绝，不猜、不按旧布局解释。 */
    {
        XgPaintSink* sink = nullptr;
        CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
        XgPaintTreeOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgPaintTreeOpts)) - 1;
        opts.scale = 2.0f;
        probe.reset();
        CHECK_EQ(XgWidget_PaintTreeEx(tree.root, sink, &viewport, &opts),
                 static_cast<long long>(XG_BAD_PARAM));
        /* 被拒绝 ⇒ 绘制上下文里**不该**出现任何缩放记录（回调未被调用）。 */
        CHECK(probe.calls == 0);
    }
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、窗口级 DPI：环境相关部分只断言"能力缺失码"，不假设有后端
 *
 *    ⚠ 本机（CI）无平台后端 ⇒ `XgWindow_Create` 返回 `XG_PLATFORM_NO_BACKEND`
 *      ⇒ 断言的是**精确的能力缺失码**（可证伪：后端一旦可用，这条会红，
 *      届时本用例应改为走下面的"有后端"分支）。
 *    ⚠ "有后端"分支断言的也是**当前真实行为**：没有后端绑定设备变换 ⇒
 *      缩放因子查询报 `XG_STALE_HANDLE`（而不是原来的"必须成功"——那条在
 *      引擎现状下是**错的**，一旦有后端就会假红）。
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDpi, WindowScaleIsQueriedWhenBackendExists) {
    XgWindowDesc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgWindowDesc));
    desc.title = "xgui-integration-dpi";
    desc.width = 320;
    desc.height = 240;

    XgHandle window = XG_HANDLE_NULL;
    const XgStatus created = XgWindow_Create(&desc, &window);
    if (created != XG_OK) {
        /* 无平台后端 ⇒ 必须是**能力缺失**级错误（不是崩溃、不是参数错误）。 */
        CHECK_EQ(created, static_cast<long long>(XG_PLATFORM_NO_BACKEND));
        CHECK(window == XG_HANDLE_NULL);
        return;
    }

    /* 有后端时：**设备变换当前不会被任何后端绑定**（引擎里没有绑定路径，见文件头
     * G-05）⇒ 缩放因子查询必然报"悬空句柄"。断言**精确的错误码**：
     *   ① 这条断言**可证伪**：哪天有后端真的绑定了设备变换，本条立刻红 ⇒
     *      届时 DPI→布局链路变成可测，本用例应升级为真正的往返断言；
     *   ② 它把"窗口建起来了但缩放因子仍然拿不到"这一**当前事实**钉死，
     *      而不是像原来那样写一条 CI 上永远走不到的分支。 */
    float scale = 0.0f;
    CHECK_EQ(XgHiDpi_AskScaleFactor(window, &scale), static_cast<long long>(XG_STALE_HANDLE));

    float physicalX = 0.0f;
    float physicalY = 0.0f;
    CHECK_EQ(XgHiDpi_MapToPhysical(window, 10.0f, 20.0f, &physicalX, &physicalY),
             static_cast<long long>(XG_STALE_HANDLE));
    float logicalX = 0.0f;
    float logicalY = 0.0f;
    CHECK_EQ(XgHiDpi_MapToLogical(window, physicalX, physicalY, &logicalX, &logicalY),
             static_cast<long long>(XG_STALE_HANDLE));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
}
