/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPropertyGrid.cpp
 *  模块:   tests（单元测试） / component / propertygrid（属性表组件）
 *  职责:   属性表组件的单元测试：分类、动态值、只读裁决、描述、过滤与宿主挂载
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **链库形态**：只包含组件公共头（`Component/PropertyGrid/PropertyGrid.h`），
 *      实现由可选库 `xgui_component` 提供、测试目标链接该库（理由与禁回退项同
 *      TestRibbon.cpp：只有链库才能测出"库没被构建 / 没进链接行"这类缺陷）。
 *
 *      **负例为何非空转**：每条负例都配一条**同入口同形状的正例**，断言正例
 *      成功且**状态确实变了**（分类数 / 属性数 / 值 / 只读位）。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）、xgui_component（可选库：提供属性表实现）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-21  rev2  改为链库形态：只含公共头，实现由 xgui_component 提供
 *      2026-10-21  rev3  补描述/分类清单与宿主挂载用例（覆盖此前无直接用例的
 *                      SetDescription / AskCategoryProperties / Attach / Detach）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include "Component/PropertyGrid/PropertyGrid.h"

#include <thread>

namespace {

/// 造一个含一个分类、两个属性的属性表。
XgPropertyGrid* makeGrid() {
    XgPropertyGrid* grid = nullptr;
    if (XgPropertyGrid_Create(&grid) != XG_OK) {
        return nullptr;
    }
    if (XgPropertyGrid_AddCategory(grid, "general", "常规") != XG_OK
        || XgPropertyGrid_AddProperty(grid, "general", "width", "控件宽度",
                                      XG_PROPERTY_VALUE_INT) != XG_OK
        || XgPropertyGrid_AddProperty(grid, "general", "visible", "是否可见",
                                      XG_PROPERTY_VALUE_BOOL) != XG_OK) {
        XgPropertyGrid_Destroy(grid);
        return nullptr;
    }
    return grid;
}

/// 造一个整数值。
XgPropertyValue intValue(int64_t v) {
    XgPropertyValue value;
    memset(&value, 0, sizeof(value));
    value.type = XG_PROPERTY_VALUE_INT;
    value.intValue = v;
    return value;
}

}  // namespace

