/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CodeEditor.h
 *  模块:   component（可选高级控件库） / codeeditor（代码编辑器机制）
 *  职责:   代码编辑器机制：行模型、选区、缩进、token 着色钩子与折叠
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Component 层的公共头**：它不进 include/XGUI/ 目录（核心冻结
 *      面不得被可选库撑大）。使用者自行把 `src/` 加入 include 路径，然后
 *      `#include "Component/CodeEditor/CodeEditor.h"`。
 *
 *      **只含机制，不含业务语义**（26 篇 §0.1 的推论 1）：编辑器不知道"C++"
 *      "Python"是什么，它只提供"行、列、选区、缩进、按行着色、折叠"。着色
 *      规则是数据：宿主把"什么是关键字"通过 token 回调喂进来，组件只负责
 *      调用、切分与缓存槽位。
 *      不自行实现基础控件（推论 2）：本组件不造文本框、不造滚动条、不造
 *      查找栏（查找替换是同层的另一个组件）。它提供文档模型与编辑原语；
 *      呈现（光标、滚动、命中）由宿主用 L7 既有控件拼装。
 *
 *      **所有权三态**：
 *        · `XgCodeEditor*` 实例：调用方拥有（Create/Destroy 配对）；
 *        · 实例内部的文本缓冲与行索引：组件自有（随 Destroy 整体释放）；
 *        · token 回调的 `user` 指针：借用（组件不接管其生命周期）。
 *      线程亲和：实例绑定创建线程；跨线程访问返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅向下依赖；不引用任何 Internal 私有头）
 *  导出:   XgCodeEditor、XgCodeToken、XgCodeTokenizerFn、XgCodeSelection、
 *          XgCodeEditor_*
 *  不变量: 行号在 [0, 行数) 内；行索引与文本内容一致；折叠区间满足
 *          0 <= 起始行 <= 结束行 < 行数；可见行列表不含被折叠隐藏的行
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#ifndef XGUI_COMPONENT_CODEEDITOR_CODEEDITOR_H
#define XGUI_COMPONENT_CODEEDITOR_CODEEDITOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 文本缓冲上限（字节）。
#define XG_CODE_EDITOR_MAX_TEXT 262144

/// 行数上限（超限返回 XG_OVERFLOW）。
#define XG_CODE_EDITOR_MAX_LINES 4096

/// 单行读出缓冲的建议上限（宿主按需申请；本组件不预分配）。
#define XG_CODE_EDITOR_LINE_HINT 512

/// token 类别（**由宿主定义**：组件不解释类别含义，只搬运）。
typedef struct XgCodeToken {
    int32_t start;   ///< 起始列（字节偏移）
    int32_t length;  ///< 长度（字节）
    int32_t kind;    ///< 类别（宿主的着色规则给出的整数）
} XgCodeToken;

/// 选区（行 + 列；列是字节偏移）。
typedef struct XgCodeSelection {
    int32_t startLine;    ///< 起始行
    int32_t startColumn;  ///< 起始列
    int32_t endLine;      ///< 结束行
    int32_t endColumn;    ///< 结束列
    bool     hasSelection; ///< 是否存在选区（false ⇒ 光标态）
} XgCodeSelection;

/**
 * @brief token 着色回调（宿主提供规则）。
 * @param[in]  user        用户数据（**借用**）。
 * @param[in]  line        行文本（**借用**，仅在调用期间有效）。
 * @param[in]  lineLength  行长度（字节）。
 * @param[out] buf         token 输出缓冲（可空 ⇒ 只问数量）。
 * @param[in]  cap         缓冲容量（**以 token 个数计**）。
 * @param[out] outCount    token 个数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @note 回调**不得**修改编辑器状态（它只做分类）。
 */
typedef XgStatus (*XgCodeTokenizerFn)(void* user, const char* line, int32_t lineLength,
                                       XgCodeToken* buf, int32_t cap, int32_t* outCount);

/// 代码编辑器实例（不透明类型）。
typedef struct XgCodeEditor XgCodeEditor;

/**
 * @brief 创建一个代码编辑器实例。[STABLE]
 * @param[out] out 新建实例（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       内存不足。
 * @see XgCodeEditor_Destroy()
 */
