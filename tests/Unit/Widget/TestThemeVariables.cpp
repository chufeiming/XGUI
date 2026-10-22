/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestThemeVariables.cpp
 *  模块:   tests（单元测试） / widget（主题变量）
 *  职责:   主题变量的覆盖式设置与删除（§5.6 的"变量改值"入口）的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **核心断言是"编译产物确实变了"，不是"调用没报错"**：改值这件事要同时在
 *      三个层面被看见，缺一层就可能只停在接口层——
 *      ① **值层面**：`AskVariable` 回读到的是新值；
 *      ② **产物层面**：绑定缓存的属性表里的值变了（`XgStyleSheet_Compile` 对已
 *         装载的表返回的就是绑定缓存的编译产物）；
 *      ③ **增量层面**：重编译计数恰好 +1（只重编译引用者），且引用者被标脏、
 *         未引用者保持干净。
 *
 *      **负例为何非空转**：每个负例都断言**具体的错误码**，并配**同入口同形状的
 *      正例**（同样的参数形状、只把非法值换成合法值 ⇒ 必须成功）。若把实现改成
 *      "恒返回 XG_OK"，`BadParametersRejected` 会因期望 XG_BAD_PARAM 而红、
 *      `UnsetRemovesVariable` 会因期望 XG_NOT_FOUND 而红 ⇒ 负例不是空转。
 *
 *      **删除语义分两种**（按实现写清）：普通变量名（"brand"）删除后回读是
 *      XG_NOT_FOUND（该变量不再绑定）；内置调色板变量名（"accent"）删除后回读
 *      的是**内置默认值**（内置变量恒有值 ⇒ 这就是"回落到内置默认值"）。
 *      **确定性**：同一串变量操作跑两遍 ⇒ 状态码与回读值逐位相同。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、widget/internal/styleengine（白盒私有头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（跨线程负例用 std::thread 造一次越界访问）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（主题变量的覆盖式设置与删除）
 *      2026-10-23  rev2  **主题「模式」⇒ 编译产物**（D-20）：新增四条用例钉住
 *                      "切模式 ⇒ 产物逐分量变化"、"显式绑定优先于模式"、"装表顺序
 *                      不再影响产物"、"主题层换表后旧规则不再残留"。
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/StyleEngine.h"

#include <string.h>

#include <thread>

