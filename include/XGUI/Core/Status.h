/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Status.h
 *  模块:   core（L0 底座） / status（错误码）
 *  职责:   全内核统一错误码定义、严重级与字符串化
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **错误码即契约**：错误码在公共头定义、编号永不复用。调用方把错误码当稳定
 *      ABI，故只能追加、不可改值——新增码追加到所属模块段（XG_SEG_*）的末尾；
 *      插件与可选组件的扩展码走预留段 XG_SEG_EXT。
 *      分段编码便于诊断路由：高 16 位是模块段（Core/Platform/Draw/Text/
 *      Render/Input/Layout/Widget/Shell/App/A11y），低 16 位是段内序号；诊断层
 *      据此把错误路由到对应模块的诊断回调，不必维护一张巨大的 switch 表。
 *
 *      **内核不抛异常**：所有可失败 API 返回 XgStatus，出参后置。错误码附带严重级
 *      （none/mild/serious/fatal 四级），fatal 意味着内核状态不可信，应回滚到
 *      最近一次事务边界。
 *
 *      **MILD 级的语义是"能力缺失"而非"操作失败"**：XG_NOT_IMPLEMENTED / 
 *      XG_UNSUPPORTED 一律是 MILD——调用方对这两者的正确反应是跳过该路径
 *      （能力探测），而不是重试或报错。把"磁盘满"这类真实失败也归到 MILD
 *      会主动邀请调用方忽略一次已经丢了数据的操作（此为 XK 项目的实战教训，
 *      迁移至此并固化为规范）。
 *------------------------------------------------------------------------------
 *  依赖:   无（L0 最底层，仅标准整型）
 *  导出:   XgStatus、XgSeverity、XgStatus_Text/Segment/Number/Severity、
 *          XG_OK / XG_SUCCEEDED 宏
 *  不变量: 0 == XG_OK；模块段内序号单调递增不复用；fatal 码集固定
 *  线程:   immutable（纯查表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100：Core 底座第一片）
 *      2026-10-23  rev2  「说明」4→3 段：合并「错误码即契约」与「分段编码便于诊断路由」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *      2026-10-23  rev3  **纯追加**三个文本段错误码（批次 6 议题一：宿主注入字体源）：
 *                      XG_TEXT_FONT_PARSE(6) / XG_TEXT_FONT_LIMIT(7) /
 *                      XG_TEXT_FONT_UNSUPPORTED(8)——序号**只追加不复用**
 *                      （18 篇 §2.3.1「待核事项 ③」的幻影引用由此变成事实）
 *============================================================================*/
#ifndef XGUI_CORE_STATUS_H
#define XGUI_CORE_STATUS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// 错误码（32 位：高 16 位模块段 + 低 16 位段内序号）
/// 约定：0 恒为成功；非 0 由 XG_MAKE_STATUS(seg, no) 组装
typedef int32_t XgStatus;

/// 严重级 [STABLE]
typedef enum XgSeverity {
    XG_SEV_NONE    = 0,  ///< 无错误（仅 XG_OK 使用）
    XG_SEV_MILD    = 1,  ///< 可忽略的降级：能力缺失、桩实现、近似求值回退
    XG_SEV_SERIOUS = 2,  ///< 操作失败：内核已回滚到操作前状态（默认级别）
    XG_SEV_FATAL   = 3   ///< 内核状态不可信：必须回滚到最近事务边界（如 OOM）
} XgSeverity;