XgStatus XgCodeEditor_Create(XgCodeEditor** out);

/**
 * @brief 销毁代码编辑器实例。[STABLE]
 * @param[in] ed 目标实例；NULL 时无操作。
 * @note 幂等：重复销毁安全。
 * @see XgCodeEditor_Create()
 */
void XgCodeEditor_Destroy(XgCodeEditor* ed);

/**
 * @brief 整体设置文本（重建行索引）。[STABLE]
 * @param[in] ed   实例。
 * @param[in] text 文本（可空 ⇒ 等价空串）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @retval XG_OVERFLOW 文本超出上限或行数超上限（**旧文本保持不变**）。
 * @see XgCodeEditor_AskLineCount()
 */
XgStatus XgCodeEditor_SetText(XgCodeEditor* ed, const char* text);

/**
 * @brief 查询行数。[STABLE]
 * @param[in]  ed  实例。
 * @param[out] out 行数（不可空；空文本恒为 1 行）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 或 out 为空。
 * @see XgCodeEditor_SetText()
 */
XgStatus XgCodeEditor_AskLineCount(XgCodeEditor* ed, int32_t* out);

/**
 * @brief 读出一行的文本（不含行尾换行）。[STABLE]
 * @param[in]  ed   实例。
 * @param[in]  line 行号（0 起）。
 * @param[out] buf  接收缓冲（可空 ⇒ 只问长度）。
 * @param[in]  cap  缓冲字节数。
 * @param[out] len  实际长度（不含结尾 NUL；不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 或 len 为空。
 * @retval XG_RANGE     行号越界。
 * @retval XG_RANGE     缓冲过小（**不写入半截内容**）。
 * @see XgCodeEditor_AskLineCount()
 */
XgStatus XgCodeEditor_GetLine(XgCodeEditor* ed, int32_t line, char* buf, size_t cap,
                               int32_t* len);

/**
 * @brief 设置选区。[STABLE]
 * @param[in] ed       实例。
 * @param[in] sel      选区（不可空；结构会被拷贝）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 或 sel 为空。
 * @retval XG_RANGE     行号或列号越界（**选区保持不变**）。
 * @see XgCodeEditor_AskSelection()
 */
XgStatus XgCodeEditor_SetSelection(XgCodeEditor* ed, const XgCodeSelection* sel);

/**
 * @brief 查询选区。[STABLE]
 * @param[in]  ed  实例。
 * @param[out] out 选区输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 或 out 为空。
 * @see XgCodeEditor_SetSelection()
 */
XgStatus XgCodeEditor_AskSelection(XgCodeEditor* ed, XgCodeSelection* out);

/**
 * @brief 设置缩进参数。[STABLE]
 * @param[in] ed         实例。
 * @param[in] tabWidth   缩进宽度（列数；须 >= 1）。
 * @param[in] insertSpaces true ⇒ 用空格缩进；false ⇒ 用制表符。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @retval XG_RANGE     缩进宽度非法（**参数保持不变**）。
 * @see XgCodeEditor_Indent()
 */
XgStatus XgCodeEditor_SetIndent(XgCodeEditor* ed, int32_t tabWidth, bool insertSpaces);

/**
 * @brief 调整一段行的缩进。[STABLE]
 * @param[in] ed       实例。
 * @param[in] firstLine 首行行号。
 * @param[in] lineCount 行数（须 > 0）。
 * @param[in] levels   缩进级数（正 ⇒ 增加；负 ⇒ 减少；0 ⇒ 无操作）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @retval XG_RANGE     行号越界（**文本保持不变**）。
 * @retval XG_OVERFLOW  调整后文本超出上限（**文本保持不变**）。
 * @note 减少缩进时不会把行缩到负缩进（已经贴左的行不再变）。
 * @see XgCodeEditor_SetIndent()
 */
XgStatus XgCodeEditor_Indent(XgCodeEditor* ed, int32_t firstLine, int32_t lineCount,
                              int32_t levels);

/**
 * @brief 注册 token 着色回调（覆盖先前注册）。[STABLE]
 * @param[in] ed   实例。
 * @param[in] fn   回调（传 NULL 注销）。
 * @param[in] user 用户数据（**借用**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @see XgCodeEditor_TokenizeLine()
 */
