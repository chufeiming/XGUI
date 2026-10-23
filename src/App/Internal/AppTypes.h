/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppTypes.h
 *  模块:   app（L9 应用与扩展） / internal（层内类型、限额与负载）
 *  职责:   L9 自持槽位表的分区号与限额、对象负载、事件循环对象与层内共享契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（App）内可见，公共头与库目标永不可
 *      见。L9 自持对象表：L0 的 `Core/Internal/Store.h` 是 Core 私有头，
 *      depscan 明文规定"Internal 私有头只在本层内可见"，L9 无法引用；L0 公共
 *      面也没有"创建任意对象"的入口（公共头里没有 `XgObject_Create`）。故 L9
 *      维护自己的槽位表，句柄位布局仍遵 `XgHandle_Make`（partition|slot|gen），
 *      世代号语义与 L0/L7/L8 一致。
 *
 *      **分区号取 3**：L0 对象表用 0、L7 用 1、L8 用 2 ⇒ L9 用 3。跨层误用（把
 *      控件句柄当区域句柄、把区域句柄当资源包句柄）会被分区检查拦下，而不是
 *      "安静地指向了别的东西"。事件循环是 C++ 对象而不是句柄：公共面用不透明
 *      类型 `XgLoop`（以 `XgLoop**` 传出），故循环的生命周期由创建它的应用
 *      实例持有，不进句柄表。
 *
 *      **限额前置**：所有限额都在分配之前检查，超限响亮失败（XG_OVERFLOW /
 *      XG_RANGE），绝不静默截断（12 篇 §2）。**事件循环的嵌套契约**（深度上限 /
 *      退出作用域 / 外层退出收敛内层 / 共享队列的配额）写在下方 `XgLoop` 的结构
 *      说明里——那是它的**契约事实源**（公共面只冻结了函数签名）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、app/application、app/locale、
 *          app/internal/appframe
 *  导出:   XG_APP_PARTITION、限额宏、XgAppObjKind、XgAppSlot、XgLoop
 *  不变量: 每个活槽位恰有一个句柄；句柄 (partition, slot, gen) 与槽位表一致；
 *          槽位负载里的字符串副本均为 owned（随槽位销毁一并释放）
 *  线程:   负载内容 thread-affine（跨线程访问返回 XG_WRONG_THREAD）；
 *          槽位表本身加锁保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：层内类型与限额）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）；订正
 *                      `XgLoop` 的公共形态措辞（不透明类型，以 `XgLoop**` 传出）
 *      2026-10-23  rev3  事件循环的**嵌套契约**入头（深度上限 8 / 退出作用域 /
 *                      外层退出收敛内层 / 共享队列的配额）；`XgLoop` 增嵌套层栈与
 *                      帧钩子；`XgAppSlot` 增应用帧图
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_APPTYPES_H
#define XGUI_APP_INTERNAL_APPTYPES_H

#include <stddef.h>
#include <stdint.h>

#include "AppFrame.h"

#include "XGUI/App/Application.h"
#include "XGUI/App/Locale.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Input/Event.h"