namespace {

/* 样式引擎的内部接口在 xgui_style 命名空间里（层内私有契约） */
using namespace xgui_style;

/* ── 测试夹具 ─────────────────────────────────────────────────────────────── */

/**
 * 假控件句柄的分区号（与 L7 控件分区 1、TestStyle.cpp 的 30 区都错开 ⇒
 * 两个测试文件的假句柄不会互相撞车）。
 */
constexpr uint32_t kFakePartition = 31u;

/// 假控件句柄的槽位分配器（本文件私有计数）。
uint32_t nextFakeSlot() {
    static uint32_t slot = 0;
    slot += 1u;
    return slot;
}

/// 复制文本到定长缓冲。
void setText(char* dst, int32_t cap, const char* src) {
    memset(dst, 0, static_cast<size_t>(cap));
    if (src == nullptr) {
        return;
    }
    const size_t len = strlen(src);
    const size_t copy = (len < static_cast<size_t>(cap) - 1u) ? len
                                                            : static_cast<size_t>(cap) - 1u;
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

/// 构造样式快照并登记到样式引擎（返回控件句柄）。
XgHandle bindWidget(XgHandle parent, XgWidgetKind kind, const char* id, uint32_t state) {
    StyleWidgetInfo info;
    memset(&info, 0, sizeof(info));
    info.kind = static_cast<int32_t>(kind);
    info.state = state;
    info.parent = parent;
    setText(info.id, kNameLen, id);
    const XgHandle handle = XgHandle_Make(nextFakeSlot(), 1u, kFakePartition);
    XgI_StyleBindWidget(handle, &info);
    return handle;
}

/// 复位样式引擎（清空主题、样式表与绑定旁表；仅供测试）。
void resetEngine() {
    XgI_StyleReset();
}

/// 取控件的失效标记（1 = 几何类，2 = 外观类）。
uint32_t dirtyOf(XgHandle widget) {
    uint32_t flags = 0u;
    XgI_StyleAskDirty(widget, &flags);
    return flags;
}

/// 取编译产物里某属性的值（不存在时返回 false）。
bool tableValue(XgStyleTable table, XgStylePropId prop, XgStyleValue* out) {
    return XgStyleTable_Get(&table, prop, out) == XG_OK;
}

/// 取累计重编译次数（增量失效的直接度量）。
int64_t recompileCount() {
    XgStyleStats stats;
    if (XgStyle_AskStats(&stats) != XG_OK) {
        return -1;
    }
    return stats.recompileCount;
}

/// 一串变量操作的结果快照（确定性对拍用；结构内字段逐个比对，不用 memcmp 整块）。
struct VarRun {
    XgStatus createStatus = XG_OK;
    XgStatus setStatus = XG_OK;
    XgStatus overwriteStatus = XG_OK;
    XgStatus askStatus = XG_OK;
    XgStatus unsetStatus = XG_OK;
    XgStatus unsetAgainStatus = XG_OK;
    XgStyleValue value = {};
};

/// 跑一串固定的变量操作（确定性对拍用）。
VarRun runVariableSequence() {
    resetEngine();
    VarRun run;
    XgTheme theme = XG_HANDLE_NULL;
    run.createStatus = XgTheme_Create(&theme);
    run.setStatus = XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP);
    run.overwriteStatus = XgTheme_SetVariableOverwrite(theme, "brand", "#654321", XG_UNIT_DP);
    run.askStatus = XgTheme_AskVariable(theme, "brand", &run.value);
    run.unsetStatus = XgTheme_UnsetVariable(theme, "brand");
    run.unsetAgainStatus = XgTheme_UnsetVariable(theme, "brand");
    return run;
}

/* ── 用例：覆盖式设置 ─────────────────────────────────────────────────────── */

XG_TEST(ThemeVar, OverwriteReplacesExistingValue) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    /* 基线：普通设置建立绑定 */
    CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);
    XgStyleValue value;
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_OK);
    CHECK_EQ(value.type, XG_STYLE_VALUE_COLOR);
    CHECK_NEAR(value.color.r, 0.070588, 0.0005);
    CHECK_NEAR(value.color.g, 0.203922, 0.0005);
    CHECK_NEAR(value.color.b, 0.337255, 0.0005);

    /* 覆盖：同名**不**报已存在，且值确实变了 */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#654321", XG_UNIT_DP), XG_OK);
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_OK);
    CHECK_EQ(value.type, XG_STYLE_VALUE_COLOR);
    CHECK_NEAR(value.color.r, 0.396078, 0.0005);
    CHECK_NEAR(value.color.g, 0.262745, 0.0005);
    CHECK_NEAR(value.color.b, 0.129412, 0.0005);

    /* 同形正例：普通设置同名仍报"已存在"（两种契约并存，不静默改写既有绑定） */
    CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#abcdef", XG_UNIT_DP), XG_ALREADY_EXISTS);
    /* 被拒绝的写入不得改动已绑定的值 */
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_OK);
    CHECK_NEAR(value.color.r, 0.396078, 0.0005);
    CHECK_NEAR(value.color.b, 0.129412, 0.0005);
}

XG_TEST(ThemeVar, OverwriteCreatesMissingVariable) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    /* 前置：变量此前确实不存在 */
    XgStyleValue value;
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_NOT_FOUND);

    /* 覆盖一个不存在的变量 ⇒ 新建成功 */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#00ff00", XG_UNIT_DP), XG_OK);
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_OK);
    CHECK_EQ(value.type, XG_STYLE_VALUE_COLOR);
    CHECK_NEAR(value.color.g, 1.0, 0.001);

    /* 同形正例：普通设置也能新建同一个变量（两者对"不存在"的语义一致） */
    CHECK_EQ(XgTheme_SetVariable(theme, "other", "#0000ff", XG_UNIT_DP), XG_OK);
    CHECK_EQ(XgTheme_AskVariable(theme, "other", &value), XG_OK);
    CHECK_NEAR(value.color.b, 1.0, 0.001);
}

/* ── 用例：删除 ───────────────────────────────────────────────────────────── */

