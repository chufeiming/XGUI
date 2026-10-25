/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PresentEnv.cpp
 *  模块:   render（L4 渲染与合成） / present（呈现环境）
 *  职责:   呈现环境的实现：刷新间隔推导（纯函数）与平台事实查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **刷新间隔由显示器刷新率推导，不接受宿主任意数值**：07 篇 §6.5 的裁定禁
 *      「自造一个可配置的帧率限制器」⇒ 本层只提供"显示器刷新率 ⇒ 刷新间隔"这一
 *      条推导（可单测、可复核），**不提供**"限制到 N FPS"那种旋钮。
 *
 *      **平台事实只读一次**：环境在调用点**显式查询**（不是每帧查）⇒ 热路径零
 *      平台调用、零分配，也避免"每帧读平台全局"带来的跨线程读-写竞态。
 *
 *      **平台未就绪不是失败**：平台未初始化或没有显示器时，垂直同步能力记"无"、
 *      刷新率记"未知"（0）⇒ 环境仍然成立（⇒ 决策据此降级为立即呈现）⇒ 返回
 *      XG_OK；**只有 out 为空**才是失败 ⇒ 且失败时**不写出参**（E0 通则）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、platform/display、platform/platform、render/present（层内）
 *  导出:   XgPresent_IntervalNsFromEnv、XgPresentEnv_QueryPlatform
 *  不变量: 推导出的刷新间隔恒 > 0；未知/非法刷新率 ⇒ 缺省 60 Hz；失败不写出参
 *  线程:   thread-safe（纯推导 ＋ 只读平台查询，无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（W-VSYNC：呈现环境 ＋ 刷新间隔推导 ＋ 平台事实查询）
 *============================================================================*/
#include "Render/Present/Internal/PresentEnv.h"

#include <string.h>

#include "Render/Present/Internal/PresentDecision.h"

#include "XGUI/Platform/Display.h"
#include "XGUI/Platform/Platform.h"

int64_t XgPresent_IntervalNsFromEnv(const XgPresentEnv* env) {
    if (env == nullptr) {
        return XG_PRESENT_DEFAULT_INTERVAL_NS;
    }
    const float hz = env->refreshHz;
    /* ⚠ 用 `!(hz > 0.0f)` 而不是 `hz <= 0.0f`：**NaN 也落进这一支**（NaN 的任何
     *   比较都是 false）⇒ 刷新率是 NaN 时退回缺省，而不是推出一个垃圾间隔
     *   （垃圾间隔会让"间隔未到 ⇒ 跳过"永远成立 ⇒ 渲染通路静默停摆）。 */
    if (!(hz > 0.0f)) {
        return XG_PRESENT_DEFAULT_INTERVAL_NS;
    }
    /* 四舍五入到整数纳秒：60 Hz ⇒ 16666667 ns（与缺省常量逐位一致 ⇒ 可断言）。 */
    const double ns = (1.0e9 / static_cast<double>(hz)) + 0.5;
    if (!(ns >= 1.0)) {
        return 1;
    }
    if (ns >= 9.0e18) {
        /* 溢出保护：刷新率小到间隔超过 int64 上界 ⇒ 退回缺省（不产出垃圾值）。 */
        return XG_PRESENT_DEFAULT_INTERVAL_NS;
    }
    return static_cast<int64_t>(ns);
}

XgStatus XgPresentEnv_QueryPlatform(XgPresentEnv* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPresentEnv env;
    env.hasVsync = XgPlatform_HasCap(XG_PLATFORM_CAP_VSYNC);
    env.refreshHz = 0.0f;
    env.source = XG_PRESENT_ENV_SOURCE_PLATFORM;

    XgDisplayDesc desc;
    memset(&desc, 0, sizeof(desc));
    /* ⚠ 公共头要求 structSize 打头（向前兼容守卫）⇒ 不设置就是 XG_BAD_PARAM。 */
    desc.structSize = static_cast<int32_t>(sizeof(XgDisplayDesc));
    if (XgPlatform_AskDisplay(0, &desc) == XG_OK) {
        env.refreshHz = desc.refreshRate;
    }
    /* 平台未就绪 / 无显示器 ⇒ refreshHz 保持 0（"未知"）⇒ 推导时取缺省 60 Hz。
     * ⚠ 这**不是失败**：环境本身仍然成立（垂直同步能力已知）⇒ 返回 XG_OK。 */
    *out = env;
    return XG_OK;
}