#ifdef __cplusplus
extern "C" {
#endif

/// L9 自持对象表的分区号（L0 用 0、L7 用 1、L8 用 2 ⇒ L9 用 3）
#define XG_APP_PARTITION 3u

/* ── 限额（12 篇 §2：防炸弹输入；检查一律在分配之前） ─────────────────────── */
#define XG_APP_MAX_LANGUAGE_BYTES   64u     ///< 语言标签上限（字节）
#define XG_APP_MAX_REGION_BYTES     16u     ///< 区域码上限（字节）
#define XG_APP_MAX_SCRIPT_BYTES     16u     ///< 文字名上限（字节）
#define XG_APP_MAX_KEY_BYTES       256u     ///< 翻译键上限（字节）
#define XG_APP_MAX_PATH_BYTES     1024u     ///< 资源路径上限（字节）
#define XG_APP_MAX_BUNDLE_ENTRIES 4096u     ///< 单个资源包的条目数上限
#define XG_APP_MAX_BUNDLE_BYTES  (16u * 1024u * 1024u) ///< 单个资源包的字节上限
#define XG_APP_MAX_ENTRY_BYTES  (1024u * 1024u)         ///< 单个资源条目的字节上限
#define XG_APP_MAX_LOOP_QUEUE       256u   ///< 事件循环的待派发事件上限
#define XG_APP_MAX_PLUGINS           64u   ///< 同时登记的插件数上限
#define XG_APP_MAX_MOUNTS           256u   ///< 同时挂载的资源包数上限

/// 资源包格式魔数（"XGUIBUNDLE1"）
#define XG_APP_BUNDLE_MAGIC "XGUIBUNDLE1"

/// 事件循环的单轮等待切片（毫秒）：L1 平台层**没有**"等待事件"原语，
/// 故循环以切片轮询代替阻塞等待（见交付报告的依赖缺口清单）。
#define XG_APP_LOOP_SLICE_MS 8

/// 事件循环的**嵌套层数上限**（含最外层）。
///
/// 理由：10 篇 §4.2 要求"嵌套深度有上限（防止递归嵌套导致的栈溢出）"；取值 8
/// 与 25 篇 §3.3 的模态栈上限同值（模态对话框会启动嵌套事件循环）。超限返回
/// `XG_OVERFLOW`（与 L8 `XgShell_PushModal` 的模态栈上限同一个码）——**响亮失败，
/// 不静默截断**。
#define XG_APP_LOOP_MAX_NEST_DEPTH 8u

/// L9 对象种类（槽位表内区分应用实例 / 区域设置 / 资源包）
typedef enum XgAppObjKind {
    XG_APP_OBJ_NONE        = 0,  ///< 零值哨兵（空槽位）
    XG_APP_OBJ_APPLICATION = 1,  ///< 应用实例
    XG_APP_OBJ_LOCALE      = 2,  ///< 区域设置
    XG_APP_OBJ_BUNDLE      = 3   ///< 资源包
} XgAppObjKind;

/// 区域设置负载（字符串均为 owned：随槽位销毁一并释放）
typedef struct XgAppLocaleData {
    char*   language;          ///< 当前语言标签（owned；规范形式）
    char*   region;            ///< 区域码（owned；可空）
    char*   script;            ///< 文字名（owned；可空）
    int32_t direction;         ///< 生效方向（XG_DIRECTION_*）
    int32_t directionOverride; ///< 方向覆盖（-1 = 无覆盖）
    uint64_t generation;       ///< 变更代次号（单调递增，不回绕）
    XgLocaleChangedFn callback;///< 变更回调（可空）
    void*   callbackUser;      ///< 回调上下文（borrowed）
    bool    hasCallback;       ///< 是否已登记回调
} XgAppLocaleData;

/// 资源包条目负载
typedef struct XgAppBundleEntry {
    char*    path;   ///< 资源路径（owned；UTF-8；包内相对路径）
    uint32_t kind;   ///< 资源种类（XgResourceKind 值）
    uint32_t bytes;  ///< 数据字节数
    uint8_t* data;   ///< 数据（owned；与条目同寿命）
} XgAppBundleEntry;

/// 资源包负载
typedef struct XgAppBundleData {
    char*             path;    ///< 资源包路径（owned）
    XgAppBundleEntry* entries; ///< 条目数组（owned；元素按需分配）
    uint32_t          count;   ///< 条目数
    bool              mounted; ///< 是否已挂载
} XgAppBundleData;

#ifdef __cplusplus
}  /* extern "C" */
#endif

