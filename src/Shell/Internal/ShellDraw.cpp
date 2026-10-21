/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellDraw.cpp
 *  模块:   shell（L8 窗口外壳） / internal（外壳绘制意图实现）
 *  职责:   标题栏/菜单栏的语义化绘制意图构建与 UTF-8 → 码点转换
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **UTF-8 → 码点**：本层不依赖 L3 文本层，但码点串是"文本意图"的载体
 *      ⇒ 自带一个**宽松解码器**：非法序列按 U+FFFD（替换符）处理并前进一个
 *      字节。宽松而非报错，因为坏字节应**显形**（画成替换符）而不是被静默
 *      丢弃（"不静默截断"在文本上的等价要求）。
 *
 *      **度量不自造**：本层没有字体引擎 ⇒ 文本推进宽度必须由调用方给出；
 *      缺失即 XG_BAD_PARAM（不猜、不用经验常数近似）。
 *
 *      **确定性**：意图条目只由策略记录、参数与码点决定，遍历顺序固定 ⇒
 *      同输入两次构建**逐字节相同**。
 *------------------------------------------------------------------------------
 *  依赖:   shell/internal/shelldraw、shell/internal/shellpolicy、
 *          shell/internal/shellstore、shell/internal/shellmenumodel
 *  导出:   XgI_ShellBuildTitleBarOps、XgI_ShellBuildMenuBarOps
 *  不变量: 意图条目只引用本次构建产出的码点缓冲；同输入 ⇒ 同输出
 *  线程:   与所属窗口/菜单同线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：外壳绘制意图）
 *============================================================================*/
#include "Shell/Internal/ShellDraw.h"

#include <string.h>

#include "Shell/Internal/ShellMenuModel.h"
#include "Shell/Internal/ShellPolicy.h"
#include "Shell/Internal/ShellStore.h"

namespace {

/// Unicode 替换字符（非法 UTF-8 序列的显形结果）
constexpr uint32_t kReplacementChar = 0xFFFDu;

/// 解码一个 UTF-8 码点（宽松：非法序列返回替换符并前进一个字节）。
uint32_t decodeUtf8(const char* text, int32_t* index) {
    const unsigned char lead = static_cast<unsigned char>(text[*index]);
    if (lead < 0x80u) {
        *index += 1;
        return lead;
    }
    int32_t extra = 0;
    uint32_t code = 0u;
    if ((lead & 0xE0u) == 0xC0u) {
        extra = 1;
        code = lead & 0x1Fu;
    } else if ((lead & 0xF0u) == 0xE0u) {
        extra = 2;
        code = lead & 0x0Fu;
    } else if ((lead & 0xF8u) == 0xF0u) {
        extra = 3;
        code = lead & 0x07u;
    } else {
        *index += 1;
        return kReplacementChar;
    }
    for (int32_t i = 1; i <= extra; ++i) {
        const unsigned char cont = static_cast<unsigned char>(text[*index + i]);
        if ((cont & 0xC0u) != 0x80u) {
            *index += 1;
            return kReplacementChar;
        }
        code = (code << 6) | (cont & 0x3Fu);
    }
    *index += extra + 1;
    return code;
}

/// 统计一段 UTF-8 文本的码点个数。
uint32_t countCodePoints(const char* text) {
    if (text == nullptr) {
        return 0u;
    }
    const int32_t len = static_cast<int32_t>(strlen(text));
    int32_t index = 0;
    uint32_t count = 0u;
    while (index < len) {
        (void)decodeUtf8(text, &index);
        count += 1u;
    }
    return count;
}

/// 把一段 UTF-8 文本转成码点序列（写入调用方缓冲）。
void writeCodePoints(const char* text, uint32_t* out, uint32_t cap, uint32_t* written) {
    if (text == nullptr || out == nullptr) {
        *written = 0u;
        return;
    }
    const int32_t len = static_cast<int32_t>(strlen(text));
    int32_t index = 0;
    uint32_t count = 0u;
    while (index < len && count < cap) {
        out[count] = decodeUtf8(text, &index);
        count += 1u;
    }
    *written = count;
}

} // namespace