XG_TEST(ThemeVar, UnsetRemovesVariable) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);

    /* 删除已存在的变量 ⇒ 成功 */
    CHECK_EQ(XgTheme_UnsetVariable(theme, "brand"), XG_OK);

    /* 删除后回读：该变量不再绑定 ⇒ XG_NOT_FOUND（响亮的"已删除"语义） */
    XgStyleValue value;
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_NOT_FOUND);

    /* 重复删除 ⇒ 响亮失败（不是静默成功） */
    CHECK_EQ(XgTheme_UnsetVariable(theme, "brand"), XG_NOT_FOUND);
    /* 删除从不存在的变量 ⇒ 响亮失败 */
    CHECK_EQ(XgTheme_UnsetVariable(theme, "never"), XG_NOT_FOUND);

    /* 失败的删除不得牵连别的变量 */
    CHECK_EQ(XgTheme_SetVariable(theme, "other", "#ffffff", XG_UNIT_DP), XG_OK);
    CHECK_EQ(XgTheme_UnsetVariable(theme, "never"), XG_NOT_FOUND);
    CHECK_EQ(XgTheme_AskVariable(theme, "other", &value), XG_OK);
    CHECK_NEAR(value.color.r, 1.0, 0.001);
}

XG_TEST(ThemeVar, UnsetBuiltInFallsBackToBuiltinDefault) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_LIGHT), XG_OK);

    /* 覆盖内置调色板变量 accent */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "accent", "#010203", XG_UNIT_DP), XG_OK);
    XgStyleValue value;
    CHECK_EQ(XgTheme_AskVariable(theme, "accent", &value), XG_OK);
    CHECK_NEAR(value.color.r, 0.003922, 0.0005);

    /* 删除内置变量 ⇒ 回落到**内置默认值**（不是"未定义"） */
    CHECK_EQ(XgTheme_UnsetVariable(theme, "accent"), XG_OK);
    CHECK_EQ(XgTheme_AskVariable(theme, "accent", &value), XG_OK);
    CHECK_EQ(value.type, XG_STYLE_VALUE_COLOR);
    /* 亮色主题的 accent = rgb(0.208, 0.518, 0.894) */
    CHECK_NEAR(value.color.r, 0.208, 0.002);
    CHECK_NEAR(value.color.g, 0.518, 0.002);
    CHECK_NEAR(value.color.b, 0.894, 0.002);
}

/* ── 用例：引用它的规则被重编译 ───────────────────────────────────────────── */

XG_TEST(ThemeVar, OverwriteTriggersRecompileOfReferencingRules) {
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);

    const char* text = "Button { color: @brand; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);

    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, 0u);
    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, 0u);

    /* 基线：编译产物里的值就是变量当时的值 */
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 0.070588, 0.0005);

    XgI_StyleClearDirty(button);
    XgI_StyleClearDirty(label);
    const int64_t before = recompileCount();

    /* 覆盖变量 */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#654321", XG_UNIT_DP), XG_OK);

    /* ① 产物层面：绑定缓存的属性表里的值确实变了 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 0.396078, 0.0005);
    CHECK_NEAR(value.color.b, 0.129412, 0.0005);

    /* ② 增量层面：恰好重编译了 1 个绑定（引用者），而不是全部控件 */
    CHECK_EQ(recompileCount() - before, 1);

    /* ③ 标记层面：引用者被标脏（外观类）；未引用者保持干净 */
    CHECK_EQ(dirtyOf(button), 2u);
    CHECK_EQ(dirtyOf(label), 0u);

    resetEngine();
    XgArena_Destroy(arena);
}

XG_TEST(ThemeVar, UnsetTriggersRecompileAndFallsBackToBuiltinDefault) {
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_LIGHT), XG_OK);
    CHECK_EQ(XgTheme_SetVariable(theme, "accent", "#010203", XG_UNIT_DP), XG_OK);

    const char* text = "Button { color: @accent; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);

    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, 0u);
    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, 0u);

    /* 基线：产物里的值是用户的覆盖值 */
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 0.003922, 0.0005);

    XgI_StyleClearDirty(button);
    XgI_StyleClearDirty(label);
    const int64_t before = recompileCount();

    /* 删除变量 ⇒ 引用它的规则必须重编译，并回落到内置默认值 */
    CHECK_EQ(XgTheme_UnsetVariable(theme, "accent"), XG_OK);

    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 0.208, 0.002);
    CHECK_NEAR(value.color.g, 0.518, 0.002);
    CHECK_NEAR(value.color.b, 0.894, 0.002);

    CHECK_EQ(recompileCount() - before, 1);
    CHECK_EQ(dirtyOf(button), 2u);
    CHECK_EQ(dirtyOf(label), 0u);

    resetEngine();
    XgArena_Destroy(arena);
}