/// 事件循环对象（公共面为不透明类型；定义私有）
///
/// 说明：公共面（App/Loop.h）把循环暴露为不透明指针 `XgLoop*`，故循环**不进
/// 句柄表**——它的所有权归创建它的应用实例。
///
/// **嵌套契约**（10 篇 §4.2「允许但显式标注危险」；25 篇 §6.3–6.4；本段是它的
/// **契约事实源**）：嵌套 = 在一个事件回调里再跑一层 `Run` / `ProcessOnce` /
/// `ProcessEvents`。四条裁定：
///   ① **深度上限 8 层**（`XG_APP_LOOP_MAX_NEST_DEPTH`，与 25 篇 §3.3 的模态栈
///      同值）⇒ 超限返回 `XG_OVERFLOW`（响亮失败，与 L8 `XgShell_PushModal` 的
///      模态栈上限**同一个码**），**不静默截断**。
///   ② **退出请求按「作用域」分层**：`XgLoop_Quit` 只置**最内层 `Run` 作用域**的
///      退出标志 ⇒ 内层 `Run` 的退出**不影响外层**（这正是"可重入"的价值）；没有
///      `Run` 在跑时（手工 `ProcessOnce` 驱动）退出请求落在**基础作用域** ⇒ 它是
///      全局退出请求。**最外层作用域**（最外层 `Run` 或无 `Run`）的退出请求
///      **同时**置基础作用域的位 ⇒ "整个应用要退出"这件事在循环结束后依然可查
///      （与旧的单一全局标志同口径 ⇒ 既有宿主的观察方式不变）。作用域退出时
///      **清掉自己那一层**的标志 ⇒ 陈旧位不会污染后来的嵌套层。
///   ③ **外层退出会收敛内层**：`XgLoop_QuitRequested` 报告"当前作用域**或任一
///      外层**已请求退出" ⇒ 外层退出后，内层 `Run` / `ProcessOnce` 立即返回
///      `XG_LOOP_QUIT`，不会在外层已死时继续空转。
///   ④ **配额**：队列在嵌套层之间**共享** ⇒ 事件**不丢**（只是可能在更深层被
///      派发，这正是 10 篇 §4.2「嵌套期状态可能失效」的来源）；每层每轮**至多派发
///      一个事件** ⇒ 嵌套层不会排空队列、饿死外层；等待只发生在 `ProcessOnce` 内，
///      无限等待受 30 s 看门狗约束（超限返回 `XG_TIMEOUT`）。
///
/// 嵌套模型（字段含义）：
///   · `depth` = 当前已压入的循环层数（`Run` / `ProcessOnce` / `ProcessEvents`
///     各压一层）；`scopeDepth` = **最内层自有退出作用域的层号**（0 = 基础作用域）。
///   · 只有 `Run` **自有作用域** ⇒ 内层 `Run` 的退出请求不波及外层；`ProcessOnce`
///     / `ProcessEvents` 沿用**外层**的作用域 ⇒ 手工驱动时退出请求落在基础作用域
///     （全局），不会出现"退出请求被吞"。
///   · `quitMask` 的第 i 位 = 第 i 作用域的退出请求标志（位 0 = 基础作用域）。
struct XgLoop {
    XgThreadId affinity;       ///< 归属线程（创建线程）
    int32_t     quitMask;       ///< 退出请求位掩码（位 i = 第 i 作用域；用 atomic_ref 访问）
    bool        running;        ///< 是否正在 Run（含嵌套的外层 Run）
    bool        started;        ///< 是否曾经进入过 Run（配置冻结点）
    uint64_t    rounds;         ///< 已执行轮数
    int64_t     dispatched;     ///< 累计派发成功的事件数
    int64_t     idleRounds;     ///< 累计空转轮数
    int64_t     errors;         ///< 累计派发错误数
    uint64_t    frameErrors;    ///< 累计帧步骤失败数（帧失败不改循环的返回码）
    XgStatus    lastFrameStatus;///< 最近一次帧步骤的返回码
    XgEvent*    queue;          ///< 待派发事件 FIFO（owned）
    uint32_t    queueCapacity;  ///< FIFO 容量（事件数）
    uint32_t    queueHead;      ///< FIFO 头下标（**恒为 0**：摘除用搬移实现，不推进头
                                ///< 指针 ⇒ 搬移式摘除与"头指针推进"不能混用）
    uint32_t    queueCount;     ///< FIFO 中事件数
    uint8_t     depth;          ///< 当前嵌套层数（0 = 无层在跑）
    uint8_t     scopeDepth;     ///< 最内层自有退出作用域的层号（0 = 基础作用域）
    XgI_AppFrameHook frameHook; ///< 层内：空闲时出帧的钩子（可空）
    XgHandle    frameUser;      ///< 帧钩子的用户上下文（应用实例句柄）
};