XgStatus XgI_ShellBuildTitleBarOps(const XgShellTitleBarArgs* args,
                                   XgShellDrawOp* ops, uint32_t opCap, uint32_t* opCount,
                                   uint32_t* codePoints, uint32_t cpCap, uint32_t* cpCount) {
    if (args == nullptr || opCount == nullptr || cpCount == nullptr) {
        return XG_BAD_PARAM;
    }
    if (args->w <= 0 || args->h <= 0) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(args->window)) {
        return XG_BAD_PARAM;
    }

    XgI_Shell_Lock();
    XgShellWindowPolicy* policy = nullptr;
    XgStatus st = XgI_ShellPolicy_ResolveWindow(args->window, &policy);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }

    /* 有效布局：隐藏的按钮在布局里是 -1 */
    int32_t order[3];
    for (int32_t i = 0; i < 3; ++i) {
        order[i] = policy->layout.buttonOrder[i];
        if (order[i] >= 0 && order[i] <= XG_TITLEBAR_CLOSE &&
            !policy->buttonVisible[order[i]]) {
            order[i] = -1;
        }
    }
    const int32_t buttonSize = policy->layout.buttonSize;
    const bool hasTitle = (args->titleCodePoints != nullptr && args->titleCodePointCount > 0u &&
                           args->titleAdvance >= 0);
    const uint32_t titleCount = hasTitle ? args->titleCodePointCount : 0u;

    uint32_t visibleButtons = 0u;
    for (int32_t i = 0; i < 3; ++i) {
        if (order[i] >= 0) {
            visibleButtons += 1u;
        }
    }
    const uint32_t requiredOps = 1u + visibleButtons + (hasTitle ? 1u : 0u);
    const uint32_t requiredPoints = titleCount;

    if ((ops == nullptr && opCap > 0u) || (codePoints == nullptr && cpCap > 0u)) {
        XgI_Shell_Unlock();
        return XG_BAD_PARAM;
    }
    if (ops == nullptr || codePoints == nullptr) {
        /* 只算数量 */
        *opCount = requiredOps;
        *cpCount = requiredPoints;
        XgI_Shell_Unlock();
        return XG_OK;
    }
    if (opCap < requiredOps || cpCap < requiredPoints) {
        XgI_Shell_Unlock();
        return XG_OVERFLOW;  /* 限额前置：不截断 */
    }

    uint32_t written = 0u;
    /* ① 标题栏背景 */
    ops[written].kind = XG_SHELL_DRAW_FILL_RECT;
    ops[written].x = args->x;
    ops[written].y = args->y;
    ops[written].w = args->w;
    ops[written].h = args->h;
    ops[written].color = args->backgroundColor;
    ops[written].lineWidth = 0u;
    ops[written].fontId = 0u;
    ops[written].firstCodePoint = 0u;
    ops[written].codePointCount = 0u;
    written += 1u;

    /* ② 按钮组（右对齐；组内自左向右） */
    int32_t cursor = args->x + args->w - static_cast<int32_t>(visibleButtons) * buttonSize;
    for (int32_t i = 0; i < 3; ++i) {
        if (order[i] < 0) {
            continue;
        }
        ops[written].kind = XG_SHELL_DRAW_FILL_RECT;
        ops[written].x = cursor;
        ops[written].y = args->y + (args->h - buttonSize) / 2;
        ops[written].w = buttonSize;
        ops[written].h = buttonSize;
        ops[written].color = args->buttonColor;
        ops[written].lineWidth = 0u;
        ops[written].fontId = 0u;
        ops[written].firstCodePoint = 0u;
        ops[written].codePointCount = 0u;
        written += 1u;
        cursor += buttonSize;
    }

    /* ③ 标题文本（码点串 + 字体描述；排版交给上层/L3） */
    uint32_t points = 0u;
    if (hasTitle) {
        for (uint32_t i = 0; i < titleCount; ++i) {
            codePoints[points] = args->titleCodePoints[i];
            points += 1u;
        }
        ops[written].kind = XG_SHELL_DRAW_TEXT_RUN;
        ops[written].x = args->x;
        ops[written].y = args->y;
        ops[written].w = args->titleAdvance;
        ops[written].h = args->h;
        ops[written].color = args->titleColor;
        ops[written].lineWidth = 0u;
        ops[written].fontId = args->fontId;
        ops[written].firstCodePoint = 0u;
        ops[written].codePointCount = titleCount;
        written += 1u;
    }

    *opCount = written;
    *cpCount = points;
    XgI_Shell_Unlock();
    return XG_OK;
}