XG_TEST(ThemeVar, VariableCreatedAfterRuleAppliesToRule) {
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    /* 规则先存在，变量后创建 */
    const char* text = "Button { color: @brand; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, 0u);

    /* 变量尚未绑定 ⇒ 该声明不产出属性（未定义，不是错值） */
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));

    /* 变量出现 ⇒ 引用它的规则必须重编译并生效（规则级依赖 ⇒ 不停在"未定义"） */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#00ff00", XG_UNIT_DP), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.g, 1.0, 0.001);
    CHECK_EQ(dirtyOf(button), 2u);

    resetEngine();
    XgArena_Destroy(arena);
}

XG_TEST(ThemeVar, RecreateAfterUnsetRestoresRule) {
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);

    const char* text = "Button { color: @brand; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, 0u);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));

    /* 删除 ⇒ 规则回落（该声明不再产出属性） */
    CHECK_EQ(XgTheme_UnsetVariable(theme, "brand"), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));

    /* 重建 ⇒ 规则必须重新生效（"删除后再改设置"是常见流程） */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#00ff00", XG_UNIT_DP), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.g, 1.0, 0.001);

    resetEngine();
    XgArena_Destroy(arena);
}

/* ── 用例：错误路径 ───────────────────────────────────────────────────────── */

XG_TEST(ThemeVar, BadParametersRejected) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    /* 覆盖入口：空名 / 空表达式 / '@' 前缀 / 非法单位 / 空主题 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "", "#123456", XG_UNIT_DP), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, nullptr, "#123456", XG_UNIT_DP), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "", XG_UNIT_DP), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", nullptr, XG_UNIT_DP), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "@brand", "#123456", XG_UNIT_DP), XG_BAD_PARAM);
    /* 3 = 枚举取值域内但非合法单位（0/1/2 才是合法单位） */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#123456", static_cast<XgLengthUnit>(3)),
             XG_BAD_PARAM);
    CHECK_EQ(XgTheme_SetVariableOverwrite(XG_HANDLE_NULL, "brand", "#123456", XG_UNIT_DP),
             XG_BAD_PARAM);

    /* 删除入口：空名 / '@' 前缀 / 空主题 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgTheme_UnsetVariable(theme, ""), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_UnsetVariable(theme, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_UnsetVariable(theme, "@brand"), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_UnsetVariable(XG_HANDLE_NULL, "brand"), XG_BAD_PARAM);

    /* 同形正例：同样的形状、只把非法值换成合法值 ⇒ 必须成功 */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);
    XgStyleValue value;
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_OK);
    CHECK_EQ(XgTheme_UnsetVariable(theme, "brand"), XG_OK);
}

XG_TEST(ThemeVar, StaleHandleRejected) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    /* 复位引擎 ⇒ 主题槽位被回收 ⇒ 句柄悬空 */
    resetEngine();
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#123456", XG_UNIT_DP), XG_STALE_HANDLE);
    CHECK_EQ(XgTheme_UnsetVariable(theme, "brand"), XG_STALE_HANDLE);

    /* 不是主题句柄 ⇒ 参数非法（不是悬空） */
    const XgHandle foreign = XgHandle_Make(1u, 1u, kFakePartition);
    CHECK_EQ(XgTheme_SetVariableOverwrite(foreign, "brand", "#123456", XG_UNIT_DP), XG_BAD_PARAM);
    CHECK_EQ(XgTheme_UnsetVariable(foreign, "brand"), XG_BAD_PARAM);
}

XG_TEST(ThemeVar, CrossThreadAccessRejected) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    XgStatus setStatus = XG_OK;
    XgStatus unsetStatus = XG_OK;
    std::thread worker([theme, &setStatus, &unsetStatus]() {
        setStatus = XgTheme_SetVariableOverwrite(theme, "brand", "#123456", XG_UNIT_DP);
        unsetStatus = XgTheme_UnsetVariable(theme, "brand");
    });
    worker.join();
    /* 跨线程访问必须被判定为错误，而不是数据竞争 */
    CHECK_EQ(setStatus, XG_WRONG_THREAD);
    CHECK_EQ(unsetStatus, XG_WRONG_THREAD);

    /* 同形正例：本线程仍可访问（亲和未被破坏） */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);
    XgStyleValue value;
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_OK);
}

/* ── 用例：确定性 ─────────────────────────────────────────────────────────── */