/// L9 槽位（一个槽位 = 一个 L9 句柄对象）
typedef struct XgAppSlot {
    uint8_t        gen;      ///< 世代号（1..255）
    XgAppObjKind   kind;     ///< 对象种类
    XgThreadId     affinity; ///< 亲和线程（创建线程）
    bool           live;     ///< 是否存活
    XgHandle       handle;   ///< 本槽位的句柄（反查用）
    XgAppConfig    config;   ///< 应用配置副本（字符串指针为借用视图）
    XgLoop*        loop;     ///< 事件循环（owned；仅应用实例）
    uint64_t       eventSerial; ///< 应用实例发出事件的全局序号（单调递增）
    XgAppLocaleData locale;  ///< 区域设置负载（仅区域对象）
    XgAppBundleData bundle;  ///< 资源包负载（仅资源包对象）
    XgAppFrameGraph frame;   ///< 应用帧图（仅应用实例：求解→回写→绘制）
} XgAppSlot;

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 层内：向事件循环投递一个事件（内容拷贝进循环自有缓冲）。[INTERNAL]
 * @param[in] loop 目标循环。
 * @param[in] ev   事件内容（**内容被拷贝**，调用方仍持有自己的副本）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_QUEUE_FULL 队列已满。
 * @note **定位：L9 内部事件注入口，*不替代* L5 的队列**。它只解决"L9 事件循环
 *       在没有原生事件源（L1 缺事件源导出）时如何被驱动"；L5 的队列仍是输入
 *       事件的**唯一归属**，二者不是同一件事。
 * @warning ⚠ **不得据此认为 L5 的队列已被消费**：L5 公共面**没有**"从队列取出
 *       一个事件"的导出（只有 Post / PostToThread / Dispatch(同步) /
 *       DispatchPhase / AskCount …）⇒ 本入口**不能**代替它。真正的解法是 L5
 *       补一个公共的取事件导出（已登记为后续批次需求，见交付报告的 G2）；
 *       在那之前，L9 造这个入口**会形成第二真源**，故本入口**仅限层内**
 *       （公共冻结面没有"向循环投递事件"的导出，宿主无法直接使用它）。
 * @note 投递**不要求**目标已登记处理器：未登记的事件**保留**在队列中，
 *       等到目标登记处理器后再被派发（不丢弃 ⇒ 不丢事件）。
 */
XgStatus XgI_Loop_Post(XgLoop* loop, const XgEvent* ev);

/**
 * @brief 层内：取事件循环的待派发事件数。[INTERNAL]
 * @param[in] loop 目标循环。
 * @return 待派发事件数（0 表示队列空）。
 */
uint32_t XgI_Loop_AskPending(const XgLoop* loop);

/**
 * @brief 层内：应用实例的 locale 变更通知（把变更事件投进应用的事件循环）。[INTERNAL]
 * @param[in] locale     发生变更的区域设置句柄。
 * @param[in] generation 变更后的代次号。
 * @return XG_OK 成功；XG_NOT_FOUND 进程内没有活动应用实例。
 * @note 目标（应用实例句柄）未登记处理器时，事件保留在循环队列中等待。
 */
XgStatus XgI_App_NotifyLocaleChanged(XgLocale locale, uint64_t generation);

/**
 * @brief 层内：在已挂载的资源包里查翻译条目。[INTERNAL]
 * @param[in]  language 语言根标签（如 "zh"；空串 = 不限语言）。
 * @param[in]  key      翻译键（UTF-8）。
 * @param[out] text     译文指针（**borrowed**：随资源包卸载失效；失败时不写）。
 * @param[out] bytes    译文字节数（可空）。
 * @return XG_OK 命中；XG_NOT_FOUND 未命中。
 * @note 文本资源的内容按行解析，形如 `key=value`；路径形如
 *       `locale/<lang>/xxx.txt` 时，该条目只对 `<lang>` 语言生效，否则对所有
 *       语言生效。查找顺序为"**后挂载优先**"。
 */
XgStatus XgI_Resource_FindTranslation(const char* language, const char* key, const char** text,
                                      uint32_t* bytes);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_APPTYPES_H */
