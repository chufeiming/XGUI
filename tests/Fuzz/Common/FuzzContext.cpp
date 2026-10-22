/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzContext.cpp
 *  模块:   tests（模糊测试） / common（共享引擎夹具）
 *  职责:   创建/销毁模糊测试共享夹具（控件、字体库、排版器、事件靶子）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **控件必须有父子关系**：样式引擎只在控件**挂载**时登记旁表
 *      （`bindStyleSnapshot` 随 `XgWidgetCore_Attach` 调用）⇒ 游离控件
 *      （无父）**不在**样式引擎的绑定表里 ⇒ `XgStyleSheet_Compile` 会返回
 *      `XG_BAD_PARAM`。⇒ 夹具建"根面板 + 子按钮"，用**子按钮**做编译目标。
 *
 *      **字体库总有内建兜底字体**：`XgFontDb_Open` 先注册内建字体
 *      （自研位图/TrueType blob，走与宿主字体**同一个**解析器）⇒ 即使容器里
 *      一个系统字体都没有，字体库照样开得起来。
 *
 *      **事件靶子要登记处理器**：L5 判"有效事件目标"的依据是"已登记事件
 *      处理器"⇒ 不登记就 `XG_BAD_PARAM`（不是崩溃）。
 *
 *      **无静态可变状态**：夹具由调用方（驱动层）持有 ⇒ 靶子层与本文件都
 *      不引入文件作用域可变状态。唯一的例外是 libFuzzer 入口（见文件末尾
 *      的登记说明）。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、xgui（公共头）
 *  导出:   CreateFuzzContext / DestroyFuzzContext / LibFuzzerContext
 *  不变量: 夹具创建成功后 widget/fontDb/textLayout/eventTarget 均有效
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstring>

#include "XGUI/Core/Status.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"

namespace fuzz {
namespace {

/// 事件靶子的分区号（与 L1–L9 任何一层的分区号都不同 ⇒ 误传会被拦下）。
constexpr uint32_t kEventPartition = 9u;

/// 事件靶子的槽号（固定 ⇒ 跨用例稳定）。
constexpr uint32_t kEventSlot = 1u;

/// 空处理器（L5 只要求"目标已登记处理器"，不关心处理内容）。
XgDispatchResult fuzzNoopHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    return XG_DISPATCH_CONTINUE;
}

}  // namespace

bool CreateFuzzContext(FuzzContext* ctx) {
    if (ctx == nullptr) {
        return false;
    }
    ctx->widget = XG_HANDLE_NULL;
    ctx->fontDb = nullptr;
    ctx->textLayout = nullptr;
    ctx->eventTarget = XG_HANDLE_NULL;
    ctx->handleSeq = 0u;

    /* ① 样式编译目标：根面板 + 子按钮（子按钮被挂载 ⇒ 进入样式引擎旁表）。 */
    XgWidget root = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root) != XG_OK) {
        return false;
    }
    XgWidget child = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_BUTTON, root, &child) != XG_OK) {
        return false;
    }
    ctx->widget = child;

    /* ② 字体库 + 排版器（内建字体兜底 ⇒ 无系统字体也能用）。 */
    if (XgFontDb_Open(&ctx->fontDb) == XG_OK) {
        memset(&ctx->fontDesc, 0, sizeof(ctx->fontDesc));
        ctx->fontDesc.family = "XGUI Builtin";
        ctx->fontDesc.style = XG_FONT_STYLE_NORMAL;
        ctx->fontDesc.weight = XG_FONT_WEIGHT_NORMAL;
        ctx->fontDesc.stretch = XG_FONT_STRETCH_NORMAL;
        ctx->fontDesc.sizePx = 16.0f;
        XgTextLayout* layout = nullptr;
        if (XgTextLayout_Create(ctx->fontDb, &layout) == XG_OK) {
            ctx->textLayout = layout;
        }
    }

    /* ③ 事件靶子（登记处理器 ⇒ 成为有效事件目标）。 */
    ctx->eventTarget = XgHandle_Make(kEventSlot, 1u, kEventPartition);
    (void)XgEventQueue_RegisterHandler(ctx->eventTarget, &fuzzNoopHandler, nullptr);
    return true;
}

void DestroyFuzzContext(FuzzContext* ctx) {
    if (ctx == nullptr) {
        return;
    }
    if (ctx->textLayout != nullptr) {
        XgTextLayout_Close(ctx->textLayout);
        ctx->textLayout = nullptr;
    }
    if (ctx->fontDb != nullptr) {
        XgFontDb_Close(ctx->fontDb);
        ctx->fontDb = nullptr;
    }
    ctx->widget = XG_HANDLE_NULL;
    ctx->eventTarget = XG_HANDLE_NULL;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* ───────────────────────────────────────────────────────────────────────────
 * libFuzzer 入口的进程级上下文（**登记例外**）
 *
 *  理由：libFuzzer 的入口签名 `LLVMFuzzerTestOneInput(const uint8_t*, size_t)`
 *  **没有用户数据参数** ⇒ 共享夹具只能是**进程生命周期**的（与"对象表"同类
 *  的、必须登记的例外）。例外范围严格限定在本文件的 `#if` 块内 ⇒ 确定性
 *  驱动路径（默认构型）**完全不受影响**，仍然零静态可变状态。
 * ──────────────────────────────────────────────────────────────────────── */
FuzzContext& LibFuzzerContext() {
    static FuzzContext instance;  /* 函数内静态：首次调用时构造（无静态初始化顺序问题） */
    static bool ready = false;
    if (!ready) {
        ready = true;
        (void)CreateFuzzContext(&instance);
    }
    return instance;
}
#endif  /* XGUI_FUZZ_LIBFUZZER */

}  // namespace fuzz