XG_TEST(ThemeVar, DeterministicRepeatedOperations) {
    const VarRun first = runVariableSequence();
    const VarRun second = runVariableSequence();

    CHECK_EQ(first.createStatus, second.createStatus);
    CHECK_EQ(first.setStatus, second.setStatus);
    CHECK_EQ(first.overwriteStatus, second.overwriteStatus);
    CHECK_EQ(first.askStatus, second.askStatus);
    CHECK_EQ(first.unsetStatus, second.unsetStatus);
    CHECK_EQ(first.unsetAgainStatus, second.unsetAgainStatus);
    /* 回读值逐位相同 */
    CHECK(memcmp(&first.value, &second.value, sizeof(XgStyleValue)) == 0);
    /* 且这串操作本身是"有内容"的（防"什么都没发生"的假绿） */
    CHECK_EQ(first.setStatus, XG_OK);
    CHECK_EQ(first.overwriteStatus, XG_OK);
    CHECK_EQ(first.askStatus, XG_OK);
    CHECK_EQ(first.unsetStatus, XG_OK);
    CHECK_EQ(first.unsetAgainStatus, XG_NOT_FOUND);
    CHECK_NEAR(first.value.color.r, 0.396078, 0.0005);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 主题「模式」⇒ 编译产物（D-20）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ThemeVar, ModeSwitchChangesUnboundPaletteRoleInCompiledProduct) {
    /* 公共契约（`include/XGUI/Widget/Theme.h`）："切换模式会触发主题包重载、变量
     * 重绑定与样式增量重编译" ⇒ **切模式后编译产物必须变**。此前实现把过渡进度
     * 置 0，而公共面**没有**推进过渡的口 ⇒ 生效色滞后一个模式 ⇒ 产物逐分量不变
     * （违反冻结契约 ⇒ 实现缺口）。 */
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_LIGHT), XG_OK);

    const char* text = "Label { background: @background; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);

    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, 0u);
    XgStyleTable table;
    XgStyleValue light;
    CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &light));
    /* 亮色调色板的 background = #ffffff（src/Widget/Theme.cpp:83） */
    CHECK_NEAR(light.color.r, 1.0, 1e-3);
    CHECK_NEAR(light.color.g, 1.0, 1e-3);
    CHECK_NEAR(light.color.b, 1.0, 1e-3);
    CHECK_NEAR(light.color.a, 1.0, 1e-3);

    /* 切暗色 ⇒ **未被显式绑定**的角色变量 ⇒ 产物逐分量变化 */
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_DARK), XG_OK);
    XgStyleValue dark;
    CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &dark));
    /* 暗色调色板的 background = rgb(0.118, 0.118, 0.118) */
    CHECK_NEAR(dark.color.r, 0.118, 1e-3);
    CHECK_NEAR(dark.color.g, 0.118, 1e-3);
    CHECK_NEAR(dark.color.b, 0.118, 1e-3);
    CHECK_NEAR(dark.color.a, 1.0, 1e-3);
    /* 逐分量确实变了（不是"碰巧还是同一个数"） */
    CHECK(dark.color.r != light.color.r);
    CHECK(dark.color.g != light.color.g);
    CHECK(dark.color.b != light.color.b);

    resetEngine();
    XgArena_Destroy(arena);
}

XG_TEST(ThemeVar, ExplicitVariableBindingOutranksMode) {
    /* **绑定优先于模式**：被显式绑定的角色变量不随模式变化。 */
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_LIGHT), XG_OK);
    /* 显式绑定内置调色板变量名 ⇒ 它不再由模式决定 */
    CHECK_EQ(XgTheme_SetVariable(theme, "background", "#123456", XG_UNIT_DP), XG_OK);

    const char* text = "Label { background: @background; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);

    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, 0u);
    XgStyleTable table;
    XgStyleValue bound;
    CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &bound));
    CHECK_NEAR(bound.color.r, 0.070588, 0.0005);
    CHECK_NEAR(bound.color.g, 0.203922, 0.0005);
    CHECK_NEAR(bound.color.b, 0.337255, 0.0005);

    /* 切模式 ⇒ 显式绑定的值**逐分量不变** */
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_DARK), XG_OK);
    XgStyleValue after;
    CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &after));
    CHECK_NEAR(after.color.r, bound.color.r, 1e-6);
    CHECK_NEAR(after.color.g, bound.color.g, 1e-6);
    CHECK_NEAR(after.color.b, bound.color.b, 1e-6);
    CHECK_NEAR(after.color.a, bound.color.a, 1e-6);

    resetEngine();
    XgArena_Destroy(arena);
}

