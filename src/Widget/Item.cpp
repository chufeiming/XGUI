/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Item.cpp
 *  模块:   widget（L7 控件与样式） / item（纯绘制项）
 *  职责:   纯绘制项的创建、挂载、绘制回调注册与重绘请求
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **绘制项不是"次等控件"，而是"明确不是控件"**（09 篇 §2.1）：它无交互、
 *      无焦点、默认不进 a11y 树。GTK4 里画一条分隔线也必须造一个 `GtkWidget`，
 *      它自动进入无障碍树、自动参与焦点遍历——**纯装饰被迫承担交互语义**。
 *      本引擎用独立的绘制项表达"这只是一块像素"，让 a11y 门禁的判定面从
 *      "全部绘制节点"缩到"交互节点"。
 *
 *      **绘制项仍然参与布局与绘制**：它有矩形、有绘制回调，唯一的差别是没有
 *      交互语义。故实现上它与控件共用同一种节点（`isItem = true`），只是
 *      不提供事件/焦点/a11y 入口——**边界靠"没有接口"保证，而不是靠运行时
 *      的 if 判断**：绘制项根本没有注册事件处理器的 API 可调。
 *
 *      **绘制项不能成为父节点**：父链的语义是"参与布局/命中/焦点链/a11y 树"，
 *      而绘制项三者皆无——让绘制项挂绘制项会产生一条"不参与任何遍历"的子链，
 *      布局层遍历不到它，绘制层也遍历不到它，节点就成了泄漏。故拒绝。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/widgetcore、core/status、core/handle、draw/rect、
 *          widget/item、widget/widget
 *  导出:   XgItem_*（Item.h 的 5 个导出）
 *  不变量: 绘制项的父必为控件（不可为绘制项）；绘制项不可获得焦点、不可注册
 *          事件处理器（无对应接口）；绘制项与控件共用同一棵树的同一套不变式
 *  线程:   thread-affine（绘制项绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 控件与样式真实实现：Item.h 全部导出）
 *============================================================================*/
#include "Widget/Internal/WidgetCore.h"

#include <string.h>

namespace {

/// 解析绘制项句柄（拒绝控件句柄混入）。
XgStatus itemResolve(XgItem item, XgWNode** out) {
    XgWNode* node = nullptr;
    XgStatus st = XgWidgetCore_Lookup(item, &node);
    if (st != XG_OK) {
        return st;
    }
    if (!node->isItem) {
        return XG_BAD_PARAM;  /* 控件句柄不是绘制项 */
    }
    if (node->affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *out = node;
    return XG_OK;
}

} // namespace

XgStatus XgItem_Create(XgHandle parent, XgItem* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;

    XgWNode* parentNode = nullptr;
    if (parent != XG_HANDLE_NULL) {
        XgStatus st = XgWidgetCore_Lookup(parent, &parentNode);
        if (st != XG_OK) {
            return st;
        }
        if (parentNode->isItem) {
            return XG_BAD_PARAM;  /* 绘制项不能作为父 */
        }
        if (parentNode->affinity != XgThread_Current()) {
            return XG_WRONG_THREAD;
        }
        if (parentNode->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
            return XG_IN_USE;
        }
        if (parentNode->depth + 1 > XG_WIDGET_TREE_DEPTH_MAX) {
            return XG_LAYOUT_DEPTH_LIMIT;
        }
    }

    XgWNode* node = nullptr;
    XgStatus st = XgWidgetCore_CreateNode(XG_WIDGET_KIND_NONE, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (parentNode != nullptr) {
        st = XgWidgetCore_Attach(node, parentNode);
        if (st != XG_OK) {
            XgWidgetCore_FreeNode(node);
            return st;
        }
        node->state = XG_WIDGET_STATE_ATTACHED;
    }
    *out = node->handle;
    return XG_OK;
}

XgStatus XgItem_SetPaintHandler(XgItem item, XgItemPaintFn fn, void* user) {
    XgWNode* node = nullptr;
    XgStatus st = itemResolve(item, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->hasHooks && node->hooks.paint != nullptr) {
        return XG_WIDGET_HOOK_CONFLICT;
    }
    node->paintFn = fn;
    node->paintUser = user;
    node->dirtyRepaint = true;
    return XG_OK;
}

XgStatus XgItem_AskBounds(XgItem item, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgRectF empty = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    *out = empty;
    XgWNode* node = nullptr;
    XgStatus st = itemResolve(item, &node);
    if (st != XG_OK) {
        return st;
    }
    *out = node->bounds;
    return XG_OK;
}

XgStatus XgItem_SetParent(XgItem item, XgHandle parent) {
    XgWNode* node = nullptr;
    XgStatus st = itemResolve(item, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_IN_USE;
    }

    XgWNode* parentNode = nullptr;
    if (parent != XG_HANDLE_NULL) {
        st = XgWidgetCore_Lookup(parent, &parentNode);
        if (st != XG_OK) {
            return st;
        }
        if (parentNode->isItem) {
            return XG_BAD_PARAM;  /* 绘制项不能作为父 */
        }
        if (parentNode == node) {
            return XG_BAD_PARAM;  /* 自环 */
        }
        if (parentNode->affinity != XgThread_Current()) {
            return XG_WRONG_THREAD;
        }
        if (parentNode->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
            return XG_IN_USE;
        }
        for (XgWNode* ancestor = parentNode; ancestor != nullptr;
             ancestor = ancestor->parent) {
            if (ancestor == node) {
                return XG_BAD_PARAM;  /* 构成环 */
            }
        }
        if (parentNode->depth + 1 > XG_WIDGET_TREE_DEPTH_MAX) {
            return XG_LAYOUT_DEPTH_LIMIT;
        }
    }

    XgWidgetCore_Detach(node);
    if (parentNode != nullptr) {
        st = XgWidgetCore_Attach(node, parentNode);
        if (st != XG_OK) {
            return st;
        }
        node->state = XG_WIDGET_STATE_ATTACHED;
    } else {
        node->state = XG_WIDGET_STATE_CREATED;
        node->bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    }
    return XG_OK;
}

XgStatus XgItem_QueueRepaint(XgItem item) {
    XgWNode* node = nullptr;
    XgStatus st = itemResolve(item, &node);
    if (st != XG_OK) {
        return st;
    }
    /* 外观失效：沿父链打标记（零分配） */
    for (XgWNode* current = node; current != nullptr; current = current->parent) {
        current->dirtyRepaint = true;
    }
    return XG_OK;
}