XgStatus XgCodeEditor_SetTokenizer(XgCodeEditor* ed, XgCodeTokenizerFn fn, void* user);

/**
 * @brief 对一行做 token 着色（两段式查询）。[STABLE]
 * @param[in]  ed   实例。
 * @param[in]  line 行号（0 起）。
 * @param[out] buf  token 缓冲（可空 ⇒ 只问数量）。
 * @param[in]  cap  缓冲容量（**以 token 个数计**）。
 * @param[out] count token 个数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 或 count 为空。
 * @retval XG_RANGE     行号越界。
 * @retval XG_OVERFLOW  容量不足（已写入需求数；buf 内容不可依赖）。
 * @retval XG_NOT_IMPLEMENTED 未注册着色回调。
 * @note **着色按行进行** ⇒ 宿主只需重算被改动行的 token（增量排版的落点）。
 * @see XgCodeEditor_SetTokenizer()
 */
XgStatus XgCodeEditor_TokenizeLine(XgCodeEditor* ed, int32_t line, XgCodeToken* buf,
                                    int32_t cap, int32_t* count);

/**
 * @brief 新增一个折叠区间。[STABLE]
 * @param[in] ed        实例。
 * @param[in] startLine 折叠起始行（**该行本身仍然可见**）。
 * @param[in] endLine   折叠结束行（该行及其之前的行被隐藏）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @retval XG_RANGE     行号越界或起始 > 结束（**折叠集合不变**）。
 * @retval XG_ALREADY_EXISTS 同一区间已存在（**折叠集合不变**）。
 * @see XgCodeEditor_AskVisibleLines()
 */
XgStatus XgCodeEditor_AddFold(XgCodeEditor* ed, int32_t startLine, int32_t endLine);

/**
 * @brief 移除一个折叠区间。[STABLE]
 * @param[in] ed        实例。
 * @param[in] startLine 折叠起始行。
 * @param[in] endLine   折叠结束行。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @retval XG_NOT_FOUND 区间不存在（**折叠集合不变**）。
 * @see XgCodeEditor_AddFold()
 */
XgStatus XgCodeEditor_RemoveFold(XgCodeEditor* ed, int32_t startLine, int32_t endLine);

/**
 * @brief 查询折叠区间数量。[STABLE]
 * @param[in]  ed  实例。
 * @param[out] out 数量（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 或 out 为空。
 * @see XgCodeEditor_AddFold()
 */
XgStatus XgCodeEditor_AskFoldCount(XgCodeEditor* ed, int32_t* out);

/**
 * @brief 列出折叠后的可见行号（两段式查询）。[STABLE]
 * @param[in]  ed    实例。
 * @param[out] buf   行号缓冲（可空 ⇒ 只问数量）。
 * @param[in]  cap   缓冲容量（**以行号个数计**）。
 * @param[out] count 可见行数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 或 count 为空。
 * @retval XG_OVERFLOW  容量不足（已写入需求数；buf 内容不可依赖）。
 * @see XgCodeEditor_AddFold()
 */
XgStatus XgCodeEditor_AskVisibleLines(XgCodeEditor* ed, int32_t* buf, int32_t cap,
                                       int32_t* count);

/**
 * @brief 把代码编辑器挂到宿主控件上（安装绘制回调）。[STABLE]
 * @param[in] ed   实例。
 * @param[in] host 宿主控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @retval XG_STALE_HANDLE 宿主句柄悬空。
 * @retval XG_WRONG_THREAD 宿主控件不属于当前线程。
 * @retval XG_BUSY       已挂到别的宿主控件（先 Detach）。
 * @note 绘制**只出几何骨架**（行号槽位与 token 色带）；文字由宿主叠加。
 * @see XgCodeEditor_Detach()
 */
XgStatus XgCodeEditor_Attach(XgCodeEditor* ed, XgWidget host);

/**
 * @brief 解除宿主控件挂载（移除绘制回调）。[STABLE]
 * @param[in] ed 实例。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ed 为空。
 * @note 幂等：未挂载时无操作。
 * @see XgCodeEditor_Attach()
 */
XgStatus XgCodeEditor_Detach(XgCodeEditor* ed);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_COMPONENT_CODEEDITOR_CODEEDITOR_H */