XG_TEST(ComponentPropertyGrid, CategoryAndProperty) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    XgPropertyGridCounts counts;
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgPropertyGrid_AskCounts(grid, &counts), XG_OK);
    CHECK_EQ(counts.categoryCount, 1);
    CHECK_EQ(counts.propertyCount, 2);

    XgPropertyInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgPropertyGrid_AskProperty(grid, "width", &info), XG_OK);
    CHECK(strcmp(info.name, "width") == 0);
    CHECK(strcmp(info.category, "general") == 0);
    CHECK(strcmp(info.description, "控件宽度") == 0);
    CHECK(!info.readOnly);
    CHECK_EQ(static_cast<int32_t>(info.value.type),
             static_cast<int32_t>(XG_PROPERTY_VALUE_INT));
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, DuplicateCategoryRejected) {
    XgPropertyGrid* grid = nullptr;
    CHECK_EQ(XgPropertyGrid_Create(&grid), XG_OK);
    if (grid == nullptr) {
        return;
    }
    /* 正例：首个分类加入成功 */
    CHECK_EQ(XgPropertyGrid_AddCategory(grid, "general", "常规"), XG_OK);
    XgPropertyGridCounts counts;
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgPropertyGrid_AskCounts(grid, &counts), XG_OK);
    CHECK_EQ(counts.categoryCount, 1);

    /* 负例：同名分类被拒，且**分类数不变** */
    CHECK_EQ(XgPropertyGrid_AddCategory(grid, "general", "另一个"), XG_ALREADY_EXISTS);
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgPropertyGrid_AskCounts(grid, &counts), XG_OK);
    CHECK_EQ(counts.categoryCount, 1);
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, UnknownCategoryRejected) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    XgPropertyGridCounts counts;
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgPropertyGrid_AskCounts(grid, &counts), XG_OK);
    CHECK_EQ(counts.propertyCount, 2);

    /* 负例：往不存在的分类加属性 ⇒ XG_NOT_FOUND 且**属性数不变** */
    CHECK_EQ(XgPropertyGrid_AddProperty(grid, "nosuch", "x", "", XG_PROPERTY_VALUE_INT),
             XG_NOT_FOUND);
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgPropertyGrid_AskCounts(grid, &counts), XG_OK);
    CHECK_EQ(counts.propertyCount, 2);

    /* 负例（对照的正例）：往存在分类加属性成功，属性数 +1 */
    CHECK_EQ(XgPropertyGrid_AddProperty(grid, "general", "height", "", XG_PROPERTY_VALUE_INT),
             XG_OK);
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgPropertyGrid_AskCounts(grid, &counts), XG_OK);
    CHECK_EQ(counts.propertyCount, 3);
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, ValueRoundTrip) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    /* 正例：写入整数值并读回 */
    const XgPropertyValue value = intValue(320);
    CHECK_EQ(XgPropertyGrid_SetValue(grid, "width", &value), XG_OK);
    XgPropertyValue read;
    memset(&read, 0, sizeof(read));
    CHECK_EQ(XgPropertyGrid_AskValue(grid, "width", &read), XG_OK);
    CHECK_EQ(static_cast<int32_t>(read.type),
             static_cast<int32_t>(XG_PROPERTY_VALUE_INT));
    CHECK_EQ(read.intValue, 320);

    /* 负例：类型不符 ⇒ XG_BAD_PARAM 且**原值不变** */
    XgPropertyValue wrong;
    memset(&wrong, 0, sizeof(wrong));
    wrong.type = XG_PROPERTY_VALUE_BOOL;
    wrong.boolValue = true;
    CHECK_EQ(XgPropertyGrid_SetValue(grid, "width", &wrong), XG_BAD_PARAM);
    memset(&read, 0, sizeof(read));
    CHECK_EQ(XgPropertyGrid_AskValue(grid, "width", &read), XG_OK);
    CHECK_EQ(read.intValue, 320);

    /* 负例：未知属性 ⇒ XG_NOT_FOUND */
    memset(&read, 0, sizeof(read));
    CHECK_EQ(XgPropertyGrid_AskValue(grid, "nosuch", &read), XG_NOT_FOUND);
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, ReadOnlyBlocksWrite) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    /* 正例：先写一次，确认初值可写 */
    const XgPropertyValue value = intValue(100);
    CHECK_EQ(XgPropertyGrid_SetValue(grid, "width", &value), XG_OK);

    /* 置只读 ⇒ 写入被拒且**值不变** */
    CHECK_EQ(XgPropertyGrid_SetReadOnly(grid, "width", true), XG_OK);
    const XgPropertyValue other = intValue(999);
    CHECK_EQ(XgPropertyGrid_SetValue(grid, "width", &other), XG_READONLY);
    XgPropertyValue read;
    memset(&read, 0, sizeof(read));
    CHECK_EQ(XgPropertyGrid_AskValue(grid, "width", &read), XG_OK);
    CHECK_EQ(read.intValue, 100);

    /* 解除只读 ⇒ 写入成功且**值确实变了** */
    CHECK_EQ(XgPropertyGrid_SetReadOnly(grid, "width", false), XG_OK);
    CHECK_EQ(XgPropertyGrid_SetValue(grid, "width", &other), XG_OK);
    memset(&read, 0, sizeof(read));
    CHECK_EQ(XgPropertyGrid_AskValue(grid, "width", &read), XG_OK);
    CHECK_EQ(read.intValue, 999);
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, CrossThreadAccessRejected) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    /* 跨线程访问 ⇒ XG_WRONG_THREAD（线程亲和是契约，不是建议） */
    XgStatus crossStatus = XG_OK;
    XgPropertyGridCounts counts;
    memset(&counts, 0, sizeof(counts));
    std::thread worker([&grid, &crossStatus, &counts]() {
        crossStatus = XgPropertyGrid_AskCounts(grid, &counts);
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);

    /* 对照：本线程访问仍然正常 */
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgPropertyGrid_AskCounts(grid, &counts), XG_OK);
    CHECK_EQ(counts.propertyCount, 2);
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, FilterByName) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    char names[4 * XG_PROPERTY_GRID_NAME_MAX];
    memset(names, 0, sizeof(names));
    int32_t count = 0;

    /* 正例：空过滤 ⇒ 全部命中 */
    CHECK_EQ(XgPropertyGrid_AskFiltered(grid, "", names, 4, &count), XG_OK);
    CHECK_EQ(count, 2);

    /* 正例：子串过滤（大小写不敏感）⇒ 命中 1 条 */
    CHECK_EQ(XgPropertyGrid_AskFiltered(grid, "WID", names, 4, &count), XG_OK);
    CHECK_EQ(count, 1);
    CHECK(strncmp(names, "width", 5) == 0);

    /* 负例：匹配不上 ⇒ 命中 0 条（不是"排在最后"） */
    CHECK_EQ(XgPropertyGrid_AskFiltered(grid, "zzz", names, 4, &count), XG_OK);
    CHECK_EQ(count, 0);
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, DescriptionAndCategoryListing) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    /* 正例：改描述 ⇒ 描述**确实变了** */
    CHECK_EQ(XgPropertyGrid_SetDescription(grid, "width", "控件的像素宽度"), XG_OK);
    XgPropertyInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgPropertyGrid_AskProperty(grid, "width", &info), XG_OK);
    CHECK(strcmp(info.description, "控件的像素宽度") == 0);

    /* 负例：未知属性 ⇒ XG_NOT_FOUND 且**描述不变** */
    CHECK_EQ(XgPropertyGrid_SetDescription(grid, "nosuch", "x"), XG_NOT_FOUND);
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgPropertyGrid_AskProperty(grid, "width", &info), XG_OK);
    CHECK(strcmp(info.description, "控件的像素宽度") == 0);

    /* 正例：列出分类下的属性名（"general" 下有 width / visible 两条） */
    char names[2 * XG_PROPERTY_GRID_NAME_MAX];
    memset(names, 0, sizeof(names));
    int32_t count = 0;
    CHECK_EQ(XgPropertyGrid_AskCategoryProperties(grid, "general", names, 2, &count), XG_OK);
    CHECK_EQ(count, 2);
    CHECK(strcmp(names, "width") == 0);
    CHECK(strcmp(names + XG_PROPERTY_GRID_NAME_MAX, "visible") == 0);

    /* 负例：未知分类 ⇒ XG_NOT_FOUND（不是"空列表"） */
    memset(names, 0, sizeof(names));
    count = -1;
    CHECK_EQ(XgPropertyGrid_AskCategoryProperties(grid, "nosuch", names, 2, &count), XG_NOT_FOUND);
    XgPropertyGrid_Destroy(grid);
}

XG_TEST(ComponentPropertyGrid, AttachToHostWidget) {
    XgPropertyGrid* grid = makeGrid();
    CHECK(grid != nullptr);
    if (grid == nullptr) {
        return;
    }
    XgWidget host = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &host), XG_OK);
    XgWidget other = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &other), XG_OK);

    /* 正例：挂载成功 */
    CHECK_EQ(XgPropertyGrid_Attach(grid, host), XG_OK);
    /* 负例：重复挂到别的宿主 ⇒ XG_BUSY 且**原宿主仍挂着** */
    CHECK_EQ(XgPropertyGrid_Attach(grid, other), XG_BUSY);
    CHECK_EQ(XgPropertyGrid_Detach(grid), XG_OK);
    /* 对照：解绑后可改挂（状态确实变了） */
    CHECK_EQ(XgPropertyGrid_Attach(grid, other), XG_OK);
    CHECK_EQ(XgPropertyGrid_Detach(grid), XG_OK);

    (void)XgWidget_DestroyNow(host);
    (void)XgWidget_DestroyNow(other);
    XgPropertyGrid_Destroy(grid);
}