XgStatus XgI_ShellBuildMenuBarOps(const XgShellMenuBarArgs* args,
                                  XgShellDrawOp* ops, uint32_t opCap, uint32_t* opCount,
                                  uint32_t* codePoints, uint32_t cpCap, uint32_t* cpCount) {
    if (args == nullptr || opCount == nullptr || cpCount == nullptr) {
        return XG_BAD_PARAM;
    }
    if (args->w <= 0 || args->h <= 0) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(args->menu)) {
        return XG_BAD_PARAM;
    }

    XgI_Shell_Lock();
    XgShellSlot* menuSlot = nullptr;
    XgStatus st = XgI_ShellStore_Resolve(args->menu, XG_SHELL_OBJ_MENU, &menuSlot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }

    /* 根级项 = 菜单栏的各菜单；标签文本取自模型（UTF-8） */
    const uint32_t rootCount = menuSlot->menu.rootCount;
    if (args->advances == nullptr || args->advanceCount < rootCount) {
        XgI_Shell_Unlock();
        return XG_BAD_PARAM;  /* 度量必须由上层给：本层没有字体引擎 */
    }

    uint32_t requiredPoints = 0u;
    XgMenuItem child = menuSlot->menu.firstRoot;
    while (child != XG_HANDLE_NULL) {
        XgShellSlot* childSlot = nullptr;
        if (XgI_ShellStore_Resolve(child, XG_SHELL_OBJ_MENU_ITEM, &childSlot) != XG_OK) {
            break;
        }
        requiredPoints += countCodePoints(childSlot->item.label);
        child = childSlot->item.nextSibling;
    }
    const uint32_t requiredOps = 1u + rootCount;

    if (ops == nullptr || codePoints == nullptr) {
        *opCount = requiredOps;
        *cpCount = requiredPoints;
        XgI_Shell_Unlock();
        return XG_OK;
    }
    if (opCap < requiredOps || cpCap < requiredPoints) {
        XgI_Shell_Unlock();
        return XG_OVERFLOW;
    }

    uint32_t written = 0u;
    ops[written].kind = XG_SHELL_DRAW_FILL_RECT;
    ops[written].x = args->x;
    ops[written].y = args->y;
    ops[written].w = args->w;
    ops[written].h = args->h;
    ops[written].color = args->backgroundColor;
    ops[written].lineWidth = 0u;
    ops[written].fontId = 0u;
    ops[written].firstCodePoint = 0u;
    ops[written].codePointCount = 0u;
    written += 1u;

    uint32_t points = 0u;
    int32_t cursor = args->x;
    uint32_t index = 0u;
    child = menuSlot->menu.firstRoot;
    while (child != XG_HANDLE_NULL) {
        XgShellSlot* childSlot = nullptr;
        if (XgI_ShellStore_Resolve(child, XG_SHELL_OBJ_MENU_ITEM, &childSlot) != XG_OK) {
            break;
        }
        uint32_t produced = 0u;
        writeCodePoints(childSlot->item.label, codePoints + points, cpCap - points, &produced);
        points += produced;
        ops[written].kind = XG_SHELL_DRAW_TEXT_RUN;
        ops[written].x = cursor;
        ops[written].y = args->y;
        ops[written].w = args->advances[index];
        ops[written].h = args->h;
        ops[written].color = args->textColor;
        ops[written].lineWidth = 0u;
        ops[written].fontId = args->fontId;
        ops[written].firstCodePoint = points - produced;
        ops[written].codePointCount = produced;
        written += 1u;
        cursor += args->advances[index];
        index += 1u;
        child = childSlot->item.nextSibling;
    }

    *opCount = written;
    *cpCount = points;
    XgI_Shell_Unlock();
    return XG_OK;
}
