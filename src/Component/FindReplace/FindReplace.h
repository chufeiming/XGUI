/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FindReplace.h
 *  模块:   component（可选高级控件库） / findreplace（查找替换机制）
 *  职责:   查找替换机制：文档接口、增量匹配、正则开关、匹配高亮区间
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Component 层的公共头**：它**不进 include/XGUI/ 目录**（核心冻结
 *      面不得被可选库撑大）。使用者自行把 `src/` 加入 include 路径，然后
 *      `#include "Component/FindReplace/FindReplace.h"`。
 *
 *      **只含机制，不含业务语义**（26 篇 §0.1 的推论 1）：查找替换不知道"段落"
 *      "章节"是什么，它只提供"在一段文本里找出一批区间、把区间换掉"。文本的
 *      业务含义由使用者定义。
 *
 *      **不自行实现基础控件**（推论 2）：本组件不造输入框、不造工具栏。它提供
 *      **匹配引擎 + 区间产出 + 替换执行**；悬浮栏的 UI 由宿主用 L7 既有控件拼。
 *
 *      **文档由宿主提供**：组件通过 `XgFindReplaceDocument` 三个回调访问文本
 *      （问长度 / 读一段 / 写一段），因此它能挂在编辑器的文档上，而不是逼宿主
 *      把全文复制一份给它。
 *
 *      **正则开关是真正则**：内置一个 NFA 正则引擎（支持字面、`.`、字符类、
 *      转义类、`* + ?`、分组、分支、`^ $` 锚点）。**模式非法时报错并保留旧
 *      模式**，绝不"悄悄降级成字面匹配"。
 *
 *      **所有权三态**：
 *        · `XgFindReplace*` 实例：**调用方拥有**（Create/Destroy 配对）；
 *        · 实例内部的状态与文本快照：**组件自有**（随 Destroy 整体释放）；
 *        · 文档的 `user` 指针：**借用**（组件不接管文档生命周期）；
 *        · 查询串 / 替换串：**组件自有**（调用时**拷贝**进实例）。
 *
 *      **线程亲和**：实例绑定创建线程；跨线程访问返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅向下依赖；不引用任何 Internal 私有头）
 *  导出:   XgFindReplace、XgFindReplaceDocument、XgFindReplaceOptions、
 *          XgFindReplaceMatch、XgFindReplace_*
 *  不变量: 查询串与模式始终一致（模式非法时**保留旧模式**）；匹配区间落在文档
 *          长度范围内；替换后的文档长度 = 原长度 − Σ匹配长 + Σ替换长
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *============================================================================*/
#ifndef XGUI_COMPONENT_FINDREPLACE_FINDREPLACE_H
#define XGUI_COMPONENT_FINDREPLACE_FINDREPLACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 查询串最大长度（含结尾 NUL）。
#define XG_FIND_REPLACE_QUERY_MAX 128

/// 替换串最大长度（含结尾 NUL）。
#define XG_FIND_REPLACE_REPLACE_MAX 128

/// 文本快照上限（字节）。超出 ⇒ 文档被视为过大，返回 XG_RANGE。
#define XG_FIND_REPLACE_MAX_TEXT 65536

/// 匹配区间（字节偏移；长度可为零 ⇒ 空匹配）。
typedef struct XgFindReplaceMatch {
    size_t offset;  ///< 匹配起点
    size_t length;  ///< 匹配长度
} XgFindReplaceMatch;

/// 查找选项。
typedef struct XgFindReplaceOptions {
    bool matchCase;  ///< 区分大小写
    bool wholeWord;  ///< 全词匹配（匹配两侧不得是字母数字或下划线）
    bool useRegex;   ///< 正则开关（true ⇒ 查询串按正则解释）
} XgFindReplaceOptions;

/**
 * @brief 文档访问接口（宿主提供；组件不拥有文档）。
 *
 * 三个回调都是**必需**的：组件在每次匹配前重新问长度并重读文本快照，
 * 因此宿主在替换后不必显式通知组件。
 */
typedef struct XgFindReplaceDocument {
    int32_t structSize;  ///< 结构大小（向前兼容守卫）
    void*   user;        ///< 用户数据（**借用**）
    XgStatus (*askLength)(void* user, size_t* outLength);  ///< 问文档长度
    XgStatus (*readText)(void* user, size_t offset, size_t count, char* out); ///< 读一段
    XgStatus (*writeText)(void* user, size_t offset, size_t count, const char* text); ///< 写一段
} XgFindReplaceDocument;

/// 查找替换实例（不透明类型）。
typedef struct XgFindReplace XgFindReplace;

/**
 * @brief 创建一个查找替换实例。[STABLE]
 * @param[out] out 新建实例（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       内存不足。
 * @see XgFindReplace_Destroy()
 */
XgStatus XgFindReplace_Create(XgFindReplace** out);

/**
 * @brief 销毁查找替换实例。[STABLE]
 * @param[in] fr 目标实例；NULL 时无操作。
 * @note 幂等：重复销毁安全。
 * @see XgFindReplace_Create()
 */
void XgFindReplace_Destroy(XgFindReplace* fr);

/**
 * @brief 绑定文档。[STABLE]
 * @param[in] fr  实例。
 * @param[in] doc 文档接口（不可空；结构会被**拷贝**，user 指针是**借用**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr / doc 为空，或文档回调缺失。
 * @note 绑定会清空当前匹配（文档已变，旧区间不再可信）。
 * @see XgFindReplace_SetQuery()
 */
XgStatus XgFindReplace_SetDocument(XgFindReplace* fr, const XgFindReplaceDocument* doc);

/**
 * @brief 设置查找选项。[STABLE]
 * @param[in] fr   实例。
 * @param[in] opts 选项（不可空；结构会被拷贝）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 或 opts 为空。
 * @note 改选项会**重新编译模式**（正则开关变化 ⇒ 语义变化）。
 * @see XgFindReplace_AskQuery()
 */
