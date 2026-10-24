/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   core_stubs.cpp
 *  模块:   core（L0 底座） / stubs（骨架期桩实现）
 *  职责:   L0 底座 层公共头的**骨架期桩实现**（自动生成，勿手改）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件由 `tools/gen_stubs.py` 自动生成，请勿手工编辑。**
 *
 *      存在的理由：接口先行冻结了公共头，而实现按工作流批次推进。在实现落地之前，
 *      每个导出函数都必须**有符号**——否则它就是"幽灵 API"（公共头有声明、src 无
 *      实现，链接期才暴露）。本仓的纪律是：**骨架期的未实现 API 返回
 *      `XG_NOT_IMPLEMENTED`（MILD 级），绝不返回伪成功**——否则并行开发期会出现
 *      "编译过、行为错"的假绿灯。
 *
 *      **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：桩恒失败 ⇒ 出参**保持调用方原值**
 *      （不置零、不置 NULL、不 memset）——"写 0"与"结果为空"不可区分；调用方**判码
 *      在前、读出参在后**（否则就是"失败路径读未初始化内存"）。真实实现落地后
 *      **重新运行生成器**即自动摘掉对应桩。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   本文件实现的全部 L0 底座 层公共头导出函数
 *  不变量: 状态码型桩恒返回 XG_NOT_IMPLEMENTED（MILD）；其它返回型返回零值/NULL；
 *          桩**不写任何出参**（失败不写出参）
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/Core/Scope.h"

#include "XGUI/Core/Status.h"


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Core/Scope.h */
XgStatus XgScope_Pop(void) {
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Core/Scope.h */
XgStatus XgScope_Push(XgScopeEpoch* out) {
    /* 出参 XgScopeEpoch* out：失败时不写（保持调用方原值） */
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Core/Scope.h */
XgStatus XgScope_Register(XgHandle h, XgScopeDestroyFn destroy, void* user) {
    /* 出参 void* user：失败时不写（保持调用方原值） */
    (void)h;
    (void)destroy;
    (void)user;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
