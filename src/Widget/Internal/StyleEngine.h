/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   StyleEngine.h
 *  模块:   widget（L7 控件与样式） / style（样式引擎内部模型与层内核对接口）
 *  职责:   样式引擎的私有数据结构（选择器、规则、绑定、主题变量）与内部接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **定长值 + 变长结构**：样式值（`XgStyleValue`）是定长 tagged 联合体，
 *      因为增量失效的正确性论证（09 篇 §5.4）依赖"属性表 Diff 能逐字段比较值"
 *      ——若值里含指针，指针比较会给出错误的"未变化"结论，静默漏掉失效。而选
 *      择器段数由输入决定，定长会浪费内存（1e5 条规则 × 64 段），故选择器段
 *      存为**变长数组**（分配在调用方 Arena 内，与解析产物同生命周期）。
 *
 *      **旁表而不是直接问控件树**：L7 各兄弟模块各自维护旁表（WidgetCore.h
 *      的文件头已定此纪律），故样式引擎自持"样式相关快照"（kind/state/id/
 *      class/父子链），由控件层经 `XgI_StyleBindWidget` 喂入。理由：交互状
 *      态掩码（`XG_STATE_*`）在公共头里**没有查询入口**（`XgInteraction_
 *      AskState` 属兄弟模块），样式引擎若自己去问，就得依赖兄弟模块的实现
 *      时序——那会让样式模块的可用性取决于别人何时交付。
 *
 *      **失效靠"规则级依赖"而不是"代次全扫"**：每个绑定记录自己命中过的规
 *      则指纹（hash + 来源层 + 源码序）。样式表变更时，只重编译"命中了变化
 *      规则"或"新规则开始命中"的绑定；其余绑定**连候选都不进**（09 篇
 *      §5.4/§5.5：禁止全量清空缓存——Qt 的 QSS 正是这么做的）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、widget/style、
 *          widget/theme、widget/widget、widget/interaction（同层或向下）
 *  导出:   本头声明的 XgI_Style* / XgI_Theme* 内部接口（非公共 ABI）
 *  不变量: 属性表条目按 prop 升序且无重复；绑定表的父子链双向一致；
 *          规则指纹在同一张表内唯一标识一条规则
 *  线程:   thread-affine（样式对象绑定创建线程）；引擎内部状态由互斥量保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 样式系统与主题真实实现）
 *      2026-10-22  rev2  追加 `XgI_StyleAskCompileCalls()`（样式编译入口的
 *                      确定性计数）与 `XgI_StyleAskProps()`（**一次加锁**的
 *                      批量属性查询 + 编译产物代次）⇒ 控件层可缓存样式解析
 *                      结果而不必每帧重编译；`StyleBinding::tableGeneration`
 *                      给出"产物有没有变过"的权威判据。
 *      2026-10-23  rev3  追加 `XgI_StyleAskTable()`（编译产物表的**借用视图**）
 *                      ⇒ 兑现 `XgPaintCtx.style` 的公共面承诺（缺口 D-09）。
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_STYLEENGINE_H
#define XGUI_WIDGET_INTERNAL_STYLEENGINE_H

#include <stdint.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Widget.h"