XgStatus XgFindReplace_SetOptions(XgFindReplace* fr, const XgFindReplaceOptions* opts);

/**
 * @brief 设置查询串与替换串（增量匹配的触发点）。[STABLE]
 * @param[in] fr        实例。
 * @param[in] findText  查询串（可空 ⇒ 空串；空串 ⇒ 匹配空区间）。
 * @param[in] replaceText 替换串（可空 ⇒ 空串）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 为空。
 * @retval XG_RANGE     文本超出长度上限（**旧查询保持不变**）。
 * @retval XG_BAD_PARAM 正则模式非法（**旧查询与旧模式保持不变**）。
 * @note 正则非法时**保留旧模式**并返回错误 ⇒ 用户改完模式前不会搜到错误结果。
 * @see XgFindReplace_FindNext()
 */
XgStatus XgFindReplace_SetQuery(XgFindReplace* fr, const char* findText,
                                 const char* replaceText);

/**
 * @brief 查询当前查询串与替换串。[STABLE]
 * @param[in]  fr         实例。
 * @param[out] findBuf    查询串缓冲（可空）。
 * @param[in]  findCap    查询串缓冲字节数。
 * @param[out] replaceBuf 替换串缓冲（可空）。
 * @param[in]  replaceCap 替换串缓冲字节数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 为空。
 * @retval XG_RANGE     缓冲过小（**不写入半截内容**）。
 * @see XgFindReplace_SetQuery()
 */
XgStatus XgFindReplace_AskQuery(XgFindReplace* fr, char* findBuf, size_t findCap,
                                char* replaceBuf, size_t replaceCap);

/**
 * @brief 查找下一处匹配。[STABLE]
 * @param[in]  fr   实例。
 * @param[in]  from 起始偏移（>= 文档长度 ⇒ 无匹配）。
 * @param[out] out  匹配区间（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 或 out 为空。
 * @retval XG_NOT_FOUND 未绑定文档、查询为空或没有匹配。
 * @note 命中的区间就是宿主做**选中高亮**的依据。
 * @see XgFindReplace_FindAll()
 */
XgStatus XgFindReplace_FindNext(XgFindReplace* fr, size_t from, XgFindReplaceMatch* out);

/**
 * @brief 列出全部匹配（两段式查询）。[STABLE]
 * @param[in]  fr    实例。
 * @param[out] buf   匹配区间缓冲（可空 ⇒ 只取数量）。
 * @param[in]  cap   缓冲容量（**以区间个数计**）。
 * @param[out] count 匹配个数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 或 count 为空。
 * @retval XG_OVERFLOW  容量不足（已写入需求数；buf 内容不可依赖）。
 * @see XgFindReplace_FindNext()
 */
XgStatus XgFindReplace_FindAll(XgFindReplace* fr, XgFindReplaceMatch* buf, int32_t cap,
                                int32_t* count);

/**
 * @brief 替换一处匹配。[STABLE]
 * @param[in] fr          实例。
 * @param[in] match       待替换的区间（不可空）。
 * @param[in] replacement 替换文本（可空 ⇒ 空串）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 或 match 为空。
 * @retval XG_NOT_FOUND 未绑定文档。
 * @retval XG_RANGE     区间越界（**文档未被修改**）。
 * @retval XG_RANGE     替换文本过长（**文档未被修改**）。
 * @see XgFindReplace_ReplaceAll()
 */
XgStatus XgFindReplace_Replace(XgFindReplace* fr, const XgFindReplaceMatch* match,
                                const char* replacement);

/**
 * @brief 替换全部匹配。[STABLE]
 * @param[in]  fr          实例。
 * @param[in]  replacement 替换文本（可空 ⇒ 空串）。
 * @param[out] outCount    实际替换次数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 或 outCount 为空。
 * @retval XG_NOT_FOUND 未绑定文档。
 * @retval XG_RANGE     替换文本过长（**文档未被修改**）。
 * @note 从后往前替换 ⇒ 前面区间的偏移不受影响。
 * @see XgFindReplace_Replace()
 */
XgStatus XgFindReplace_ReplaceAll(XgFindReplace* fr, const char* replacement, int32_t* outCount);

/**
 * @brief 查询最近一次命中的匹配。[STABLE]
 * @param[in]  fr  实例。
 * @param[out] out 匹配区间（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 或 out 为空。
 * @retval XG_NOT_FOUND 尚无命中（还没查过或没找到）。
 * @see XgFindReplace_FindNext()
 */
XgStatus XgFindReplace_AskCurrentMatch(XgFindReplace* fr, XgFindReplaceMatch* out);

/**
 * @brief 把查找替换挂到宿主控件上（安装绘制回调）。[STABLE]
 * @param[in] fr  实例。
 * @param[in] host 宿主控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 为空。
 * @retval XG_STALE_HANDLE 宿主句柄悬空。
 * @retval XG_WRONG_THREAD 宿主控件不属于当前线程。
 * @retval XG_BUSY       已挂到别的宿主控件（先 Detach）。
 * @note 绘制**只出几何骨架**（命中区间的色块）；文字由宿主叠加。
 * @see XgFindReplace_Detach()
 */
XgStatus XgFindReplace_Attach(XgFindReplace* fr, XgWidget host);

/**
 * @brief 解除宿主控件挂载（移除绘制回调）。[STABLE]
 * @param[in] fr 实例。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fr 为空。
 * @note 幂等：未挂载时无操作。
 * @see XgFindReplace_Attach()
 */
XgStatus XgFindReplace_Detach(XgFindReplace* fr);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_COMPONENT_FINDREPLACE_FINDREPLACE_H */