XG_TEST(ThemeVar, StyleSheetInstallOrderDoesNotChangeCompiledProduct) {
    /* 顺序依赖（已钉死）：变量在**编译期**从 `eng.activeTheme` 解析，而
     * `activeTheme` 由装表设置 ⇒ 装表期重编译时 `@var` 不可解析 ⇒ 声明被丢弃
     * ⇒ "先装表后设变量"与"先设变量后装表"的产物不同（属缓存陈旧）。
     * ⇒ 两种顺序的最终产物必须**逐分量相同**。 */
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);
    const char* text = "Label { background: @brand; }";

    XgStyleValue valueA;
    XgStyleValue valueB;

    /* ── 顺序 A：装表 → 重编译 → 设变量 ── */
    {
        XgTheme theme = XG_HANDLE_NULL;
        CHECK_EQ(XgTheme_Create(&theme), XG_OK);
        XgStyleSheet sheet = XG_HANDLE_NULL;
        CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
        const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, 0u);

        CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);
        XgStyleTable table;
        XgStyleValue value;
        CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
        /* 变量尚未绑定 ⇒ 该声明不产出属性（未定义，不是错值） */
        CHECK(!tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &value));

        CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);
        CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
        CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &value));
        valueA = value;
    }

    /* ── 顺序 B：设变量 → 重编译 → 装表 ── */
    resetEngine();
    {
        XgTheme theme = XG_HANDLE_NULL;
        CHECK_EQ(XgTheme_Create(&theme), XG_OK);
        XgStyleSheet sheet = XG_HANDLE_NULL;
        CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
        const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, 0u);

        /* 变量先于表绑定 ⇒ 此刻还没有表，依赖边也无处可建 */
        CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);
        XgStyleTable table;
        XgStyleValue value;
        CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
        CHECK(!tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &value));

        /* 装表 ⇒ 变量值必须直接进入产物（顺序依赖已消除） */
        CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);
        CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
        CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &value));
        valueB = value;
    }

    /* 两种顺序的产物逐分量相同 */
    CHECK_NEAR(valueA.color.r, valueB.color.r, 1e-6);
    CHECK_NEAR(valueA.color.g, valueB.color.g, 1e-6);
    CHECK_NEAR(valueA.color.b, valueB.color.b, 1e-6);
    CHECK_NEAR(valueA.color.a, valueB.color.a, 1e-6);
    /* 且值确实是那个变量（防"两边都是空/零值也算相同"的假绿） */
    CHECK_NEAR(valueA.color.r, 0.070588, 0.0005);
    CHECK_NEAR(valueA.color.g, 0.203922, 0.0005);
    CHECK_NEAR(valueA.color.b, 0.337255, 0.0005);

    resetEngine();
    XgArena_Destroy(arena);
}

XG_TEST(ThemeVar, ThemeSheetReplacementDropsRemovedRule) {
    /* 主题层**换表** ⇒ 旧规则删掉后，命中过旧规则的控件必须重编译（否则产物
     * 残留旧值）。生效链上的优先级取**层位**（主题 = 80）⇒ 命中主题层规则的
     * 绑定能被"按表变更失效"选中（此前主题层用的是表自身的解析期优先级 0 ⇒
     * 该判据恒不成立 ⇒ 旧属性残留）。 */
    resetEngine();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), XG_OK);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    const char* first = "Label { background: #ff0000; }";
    XgStyleSheet sheetA = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, first, static_cast<int32_t>(strlen(first)), &sheetA), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheetA), XG_OK);

    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, 0u);
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheetA, label, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &value));
    CHECK_NEAR(value.color.r, 1.0, 1e-4);

    /* 换一张**不含**该规则、且新规则不命中本控件的主题表 */
    const char* second = "Button { color: #00ff00; }";
    XgStyleSheet sheetB = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, second, static_cast<int32_t>(strlen(second)), &sheetB), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheetB), XG_OK);

    CHECK_EQ(XgStyleSheet_Compile(sheetB, label, &table), XG_OK);
    /* 旧规则已删 ⇒ 产物里**不得**再有那条背景色（残留即失效漏了） */
    CHECK(!tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &value));
    CHECK(!tableValue(table, XG_STYLE_PROP_BACKGROUND, &value));

    resetEngine();
    XgArena_Destroy(arena);
}

} // namespace