namespace xgui_style {

/* ── 限额（12 篇 §2.3 登记表：样式表 深度 64 / 节点数 1e5 / 字节 16 MiB / 时长 200 ms） ──
 * 四类限额缺一不可：深度防嵌套爆栈、节点数防记录爆炸、字节防输入过大、时长防
 * 算法复杂度攻击（T3）。它们在**任何按输入值决定的分配之前**检查（12 篇 §2.2）。
 */
constexpr int32_t kLimitDepth = 64;                ///< 选择器链深度上限
constexpr int32_t kLimitNodes = 100000;            ///< 规则数 + 声明数上限
constexpr int32_t kLimitBytes = 16 * 1024 * 1024;  ///< 样式表文本字节上限
constexpr int32_t kLimitMillis = 200;              ///< 单次解析时长上限（毫秒）

/* ── 结构上限（实现层的自限，避免单条规则吃掉配额） ─────────────────────────── */
constexpr int32_t kMaxParts = 64;      ///< 选择器段数上限（= 深度限额）
constexpr int32_t kMaxClasses = 4;     ///< 单个简单选择器的类名数上限
constexpr int32_t kMaxVarRefs = 4;     ///< 单条规则引用的变量数上限
constexpr int32_t kMaxVars = 16;       ///< 单个主题的变量数上限
constexpr int32_t kMaxChain = 64;      ///< 祖先链长度上限（匹配用）
constexpr int32_t kNameLen = 24;       ///< 标识符 / 类名 / 变量名长度上限
constexpr int32_t kTypeLen = 16;       ///< 类型名长度上限
constexpr int32_t kMaxChainEntries = 4;///< 生效链层数上限

/* ── 句柄分区号（L7 私有；与 Platform 的 1..4 不冲突，Core 的对象表用 0） ───── */
constexpr uint32_t kPartitionSheet = 20u;  ///< 样式表句柄分区
constexpr uint32_t kPartitionTheme = 21u;  ///< 主题句柄分区

/* ── 来源层优先级（09 篇 §5.2 层级表；数值越大越强） ───────────────────────── */
constexpr int32_t kPriorityApp = 100;    ///< 应用样式表
constexpr int32_t kPriorityUser = 90;    ///< 用户样式表
constexpr int32_t kPriorityTheme = 80;   ///< 主题样式表
constexpr int32_t kPriorityStandalone = 0;///< 独立样式表（不参与生效链）

/// 生效链层位（与 kPriority* 一一对应；下标即优先级序）。
enum SheetLevel : int32_t {
    kLevelApp = 0,    ///< 应用层（100）
    kLevelUser = 1,   ///< 用户层（90）
    kLevelTheme = 2,  ///< 主题层（80）
    kLevelCount = 3   ///< 层数
};

/// 层位 → 优先级。
int32_t levelPriority(int32_t level);

/// 组合符（简单选择序列之间的关系）。
enum Combinator : uint8_t {
    kCombNone = 0,         ///< 无（最左段）
    kCombDescendant = 1,   ///< 后代（空格；任意深度）
    kCombChild = 2,        ///< 直接子代（'>'）
    kCombNextSibling = 3,  ///< 相邻兄弟（'+'）
    kCombLaterSibling = 4  ///< 通用兄弟（'~'）
};

/// 属性值的期望类别（决定解析期如何解释字面量）。
enum ValueKind : uint8_t {
    kValueColor = 0,  ///< 颜色
    kValueLength = 1, ///< 长度（带单位；内部统一折算为 dp）
    kValueNumber = 2, ///< 无单位数值
    kValueEnum = 3,   ///< 枚举（关键字）
    kValueFont = 4    ///< 字体（族名 + 字号）
};

/// 文本对齐枚举值（`XgStyleValue.enumValue` 的取值域）。
enum TextAlign : int32_t {
    kAlignLeft = 0,     ///< 左对齐
    kAlignCenter = 1,   ///< 居中
    kAlignRight = 2,    ///< 右对齐
    kAlignJustify = 3   ///< 两端对齐
};

/// 变换枚举值（`XgStyleValue.enumValue` 的取值域）。
enum TransformKind : int32_t {
    kTransformNone = 0,      ///< 无变换
    kTransformScale = 1,     ///< 缩放
    kTransformRotate = 2,    ///< 旋转
    kTransformTranslate = 3  ///< 平移
};

/// 主题调色板槽位（主题过渡插值的取值域）。
enum ThemeRole : int32_t {
    kRoleBackground = 0,  ///< 背景色
    kRoleForeground = 1,  ///< 前景色
    kRoleAccent = 2,      ///< 强调色
    kRoleBorder = 3,      ///< 边框色
    kRoleCount = 4        ///< 槽位数
};

/// 简单选择段（一个类型/类/ID/伪类的组合）。
struct StyleSelectorPart {
    uint8_t  combinator;      ///< 与左侧段的关系（part[0] 无意义）
    uint8_t  classCount;      ///< 类名数
    uint16_t reserved;        ///< 填充（保持 8 字节对齐的显式占位）
    uint32_t pseudo;          ///< 伪类位掩码（`XG_STATE_*`）
    char     type[kTypeLen];  ///< 类型名（空串 = 任意类型）
    char     id[kNameLen];    ///< 控件标识（空串 = 不限）
    char     classes[kMaxClasses][kNameLen]; ///< 类名表
};

/// 选择器（简单选择序列 + 组合符 + 特异度）。
struct StyleSelector {
    int32_t                partCount; ///< 段数（<= kMaxParts）
    uint32_t               specId;    ///< 特异度：ID 数
    uint32_t               specClass; ///< 特异度：类数 + 伪类数
    uint32_t               specType;  ///< 特异度：类型数
    StyleSelectorPart*     parts;     ///< 段数组（arena 变长分配）
};

/// 样式声明（一条属性赋值）。
struct StyleDecl {
    XgStylePropId prop;        ///< 属性标识
    XgStyleValue  value;       ///< 字面量值（变量引用时为占位）
    char          varRef[kNameLen]; ///< 非空 ⇒ 值来自主题变量（编译期展开）
    uint8_t       important;   ///< 是否 `!important`
    uint8_t       reserved[3]; ///< 填充
};

/// 样式规则（一条选择器 + 若干声明）。
struct StyleRule {
    uint64_t      hash;        ///< 内容指纹（选择器 + 声明；表内唯一标识）
    uint32_t      order;       ///< 源码顺序（同一表内递增）
    int32_t       declStart;   ///< 声明在表中的起始下标
    int32_t       declCount;   ///< 声明数
    StyleSelector selector;    ///< 选择器
    int32_t       varRefCount; ///< 引用的变量数
    char          varRefs[kMaxVarRefs][kNameLen]; ///< 引用的变量名
};

/// 样式表解析产物（**落在调用方 Arena 内**：公共契约如此，见 Style.h 的
/// `XgStyleSheet_Parse`）。
///
/// ⚠ **它只是"交给调用方看"的那一份**：引擎的权威数据是 `StyleSheetData`
///   （引擎自有副本）⇒ 调用方销毁 Arena 之后，引擎照常工作。
struct ParsedSheet {
    XgArena*    arena;       ///< 归属 Arena（解析产物在其中）
    int32_t     priority;    ///< 来源层优先级
    int32_t     ruleCount;   ///< 规则数
    StyleRule*  rules;       ///< 规则数组（arena）
    int32_t     declCount;   ///< 声明总数
    StyleDecl*  decls;       ///< 声明数组（arena）
    uint64_t    contentHash; ///< 全表指纹
    uint64_t    epoch;       ///< 代次（每次装载递增）
    XgThreadId  affinity;    ///< 亲和线程（创建线程）
    bool        installed;   ///< 是否在生效链中
};

/// 样式表（**引擎自有副本**：解析产物拷进引擎自有内存）。
///
/// ⚠ **为什么必须引擎自有**（生命周期口径）：解析产物若只留在**调用方的 Arena**
///   里，引擎就得一直持有指向那块内存的指针 ⇒ 调用方先销毁 Arena（而样式表
///   句柄仍在用）时，引擎的变量依赖表/重编译路径会**指向已释放内存**
///   （ASan 实测 heap-use-after-free：widenVariableDependencyLocked）。
///   ⇒ 解析产物**拷进引擎自有内存**（下面三个容器），引擎此后**不再触碰调用方的
///   Arena** ⇒ Arena 的生命周期与引擎彻底解耦，"依赖表指向已释放内存"不再可能。
///
/// ⚠ `parts` 是**一次定容**的（拷贝时先数总量再填充）⇒ 其缓冲地址在拷贝后不变
///   ⇒ `StyleRule::selector.parts` 指向它始终有效。
struct StyleSheetData {
    int32_t     priority = 0;      ///< 来源层优先级
    int32_t     ruleCount = 0;     ///< 规则数
    int32_t     declCount = 0;     ///< 声明总数
    uint64_t    contentHash = 0;   ///< 全表指纹
    uint64_t    epoch = 0;         ///< 代次（每次装载递增）
    XgThreadId  affinity = XG_THREAD_INVALID; ///< 亲和线程（创建线程）
    bool        installed = false; ///< 是否在生效链中
    std::vector<StyleRule>         rules;  ///< 规则（引擎自有）
    std::vector<StyleDecl>         decls;  ///< 声明（引擎自有）
    std::vector<StyleSelectorPart> parts;  ///< 全部选择器段（平铺；按偏移索引）
};

/// 命中规则记录（绑定 → 规则的依赖边）。
struct MatchedRule {
    uint64_t hash;     ///< 规则内容指纹
    int32_t  priority; ///< 规则所在来源层
    uint32_t order;    ///< 规则源码顺序
};

/// 样式相关快照（控件层喂入；样式引擎据此匹配选择器）。
struct StyleWidgetInfo {
    int32_t  kind;                       ///< 控件种类（`XgWidgetKind`）
    uint32_t state;                      ///< 交互状态掩码（`XG_STATE_*`）
    XgHandle parent;                     ///< 父控件句柄（0 = 无）
    char     id[kNameLen];               ///< 控件标识（`#id`）
    int32_t  classCount;                 ///< 类名数
    char     classes[kMaxClasses][kNameLen]; ///< 类名表（`.class`）
};

/// 编译产物（扁平属性表 + 依赖边）。
struct CompiledTable {
    XgStyleEntry entries[XG_STYLE_PROP_COUNT] = {}; ///< 属性表（按 prop 升序）
    int32_t      count = 0;                        ///< 条目数
    std::vector<MatchedRule> matched;              ///< 命中规则集（规则级依赖边）
    std::vector<std::string> varUsed;              ///< 生效值引用过的变量名
};

/// 样式绑定（控件 ↔ 编译产物；样式引擎的旁表节点）。
///
/// ⚠ **所有成员都有默认初始化器**：本结构体被 `std::move` 进 `std::deque`，
///   若靠调用点逐个赋值，任何漏掉的成员都会带着**未初始化内存**进容器
///   （`compiled.count` 是垃圾值 ⇒ 属性表被按垃圾长度读取）。
///   ⇒ 默认成员初始化器让**每条构造路径**都安全，而不是靠调用点自觉。
struct StyleBinding {
    XgHandle        widget = XG_HANDLE_NULL; ///< 控件句柄
    bool            live = false;            ///< 是否存活
    StyleWidgetInfo info = {};               ///< 样式相关快照
    int32_t         firstChild = -1;         ///< 首个子绑定下标（-1 = 无）
    int32_t         lastChild = -1;          ///< 末个子绑定下标（-1 = 无）
    int32_t         nextSibling = -1;        ///< 后兄下标（-1 = 无）
    int32_t         prevSibling = -1;        ///< 前兄下标（-1 = 无）
    CompiledTable   compiled = {};           ///< 编译产物
    uint64_t        ruleFingerprint = 0;     ///< 命中规则集指纹
    uint64_t        valueFingerprint = 0;    ///< 属性表值指纹
    bool            dirtyGeom = false;       ///< 几何类失效标记
    bool            dirtyVisual = false;     ///< 外观类失效标记
    uint32_t        stateVersion = 0;        ///< 编译时看到的交互状态版本号（A-048）
    /// 编译产物代次（**该绑定的编译产物每次被替换 ⇒ +1**）。
    ///
    /// ⚠ **它是"编译产物有没有变过"的权威判据**：只有两处会替换产物
    ///   （`XgI_StyleBindWidget` 的首次编译、`recompileBinding` 的重编译），
    ///   两处都 +1 ⇒ **"代次没变" ⇒ 产物逐字段没变** ⇒ 缓存住的值必然仍然有效。
    ///   控件层（面板内容区缓存）据此判定"缓存要不要失效" ⇒ 失效**不可能漏**
    ///   （漏一条路径 = 渲染出过期内容区）。
    uint64_t        tableGeneration = 0;      ///< 编译产物代次
};

/// 主题变量绑定。
struct StyleVar {
    char         name[kNameLen]; ///< 变量名（不含 '@'）
    char         ref[kNameLen];  ///< 非空 ⇒ 值来自另一个变量（编译期展开）
    XgStyleValue value;          ///< 字面量值
    XgLengthUnit unit;           ///< 长度类表达式的单位
    bool         hasValue;       ///< 是否已有字面量值
};

/// 主题对象（L7 侧主题定义）。
struct StyleTheme {
    bool         live;             ///< 是否存活
    uint8_t      gen;              ///< 世代号（1..255）
    XgThemeMode  mode;             ///< 当前模式
    XgThemeMode  platformMode;     ///< 平台解释出的模式
    bool         explicitMode;     ///< 应用是否显式设过 LIGHT/DARK
    uint64_t     generation;       ///< L7 主题代次（每次变更递增）
    uint64_t     platformGeneration;///< 采用的平台主题代次
    int32_t      varCount;         ///< 变量数
    StyleVar     vars[kMaxVars];   ///< 变量表
    XgStyleSheet sheet;            ///< 绑定的主题样式表（0 = 未绑定）
    XgThreadId   affinity;         ///< 亲和线程（创建线程）
    XgThemeMode  fromMode;         ///< 过渡起点模式
    float        transition;       ///< 过渡进度（0..1）
};

/// 样式表槽位（句柄注册表）。
struct SheetSlot {
    bool            live = false;  ///< 是否存活
    uint8_t         gen = 0;       ///< 世代号
    StyleSheetData  data;          ///< 解析产物（**引擎自有**；随槽位释放）
};

/// 限额快照（可下调；不得上调超过硬上限）。
struct StyleLimits {
    int32_t depth;  ///< 深度限额
    int32_t nodes;  ///< 节点数限额
    int32_t bytes;  ///< 字节限额
    int32_t millis; ///< 时长限额
};

/// 样式引擎（进程级单例；函数内静态 ⇒ 无文件作用域可变状态）。
struct StyleEngine {
    std::mutex                          mutex;      ///< 保护全部字段
    std::deque<SheetSlot>               sheets;     ///< 样式表句柄注册表（deque：槽位地址稳定）
    std::vector<uint32_t>               sheetFree;  ///< 样式表空闲槽位栈
    std::deque<StyleBinding>            bindings;   ///< 控件绑定旁表（deque：元素地址稳定）
    std::unordered_map<XgHandle, int32_t> bindingIndex; ///< 句柄 → 绑定下标
    std::vector<int32_t>                 bindingFree;///< 已解绑的空槽位（**回收池**：解绑回池、绑定复用）
    std::vector<StyleTheme>             themes;     ///< 主题句柄注册表
    std::vector<uint32_t>               themeFree;  ///< 主题空闲槽位栈
    XgStyleSheet                        installed[kLevelCount]; ///< 生效链各层
    XgTheme                             activeTheme;///< 变量来源主题（0 = 无）
    float                               deviceScale;///< px → dp 的折算比例
    float                               fontScale;  ///< sp → dp 的折算比例
    XgStyleStats                        stats;      ///< 统计计数
    StyleLimits                         limits;     ///< 生效限额
    int32_t                             lastErrorOffset; ///< 最近一次解析失败偏移
    const char*                         lastErrorReason;///< 最近一次解析失败原因
    int64_t                             unresolvedVarCount; ///< 未解析变量计数
    CompiledTable                       scratch;     ///< 独立编译的暂存产物
    uint64_t                            epoch;     ///< 样式表代次（每次装载递增）
    /// 样式**编译入口**调用次数（`XgStyleSheet_Compile` 被调用的次数）。
    ///
    /// ⚠ **为什么单独计数**（与 `stats.lookupCount` 分开）：`lookupCount` 把
    ///   "编译入口调用"与"属性表命中"混在一起 ⇒ 无法回答"一次绘制里做了几次
    ///   样式编译"这个**绘制期成本**问题。本计数器只数编译入口 ⇒ 它是
    ///   "绘制期样式编译次数"的**确定性证据**（同一场景同构型下可比）。
    /// ⚠ 原子计数：读取**不需要**持引擎锁（诊断读不应扰动被测路径）。
    std::atomic<int64_t>                 compileCalls{0};
};

/// 取进程级样式引擎（函数内静态；避免文件作用域可变状态）。
StyleEngine& engine();

/**
 * @brief 解析十六进制颜色字面量（`#RGB` / `#RGBA` / `#RRGGBB` / `#RRGGBBAA`）。
 * @param[in]  text 文本（以 '#' 开头；不必 NUL 结尾）。
 * @param[in]  bytes 文本字节数。
 * @param[out] out   颜色（直通 alpha；失败时不写）。
 * @return true 表示解析成功。
 * @note 样式表与主题变量共用同一套十六进制解析（避免两处实现漂移）。
 */
bool parseHexColor(const char* text, int32_t bytes, XgStyleColor* out);

/**
 * @brief 复制文本到定长缓冲（超长截断并保证 NUL 结尾）。
 * @param[out] dst 目标缓冲。
 * @param[in]  cap 目标缓冲容量（含结尾 NUL）。
 * @param[in]  src 源文本。
 */
void copyText(char* dst, int32_t cap, const char* src);

/**
 * @brief 文本比较（**忽略大小写**；用于类型名与关键字）。
 * @param[in] a 文本甲。
 * @param[in] b 文本乙。
 * @return true 表示相等。
 */
bool equalText(const char* a, const char* b);

/**
 * @brief 文本比较（**区分大小写**；用于标识符与类名）。
 * @param[in] a 文本甲。
 * @param[in] b 文本乙。
 * @return true 表示相等。
 */
bool equalTextExact(const char* a, const char* b);

/* ── 内部接口（L7 私有；非公共 ABI） ─────────────────────────────────────────── */

/**
 * @brief 绑定/更新控件的样式快照（旁表登记）。
 * @param[in] widget 控件句柄。
 * @param[in] info   样式相关快照（kind/state/id/class/parent）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_OOM 内存不足。
 * @note 首次绑定即编译属性表；重复绑定视为"快照变更"，会重编译并比对差异。
 */
XgStatus XgI_StyleBindWidget(XgHandle widget, const StyleWidgetInfo* info);

/**
 * @brief 解除控件的样式绑定（控件销毁时调用）。
 * @param[in] widget 控件句柄。
 * @return XG_OK 成功（幂等）；XG_BAD_PARAM 句柄为空。
 */
XgStatus XgI_StyleUnbindWidget(XgHandle widget);

/**
 * @brief 查询控件的样式失效标记。
 * @param[in]  widget 控件句柄。
 * @param[out] flags  失效标记位（1 = 几何类，2 = 外观类）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_NOT_FOUND 控件未绑定。
 * @note **本查询会先校交互状态版本**（A-048）：宿主轮询本接口来决定要不要重绘
 *       ⇒ 若"状态变了但产物还没作废"，本接口必须把它变成"已作废"（否则宿主
 *       看到"干净"就不重绘 ⇒ 状态变化永远不会被观测到 ⇒ 样式对 :hover 仍是死的）。
 *       故本接口**不是纯查询**：它可能触发一次重编译（样式锁 → 交互锁，只读）。
 */
XgStatus XgI_StyleAskDirty(XgHandle widget, uint32_t* flags);

/**
 * @brief 取样式**编译入口**调用次数（`XgStyleSheet_Compile` 被调用的次数）。[INTERNAL]
 * @return 累计调用次数。
 * @note **诊断用计数器**（非 ABI）：它是"绘制期样式编译次数"的确定性度量——
 *       同一个场景里，一次绘制的编译次数 = 两次读数之差 ⇒ 不受机器负载影响
 *       （与"计时"互补：计时受共享机器噪声影响，计数器不受）。
 * @note 纯读（原子读；不取引擎锁 ⇒ 不扰动被测路径）。
 */
int64_t XgI_StyleAskCompileCalls(void);

/**
 * @brief 取控件样式产物的**代次**（"产物有没有变过"的权威判据）。[INTERNAL]
 * @param[in]  widget     控件句柄。
 * @param[out] generation 产物代次（未绑定 ⇒ 0）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法。
 * @note **这是缓存命中路径的专用入口**：它**不拷贝任何属性值**（只回一个
 *       uint64）⇒ 命中路径的代价 = 一次加锁 + 一次绑定表查找 + 一次交互状态
 *       版本校准。旧路径每查一个属性都要走一遍"生效链查询 + 编译 + 取值"
 *       （5 次引擎锁 + 1 次交互锁）⇒ 本入口是"每帧查表"成本的主体。
 * @note 先校交互状态版本再读代次（A-048）：版本变了 ⇒ 产物作废 ⇒ 重编译
 *       ⇒ 本次返回的代次就是**新鲜**的。
 */
XgStatus XgI_StyleAskGeneration(XgHandle widget, uint64_t* generation);

/**
 * @brief 批量取控件的**生效样式属性值** + 编译产物代次（一次加锁）。[INTERNAL]
 * @param[in]  widget     控件句柄。
 * @param[in]  props      属性标识序列（长度 = count）。
 * @param[in]  count      属性个数（>= 0）。
 * @param[out] values     属性值序列（未命中的位置写零值）。
 * @param[out] present    命中标记序列（true = 该属性在生效属性表里有值）。
 * @param[out] generation 该绑定的编译产物代次（未绑定 ⇒ 0）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法。
 * @note **语义与逐个 `XgStyleSheet_Compile` + `XgStyleTable_Get` 完全一致**：
 *       ① 生效链上**没有任何**样式表装载 ⇒ 一律 `present=false`（调用方回落
 *       kind 默认值）；② 控件未在样式引擎登记 ⇒ 同上；③ 否则取该绑定**编译后**
 *       的扁平属性表里的值。
 * @note **一次加锁**（旧路径要走"生效链查询 + 编译 + 取值"共 3~5 次引擎锁）：
 *       这是"绘制期样式查表"成本的主体，去掉它就等于去掉每帧的样式编译。
 * @note **先校交互状态版本再读产物**（A-048）：版本变了 ⇒ 产物作废 ⇒ 重编译
 *       ⇒ 本次返回的就是**新鲜**的值与代次。
 * @note `generation` 是"产物有没有变过"的权威判据（见 `StyleBinding::
 *       tableGeneration`）⇒ 控件层可据此缓存解析结果而不必每帧重编译。
 */
XgStatus XgI_StyleAskProps(XgHandle widget, const XgStylePropId* props, int32_t count,
                            XgStyleValue* values, bool* present, uint64_t* generation);

/**
 * @brief 取控件**编译后的样式属性表**（借用视图；一次加锁）。[INTERNAL]
 * @param[in]  widget 控件句柄。
 * @param[out] out   属性表视图（失败时**不写**）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法。
 * @note **这是"绘制期拿样式表"的唯一入口**（缺口 D-09）：`XgPaintCtx.style` 承诺
 *       "本控件编译后的样式属性表（借用视图）"，而实现曾恒传 NULL ⇒ 宿主在绘制
 *       回调里根本查不到本控件的样式。
 * @note **借用视图的寿命**（宿主必须知道，否则会读到悬空数据）：
 *       ① `out->entries` 指向样式引擎**自有存储**里的编译产物（`StyleBinding::
 *          compiled.entries`）⇒ 控件解绑或控件销毁后即失效；
 *       ② **样式变更会就地替换产物内容**（`recompileBinding` / `XgI_StyleBindWidget`
 *          是唯二替换点）⇒ 下一次样式变更即失效；
 *       ③ ⇒ 宿主**只能在本次绘制回调内**使用它，**不得跨帧持有**。
 * @note **"没有样式表"的口径**：控件未在样式引擎登记，或生效链上**一张**样式表
 *       都没装载 ⇒ `out->count = 0` 且 `out->entries = nullptr`（调用方据此判定
 *       "无表"）；已装载但没有规则命中 ⇒ `count = 0` 而 `entries != nullptr`
 *       （有表、但表是空的）。
 * @note 与 `XgStyleSheet_Compile` 同口径：**逐字段写**，不做整结构体赋值
 *       （公共结构体日后追加字段时整赋值会按库侧 sizeof 写满调用方缓冲区）。
 * @see XgI_StyleAskProps()
 */
XgStatus XgI_StyleAskTable(XgHandle widget, XgStyleTable* out);

/**
 * @brief 清除控件的样式失效标记（宿主消费后调用）。
 * @param[in] widget 控件句柄。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_NOT_FOUND 控件未绑定。
 */
XgStatus XgI_StyleClearDirty(XgHandle widget);

/**
 * @brief 取当前生效链的样式表（按优先级从高到低）。
 * @param[in]  index  层位下标（0 = 应用层）。
 * @param[out] out   该层的样式表句柄（0 = 该层为空）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法。
 */
XgStatus XgI_StyleChainSheet(int32_t index, XgStyleSheet* out);

/**
 * @brief 设置长度折算比例（px/sp → dp）。
 * @param[in] deviceScale 设备像素比（<= 0 视为 1）。
 * @param[in] fontScale   字体缩放比（<= 0 视为 1）。
 */
void XgI_StyleSetScale(float deviceScale, float fontScale);

/**
 * @brief 取生效限额。
 * @param[out] depth  深度限额（可空）。
 * @param[out] nodes  节点数限额（可空）。
 * @param[out] bytes  字节限额（可空）。
 * @param[out] millis 时长限额（可空）。
 */
void XgI_StyleAskLimits(int32_t* depth, int32_t* nodes, int32_t* bytes, int32_t* millis);

/**
 * @brief 设置生效限额（只允许下调；测试与宿主收紧策略用）。
 * @param[in] depth  深度限额（<= 0 忽略）。
 * @param[in] nodes  节点数限额（<= 0 忽略）。
 * @param[in] bytes  字节限额（<= 0 忽略）。
 * @param[in] millis 时长限额（<= 0 忽略；0 表示禁止解析）。
 */
void XgI_StyleSetLimits(int32_t depth, int32_t nodes, int32_t bytes, int32_t millis);

/**
 * @brief 取最近一次解析失败的位置与原因。
 * @param[out] offset 字节偏移（可空）。
 * @param[out] reason 失败原因（可空；字面量，调用方禁止释放）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_NOT_FOUND 从未失败。
 */
XgStatus XgI_StyleLastError(int32_t* offset, const char** reason);

/**
 * @brief 颜色线性插值（主题过渡用）。
 * @param[in]  a   起点颜色（直通 alpha）。
 * @param[in]  b   终点颜色（直通 alpha）。
 * @param[in]  t   插值参数（钳位到 [0,1]）。
 * @param[out] out 插值结果（直通 alpha）。
 */
void XgI_StyleLerpColor(const XgStyleColor* a, const XgStyleColor* b, float t,
                         XgStyleColor* out);

/**
 * @brief 复位样式引擎（清空生效链、旁表与统计；仅供测试）。
 */
void XgI_StyleReset(void);

/**
 * @brief 把样式表安装到生效链的指定层（替换旧表 ⇒ 触发增量失效）。[锁内变体]
 * @param[in] eng   引擎引用（调用方必须已持有引擎锁）。
 * @param[in] sheet 样式表句柄。
 * @param[in] level 层位（`SheetLevel`）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgI_StyleInstallSheetLocked(StyleEngine& eng, XgStyleSheet sheet, int32_t level);

/**
 * @brief 卸载生效链某层的样式表（触发增量失效）。[锁内变体]
 * @param[in] eng   引擎引用（调用方必须已持有引擎锁）。
 * @param[in] level 层位（`SheetLevel`）。
 * @return XG_OK 成功；XG_BAD_PARAM 层位非法。
 */
XgStatus XgI_StyleUninstallSheetLocked(StyleEngine& eng, int32_t level);

/**
 * @brief 主题变量改值后的增量失效（只重编译引用了该变量的控件）。[锁内变体]
 * @param[in] eng  引擎引用（调用方必须已持有引擎锁）。
 * @param[in] name 变量名（不含 '@'）。
 * @return XG_OK 成功；XG_BAD_PARAM 名字为空。
 */
XgStatus XgI_StyleInvalidateVariableLocked(StyleEngine& eng, const char* name);

/**
 * @brief 主题模式/代次变化后的增量失效（只重编译受主题影响的控件）。[锁内变体]
 * @param[in] eng   引擎引用（调用方必须已持有引擎锁）。
 * @param[in] theme 主题句柄。
 * @return XG_OK 成功；XG_BAD_PARAM 句柄非法；XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgI_StyleInvalidateThemeLocked(StyleEngine& eng, XgTheme theme);

/**
 * @brief 设定变量来源主题（主题绑定样式表时调用）。[锁内变体]
 * @param[in] eng   引擎引用（调用方必须已持有引擎锁）。
 * @param[in] theme 主题句柄（0 = 解除）。
 */
void XgI_StyleSetActiveThemeLocked(StyleEngine& eng, XgTheme theme);

/**
 * @brief 解析主题变量引用（`@name` → 具体值）。[锁内变体]
 * @param[in]  eng   引擎引用（调用方必须已持有引擎锁）。
 * @param[in]  theme 主题句柄（0 = 无主题 ⇒ 必然失败）。
 * @param[in]  name  变量名（不含 '@'）。
 * @param[out] out   变量值（失败时不写）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_NOT_FOUND 变量未绑定。
 * @note 变量引用链在编译期展开（09 篇 §5.6）；引用环以 XG_RANGE 拒绝。
 */
XgStatus XgI_ThemeResolveVarLocked(StyleEngine& eng, XgTheme theme, const char* name,
                                    XgStyleValue* out);

/**
 * @brief 取 L7 主题代次（模式/变量每次变更递增）。
 * @param[in] theme 主题句柄。
 * @return 主题代次；句柄非法时返回 0。
 */
uint64_t XgI_ThemeGeneration(XgTheme theme);

/**
 * @brief 设置主题过渡进度（0 = 起点模式，1 = 目标模式）。
 * @param[in] theme 主题句柄。
 * @param[in] t     过渡进度（钳位到 [0,1]）。
 * @return XG_OK 成功；XG_BAD_PARAM 句柄非法；XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgI_ThemeSetTransition(XgTheme theme, float t);

/**
 * @brief 取主题调色板的生效颜色（过渡插值后的结果）。
 * @param[in]  theme 主题句柄。
 * @param[in]  role  调色板槽位（`ThemeRole`）。
 * @param[out] out   颜色（失败时不写）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgI_ThemeAskColor(XgTheme theme, int32_t role, XgStyleColor* out);

} // namespace xgui_style

#endif /* XGUI_WIDGET_INTERNAL_STYLEENGINE_H */