/* ───────────────────────────────────────────────────────────────────────────
 * 模块段宏（错误码高 16 位）
 * 说明：段号与 00 篇 §3 的分层一一对应（L0 Core … L9 App），便于诊断按层路由；
 *       段号一旦发布即固定，新增模块追加段号、**不得重排**。
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_SEG_CORE      0x0000  ///< L0 Core 底座
#define XG_SEG_PLATFORM  0x0001  ///< L1 Platform 平台抽象
#define XG_SEG_DRAW      0x0002  ///< L2 Draw 绘制与几何
#define XG_SEG_TEXT      0x0003  ///< L3 Text 文本与字体
#define XG_SEG_RENDER    0x0004  ///< L4 Render 渲染与合成
#define XG_SEG_INPUT     0x0005  ///< L5 Input 输入与事件
#define XG_SEG_LAYOUT    0x0006  ///< L6 Layout 布局
#define XG_SEG_WIDGET    0x0007  ///< L7 Widget 控件与样式
#define XG_SEG_SHELL     0x0008  ///< L8 Shell 窗口外壳
#define XG_SEG_APP       0x0009  ///< L9 App 应用与扩展
#define XG_SEG_A11Y      0x000A  ///< 无障碍（跨层语义，独立成段便于门禁路由）
#define XG_SEG_EXT       0x0FFF  ///< 扩展保留段（插件/可选组件）

/// 组装错误码：高 16 位段号 + 低 16 位序号（段内序号只追加不复用）
#define XG_MAKE_STATUS(seg, no) (((int32_t)(seg) << 16) | (int32_t)(no))

/* ───────────────────────────────────────────────────────────────────────────
 * 通用错误码（Core 段）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_OK                    ((XgStatus)0)  ///< 成功（唯一为 0 的码）
#define XG_BAD_PARAM             XG_MAKE_STATUS(XG_SEG_CORE, 1)  ///< 参数非法（含空指针/越界/未初始化结构）
#define XG_OOM                   XG_MAKE_STATUS(XG_SEG_CORE, 2)  ///< 内存不足或超出 Arena 配额
#define XG_STALE_HANDLE          XG_MAKE_STATUS(XG_SEG_CORE, 3)  ///< 句柄悬空（世代号不匹配）
#define XG_WRONG_PARTITION       XG_MAKE_STATUS(XG_SEG_CORE, 4)  ///< 跨分区引用
#define XG_NOT_IMPLEMENTED       XG_MAKE_STATUS(XG_SEG_CORE, 5)  ///< 未实现（骨架期显式声明，MILD 级）
#define XG_OVERFLOW              XG_MAKE_STATUS(XG_SEG_CORE, 6)  ///< 容量或数值溢出
#define XG_WRONG_THREAD          XG_MAKE_STATUS(XG_SEG_CORE, 7)  ///< 线程亲和违例：对象不属于当前线程
#define XG_IN_USE                XG_MAKE_STATUS(XG_SEG_CORE, 8)  ///< 资源正在被使用，不可销毁/重配
#define XG_UNSUPPORTED           XG_MAKE_STATUS(XG_SEG_CORE, 9)  ///< 当前平台/后端/配置不支持该能力（MILD 级）
#define XG_TIMEOUT               XG_MAKE_STATUS(XG_SEG_CORE, 10) ///< 操作超时（等待条件未在期限内满足）
#define XG_CANCELLED             XG_MAKE_STATUS(XG_SEG_CORE, 11) ///< 被调用方主动取消
#define XG_QUEUE_FULL            XG_MAKE_STATUS(XG_SEG_CORE, 12) ///< 队列已满，请求被拒绝（**未入队**）
#define XG_NOT_FOUND             XG_MAKE_STATUS(XG_SEG_CORE, 13) ///< 按键/名称查找失败
#define XG_ALREADY_EXISTS        XG_MAKE_STATUS(XG_SEG_CORE, 14) ///< 同名/同键对象已存在
#define XG_READONLY              XG_MAKE_STATUS(XG_SEG_CORE, 15) ///< 目标为只读，修改被拒绝
#define XG_RANGE                 XG_MAKE_STATUS(XG_SEG_CORE, 16) ///< 数值越界（区间/配额/上限）
#define XG_BUSY                  XG_MAKE_STATUS(XG_SEG_CORE, 17) ///< 暂时不可用，请重试

/// 成功判定宏：低 16 位为 0 即视为成功路径
/// ⚠ **MILD 级不算成功**：`XG_NOT_IMPLEMENTED` / `XG_UNSUPPORTED` 的段内序号
///   非 0，故 `XG_SUCCEEDED` 对它们返回 false。这是对的——MILD 的语义是
///   "**能力缺失**，调用方应跳过该路径"，而不是"这次调用成功了"。
///   把 MILD 当成功会让调用方以为功能可用，从而走进一条必然失败的路径。
///   要区分"成功但降级"与"能力缺失"，用 `XgStatus_Severity`。
#define XG_SUCCEEDED(st) (((st) & 0xFFFF) == 0)

/* ───────────────────────────────────────────────────────────────────────────
 * 平台段错误码（L1）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_PLATFORM_NO_DISPLAY   XG_MAKE_STATUS(XG_SEG_PLATFORM, 1)  ///< 无可用显示设备/服务端
#define XG_PLATFORM_WINDOW_LOST  XG_MAKE_STATUS(XG_SEG_PLATFORM, 2)  ///< 窗口已被平台销毁（句柄失效）
#define XG_PLATFORM_BACKEND_FAIL XG_MAKE_STATUS(XG_SEG_PLATFORM, 3)  ///< 平台后端初始化失败
#define XG_PLATFORM_NO_SURFACE   XG_MAKE_STATUS(XG_SEG_PLATFORM, 4)  ///< 无可用绘制表面（合成/渲染目标不可得）
#define XG_PLATFORM_WINDOW_CREATE_FAIL XG_MAKE_STATUS(XG_SEG_PLATFORM, 5)  ///< 平台窗口创建失败（后端拒绝或资源不足）
#define XG_PLATFORM_SURFACE_LOST XG_MAKE_STATUS(XG_SEG_PLATFORM, 6)  ///< 绘制表面失效（交换链丢失，需重建）
#define XG_PLATFORM_SCALE_UNSUPPORTED XG_MAKE_STATUS(XG_SEG_PLATFORM, 7)  ///< 当前平台不支持请求的缩放模式（MILD 级）
#define XG_PLATFORM_THEME_UNAVAILABLE XG_MAKE_STATUS(XG_SEG_PLATFORM, 8)  ///< 无平台主题（降级为内核内置主题，MILD 级）
#define XG_PLATFORM_CURSOR_UNAVAILABLE XG_MAKE_STATUS(XG_SEG_PLATFORM, 9)  ///< 不支持自定义光标图像（MILD 级）
#define XG_PLATFORM_CLIPBOARD_UNAVAILABLE XG_MAKE_STATUS(XG_SEG_PLATFORM, 10)  ///< 剪贴板不可用（无系统剪贴板，MILD 级）
#define XG_PLATFORM_BACKEND_MISMATCH XG_MAKE_STATUS(XG_SEG_PLATFORM, 11)  ///< 平台后端 ABI/能力与宿主不匹配
#define XG_PLATFORM_DISPLAY_CHANGED XG_MAKE_STATUS(XG_SEG_PLATFORM, 12)  ///< 显示器拓扑变化（热插拔/改分辨率，MILD 级）
#define XG_PLATFORM_NO_BACKEND   XG_MAKE_STATUS(XG_SEG_PLATFORM, 13)  ///< 无可用平台后端（探测链与回退链均失败）
#define XG_PLATFORM_VSYNC_UNAVAILABLE XG_MAKE_STATUS(XG_SEG_PLATFORM, 14)  ///< 无垂直同步能力（MILD 级，呈现立即返回）
#define XG_PLATFORM_INPUT_CONTEXT_FAIL XG_MAKE_STATUS(XG_SEG_PLATFORM, 15)  ///< 平台输入法上下文创建失败

/* ───────────────────────────────────────────────────────────────────────────
 * 绘制段错误码（L2）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_DRAW_EMPTY_PATH       XG_MAKE_STATUS(XG_SEG_DRAW, 1)  ///< 路径无任何可绘制段
#define XG_DRAW_UNSUPPORTED_BLEND XG_MAKE_STATUS(XG_SEG_DRAW, 2) ///< 当前后端不支持该混合模式
#define XG_DRAW_IMAGE_DECODE     XG_MAKE_STATUS(XG_SEG_DRAW, 3)  ///< 图像解码失败或格式不受支持
#define XG_DRAW_IMAGE_LIMIT      XG_MAKE_STATUS(XG_SEG_DRAW, 4)  ///< 图像尺寸超过限额（防炸弹输入）
#define XG_DRAW_DEGENERATE       XG_MAKE_STATUS(XG_SEG_DRAW, 5)  ///< 几何退化（零长路径/非法半径/NaN）
#define XG_DRAW_IMAGE_OFFSET     XG_MAKE_STATUS(XG_SEG_DRAW, 6)  ///< 图像解码失败（**错误字节偏移**见诊断负载）

/* ───────────────────────────────────────────────────────────────────────────
 * 文本段错误码（L3）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_TEXT_NO_FONT          XG_MAKE_STATUS(XG_SEG_TEXT, 1)  ///< 无匹配字体且回退链耗尽
#define XG_TEXT_ENCODING         XG_MAKE_STATUS(XG_SEG_TEXT, 2)  ///< 文本编码非法/截断的 UTF-8
#define XG_TEXT_TOO_LONG         XG_MAKE_STATUS(XG_SEG_TEXT, 3)  ///< 文本超出长度限额（防 DoS）
#define XG_TEXT_LAYOUT_LIMIT     XG_MAKE_STATUS(XG_SEG_TEXT, 4)  ///< 排版迭代超出限额（断行不收敛）
#define XG_TEXT_GLYPH_MISSING    XG_MAKE_STATUS(XG_SEG_TEXT, 5)  ///< 字形缺失且未找到回退（渲染豆腐块）
#define XG_TEXT_FONT_PARSE       XG_MAKE_STATUS(XG_SEG_TEXT, 6)  ///< 字体字节解析失败（结构非法/损坏/非字体）
#define XG_TEXT_FONT_LIMIT       XG_MAKE_STATUS(XG_SEG_TEXT, 7)  ///< 字体解析触及限额（字节/字形数/轮廓点数/坐标）
#define XG_TEXT_FONT_UNSUPPORTED XG_MAKE_STATUS(XG_SEG_TEXT, 8)  ///< 字体格式不受支持（CFF/CFF2 等，MILD 级）

/* ───────────────────────────────────────────────────────────────────────────
 * 渲染段错误码（L）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_RENDER_BACKEND_LOST   XG_MAKE_STATUS(XG_SEG_RENDER, 1)  ///< 渲染后端上下文丢失（设备重置）
#define XG_RENDER_NO_TARGET      XG_MAKE_STATUS(XG_SEG_RENDER, 2)  ///< 无有效渲染目标
#define XG_RENDER_COMMAND_LIMIT  XG_MAKE_STATUS(XG_SEG_RENDER, 3)  ///< 命令流超出限额（防递归绘制失控）
#define XG_RENDER_TEXTURE_LIMIT  XG_MAKE_STATUS(XG_SEG_RENDER, 4)  ///< 纹理资源超出限额
#define XG_RENDER_GRAPH_CYCLE    XG_MAKE_STATUS(XG_SEG_RENDER, 5)  ///< 资源依赖成环，pass 划分失败
#define XG_RENDER_NO_BATCH       XG_MAKE_STATUS(XG_SEG_RENDER, 6)  ///< 无法形成有效批（后端要求过严，MILD 级）
#define XG_RENDER_DEVICE_RESET   XG_MAKE_STATUS(XG_SEG_RENDER, 7)  ///< 设备重置请求中，本帧不提交（MILD 级）
#define XG_RENDER_PRESENT_FAIL   XG_MAKE_STATUS(XG_SEG_RENDER, 8)  ///< 呈现失败（交换链不可用）

/* ───────────────────────────────────────────────────────────────────────────
 * 输入段错误码（L5）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_INPUT_NO_DEVICE       XG_MAKE_STATUS(XG_SEG_INPUT, 1)  ///< 设备已断开
#define XG_INPUT_NO_IME          XG_MAKE_STATUS(XG_SEG_INPUT, 2)  ///< 无可用的输入法上下文
#define XG_INPUT_IME_REJECTED    XG_MAKE_STATUS(XG_SEG_INPUT, 3)  ///< 输入法拒绝了本次提交
#define XG_INPUT_CLIPBOARD_BUSY  XG_MAKE_STATUS(XG_SEG_INPUT, 4)  ///< 剪贴板被其他应用占用
#define XG_INPUT_QUEUE_OVERFLOW  XG_MAKE_STATUS(XG_SEG_INPUT, 5)  ///< 事件队列已满，请求被拒绝（**未入队**）
#define XG_INPUT_KEY_UNMAPPED    XG_MAKE_STATUS(XG_SEG_INPUT, 6)  ///< 按键在当前键盘布局下无对应字符
#define XG_INPUT_PHASE_INVALID   XG_MAKE_STATUS(XG_SEG_INPUT, 7)  ///< 事件阶段非法（派发阶段机被违反）
#define XG_INPUT_IME_UNSUPPORTED XG_MAKE_STATUS(XG_SEG_INPUT, 8)  ///< 当前平台无 IME 支持（MILD 级）
#define XG_INPUT_GESTURE_REJECTED XG_MAKE_STATUS(XG_SEG_INPUT, 9) ///< 手势被认领仲裁拒绝
#define XG_INPUT_EVENT_REJECTED  XG_MAKE_STATUS(XG_SEG_INPUT, 10) ///< 事件被处理器显式拒绝
#define XG_INPUT_TOUCH_LIMIT     XG_MAKE_STATUS(XG_SEG_INPUT, 11) ///< 触点数量超出上限

/* ───────────────────────────────────────────────────────────────────────────
 * 布局段错误码（L6）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_LAYOUT_CYCLE          XG_MAKE_STATUS(XG_SEG_LAYOUT, 1)  ///< 约束图存在环（依赖成环）
#define XG_LAYOUT_INFEASIBLE     XG_MAKE_STATUS(XG_SEG_LAYOUT, 2)  ///< 约束不可满足（最小尺寸之和超出可用空间）
#define XG_LAYOUT_DEPTH_LIMIT   XG_MAKE_STATUS(XG_SEG_LAYOUT, 3)  ///< 布局树深度超出限额（防栈溢出）

/* ───────────────────────────────────────────────────────────────────────────
 * 控件段错误码（L7）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_WIDGET_REPARENTED     XG_MAKE_STATUS(XG_SEG_WIDGET, 1)  ///< 对象已脱离原父节点，操作不再有效
#define XG_WIDGET_STYLE_INVALID  XG_MAKE_STATUS(XG_SEG_WIDGET, 2)  ///< 样式规则非法（选择器/属性/值）
#define XG_WIDGET_LAYOUT_CONFLICT XG_MAKE_STATUS(XG_SEG_WIDGET, 3) ///< 布局约束与父级分配冲突
#define XG_WIDGET_STATE_MUTATED  XG_MAKE_STATUS(XG_SEG_WIDGET, 4)  ///< 绘制回调内尝试修改状态（修改未生效）
#define XG_WIDGET_DEPTH_EXCEEDED XG_MAKE_STATUS(XG_SEG_WIDGET, 5)  ///< 控件树遍历深度超限
#define XG_WIDGET_BUSY            XG_MAKE_STATUS(XG_SEG_WIDGET, 6)  ///< 对象正在被使用（如绘制中），操作被拒
#define XG_WIDGET_KIND_LOCKED     XG_MAKE_STATUS(XG_SEG_WIDGET, 7)  ///< 控件种类已锁定，不可更改
#define XG_WIDGET_HOOK_CONFLICT   XG_MAKE_STATUS(XG_SEG_WIDGET, 8)  ///< 钩子表与已注册回调冲突
#define XG_WIDGET_VIEW_RANGE_INVALID XG_MAKE_STATUS(XG_SEG_WIDGET, 9) ///< 视图行区间非法

/* ───────────────────────────────────────────────────────────────────────────
 * 应用段错误码（L9）
 *
 * 段号与 00 篇 §3 的分层一一对应 ⇒ **不另造 "IO 段"**：I/O 不是一层，
 * 资源读取失败属 L9 应用层，诊断按段路由到 App。
 * 命名遵循 `XG_<段>_<名>`（与 Platform/Draw/Text/Input/Widget 段一致）。
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_APP_IO_OPEN_FAILED     XG_MAKE_STATUS(XG_SEG_APP, 1)  ///< 资源打开失败（不存在/权限/格式/损坏）

/* ───────────────────────────────────────────────────────────────────────────
 * 无障碍段错误码（A11y）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_A11Y_NO_SEMANTIC      XG_MAKE_STATUS(XG_SEG_A11Y, 1)  ///< 缺少可访问语义（开发构建下为硬错误）
#define XG_A11Y_TREE_BROKEN      XG_MAKE_STATUS(XG_SEG_A11Y, 2)  ///< 可访问树结构不合法（父链断裂/成环/重复 id）
#define XG_A11Y_UNSUPPORTED      XG_MAKE_STATUS(XG_SEG_A11Y, 3)  ///< 当前平台无障碍桥接不可用
#define XG_A11Y_MAPPING_MISSING  XG_MAKE_STATUS(XG_SEG_A11Y, 4)  ///< 角色缺少平台映射（无障碍桥接侧无对应）
#define XG_A11Y_NOT_REGISTERED   XG_MAKE_STATUS(XG_SEG_A11Y, 5)  ///< 对未注册的可访问对象操作
#define XG_A11Y_ROLE_LOCKED      XG_MAKE_STATUS(XG_SEG_A11Y, 6)  ///< 尝试修改已确定的角色

/**
 * @brief 取错误码所属模块段（高 16 位）。[STABLE]
 * @param[in] st 错误码。
 * @return 模块段常量（XG_SEG_* 之一；未知段返回其高 16 位原值）。
 * @note 纯位运算，无查表；诊断层据此把错误路由到对应模块处理器。
 * @see XgStatus_Number()
 */
