/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Text.h
 *  模块:   platform（L1 平台抽象） / internal（私有契约：定长文本工具）
 *  职责:   定长拷贝/追加/两段式交付三个文本工具（内核禁动态字符串）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么单独成头**：这三个工具被平台层各处（后端注册表、离屏后端、主题、
 *      光标、剪贴板……）共用，而它们与"表面的句柄表""后端的操作表"是两件不同的
 *      事 ⇒ 独立成头，避免各处为了两个字符串函数而拉进整个 `SurfaceImpl.h`。
 *
 *      **内核禁动态字符串**：所有文本缓冲的长度都已知或有上限 ⇒ 这三个工具
 *      都是"定长"语义（拷贝被截断、追加被截断、两段式报需求长度）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   （私有，非公共 ABI 面）XgI_CopyText、XgI_AppendText、XgI_CopyTwoStage
 *  不变量: 输出缓冲恒以 NUL 结尾
 *  线程:   immutable（纯函数；无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（自 SurfaceImpl.h 抽出：后端层不再依赖表面句柄表）
 *============================================================================*/
#ifndef XGUI_PLATFORM_INTERNAL_TEXT_H
#define XGUI_PLATFORM_INTERNAL_TEXT_H

#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 定长文本工具（内核禁动态字符串；所有文本缓冲长度都已知或有上限） ─── */

/** 定长拷贝（总是 NUL 结尾；超长部分被截断） */
static inline void XgI_CopyText(char* dst, int32_t cap, const char* src) {
    if (dst == nullptr || cap <= 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    int32_t i = 0;
    while (i < cap - 1 && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

/** 定长追加（len 为当前长度；返回后 len 为新长度） */
static inline void XgI_AppendText(char* dst, int32_t cap, int32_t* len, const char* src) {
    if (dst == nullptr || cap <= 0 || len == nullptr || src == nullptr) {
        return;
    }
    int32_t i = *len;
    int32_t s = 0;
    while (i < cap - 1 && src[s] != '\0') {
        dst[i] = src[s];
        ++i;
        ++s;
    }
    dst[i] = '\0';
    *len = i;
}

/**
 * 交付一段文本给调用方（两段式：buf 为空只报长度；容量不足报 XG_OVERFLOW）。
 * @param[out] buf  接收缓冲（可空 = 只问长度）
 * @param[in]  cap  缓冲字节数
 * @param[out] len  需求长度（含结尾 NUL）或实际长度（不含 NUL）
 * @param[in]  text 源文本（不可空）
 * @return XG_OK / XG_OVERFLOW / XG_BAD_PARAM
 */
static inline XgStatus XgI_CopyTwoStage(char* buf, int32_t cap, int32_t* len, const char* text) {
    if (text == nullptr) {
        text = "";
    }
    int32_t need = 0;
    while (text[need] != '\0') {
        ++need;
    }
    ++need;  /* 需求长度含结尾 NUL */
    if (buf == nullptr) {
        if (len != nullptr) {
            *len = need;
        }
        return XG_OK;
    }
    if (cap <= 0) {
        return XG_BAD_PARAM;
    }
    if (cap < need) {
        if (len != nullptr) {
            *len = need;
        }
        return XG_OVERFLOW;
    }
    int32_t i = 0;
    while (i < need) {
        buf[i] = text[i];
        ++i;
    }
    if (len != nullptr) {
        *len = need - 1;
    }
    return XG_OK;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_INTERNAL_TEXT_H */
