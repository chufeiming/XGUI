/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ComponentUtil.h
 *  模块:   component（可选高级控件库） / internal（层内共享小工具）
 *  职责:   Component 层五个组件共用的文本拷贝、相等判定与线程亲和校验
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Component 层的 Internal 私有头**：禁止被任何公共头 include
 *      （17 篇 §1）。Component 的公共头在 `src/Component/<组件>/` 下，
 *      本头只在 `src/Component/` 目录下的实现文件之间可见。
 *
 *      **全部是 inline 函数，不带 .cpp**：这样每个组件的实现文件彼此独立，
 *      白盒测试可以直接**包含实现源文件**（见 tests/Unit/Component/ 的说明）
 *      而不产生重复符号，也不需要额外的编译单元。
 *
 *      **不含任何业务语义**：这里只有"文本拷贝/比较/线程校验"三类与业务无关
 *      的机制工具（26 篇 §0.1 的推论 1）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/thread（仅允许向下依赖）
 *  导出:   namespace xgcomp { CopyText, TextEquals, IsText, CheckAffinity }
 *  不变量: CopyText 过长时返回 XG_RANGE 且**不写入半截内容**；CheckAffinity
 *          在非创建线程上恒返回 XG_WRONG_THREAD
 *  线程:   无状态（纯函数；调用方负责在自己线程上调用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *============================================================================*/
#ifndef XGUI_COMPONENT_INTERNAL_COMPONENTUTIL_H
#define XGUI_COMPONENT_INTERNAL_COMPONENTUTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"

namespace xgcomp {

/// 文本拷贝（带容量上限）。
/// @param[in]  src 源文本（不可空）。
/// @param[out] dst 目标缓冲（不可空）。
/// @param[in]  cap 目标缓冲字节数（须 > 0）。
/// @return XgStatus 成功返回 XG_OK；空指针或零容量返回 XG_BAD_PARAM；
///         文本装不下返回 XG_RANGE（此时**不写入**任何内容）。
inline XgStatus CopyText(const char* src, char* dst, size_t cap) {
    if (src == nullptr || dst == nullptr || cap == 0) {
        return XG_BAD_PARAM;
    }
    const size_t len = strlen(src);
    if (len + 1 > cap) {
        return XG_RANGE;
    }
    memcpy(dst, src, len + 1);
    return XG_OK;
}

/// 文本相等判定（空指针视为空串）。
inline bool TextEquals(const char* a, const char* b) {
    const char* lhs = (a != nullptr) ? a : "";
    const char* rhs = (b != nullptr) ? b : "";
    return strcmp(lhs, rhs) == 0;
}

/// 非空字符串判定。
inline bool IsText(const char* s) {
    return (s != nullptr) && (s[0] != '\0');
}

/// 线程亲和校验：对象绑定创建线程，跨线程访问返回 XG_WRONG_THREAD。
inline XgStatus CheckAffinity(XgThreadId owner) {
    if (owner == XG_THREAD_INVALID) {
        return XG_BAD_PARAM;
    }
    return XgThread_AssertAffinity(owner);
}

}  // namespace xgcomp

#endif /* XGUI_COMPONENT_INTERNAL_COMPONENTUTIL_H */