int32_t XgStatus_Segment(XgStatus st);

/**
 * @brief 取错误码段内序号（低 16 位）。[STABLE]
 * @param[in] st 错误码。
 * @return 段内序号（0 表示成功或段内首个错误）。
 * @note 序号在同一段内单调递增且永不复用（新增错误只能追加）。
 * @see XgStatus_Segment()
 */
int32_t XgStatus_Number(XgStatus st);

/**
 * @brief 查询错误码严重级。[STABLE]
 * @param[in] st 错误码。
 * @return XgSeverity 严重级。
 * @retval XG_SEV_NONE    st == XG_OK。
 * @retval XG_SEV_SERIOUS 未登记的错误码（默认按严重处理，避免被静默忽略）。
 * @warning fatal 级意味着内核状态不可信，调用方必须回滚到最近事务边界。
 * @see XgSeverity
 */
XgSeverity XgStatus_Severity(XgStatus st);

/**
 * @brief 错误码稳定文本（供日志与诊断展示）。[STABLE]
 * @param[in] st 错误码。
 * @return 静态字符串指针，调用方禁止释放。
 * @retval 未登记的错误码 → 返回 `XG_` 前缀 + `UNKNOWN` 的哨兵文本
 *         （**该串是字面量、不是符号**，恒非 NULL）。
 * @note 文本不作为控制流依据（不解析字符串判错），仅供展示与日志。
 * @see XgStatus_Severity()
 */
const char* XgStatus_Text(XgStatus st);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_STATUS_H */
