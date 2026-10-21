/*==============================================================================
 *  XGUI — 示例应用：ribbon（Office 功能区）
 *------------------------------------------------------------------------------
 *  文件:   CommandRegistry.h
 *  模块:   examples（示例应用） / ribbon / model（私有业务模型）
 *  职责:   命令注册表（id → 状态提供器）与命令分发表（命令体留接口）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **机制归 Component，语义归本示例**（26 篇 §2.4）：`XgRibbon_*` 只知道
 *      "有条目、条目绑了一个命令 id、命令有启用/勾选状态"，它**不知道**"保存"
 *      "打印"是什么。本文件就是本应用对命令语义的定义：命令 id、默认状态、
 *      以及"业务状态变化 ⇒ 重新发布状态"的数据源。
 *
 *      **数据源绑定**（26 篇 §5.1 的验收 ②）：`CommandRegistry` 是数据源；
 *      应用在业务状态变化后调用 `PublishTo()`，把状态**推**给 Ribbon 组件。
 *      Component 侧不反向依赖本注册表（它只有 id 字符串）⇒ 依赖方向单向。
 *
 *      **header-only 的理由**：示例的业务契约要能被 `tests/Unit/Examples/` 的
 *      单元测试直接断言（不链接示例可执行文件）⇒ 模型以 inline 形式落地。
 *------------------------------------------------------------------------------
 *  依赖:   C++ 标准库（无引擎依赖）
 *  导出:   ribbonapp::CommandRegistry、ribbonapp::CommandDispatcher
 *  不变量: 命令 id 在注册表内唯一；非 toggle 命令的 checked 恒为 false
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4：ribbon 私有业务模型）
 *============================================================================*/
#ifndef XGUI_EXAMPLES_RIBBON_COMMANDREGISTRY_H
#define XGUI_EXAMPLES_RIBBON_COMMANDREGISTRY_H

#include <cstdint>
#include <string>
#include <vector>

namespace ribbonapp {

/// 命令条目（注册表的一项）。
struct CommandEntry {
    std::string id;       ///< 命令 id（与 Ribbon 条目绑定的键）
    std::string label;    ///< 命令文案
    bool enabled = true;  ///< 是否可用
    bool checked = false; ///< 是否勾选（仅 toggle 有意义）
    bool toggle = false;  ///< 是否两态命令
};

/// 命令注册表（本应用的命令语义 + 状态提供器）。
class CommandRegistry {
public:
    /**
     * @brief 定义一条命令。
     * @param[in] id      命令 id（不可空；重复则返回 false 且不改变状态）。
     * @param[in] label   命令文案。
     * @param[in] enabled 初始可用态。
     * @param[in] toggle  是否两态命令。
     * @return true 表示定义成功。
     */
    bool Define(const std::string& id, const std::string& label, bool enabled, bool toggle) {
        if (id.empty() || Find(id) >= 0) {
            return false;
        }
        CommandEntry entry;
        entry.id = id;
        entry.label = label;
        entry.enabled = enabled;
        entry.checked = false;
        entry.toggle = toggle;
        entries_.push_back(entry);
        return true;
    }

    /// 查命令下标（找不到返回 -1）。
    int32_t Find(const std::string& id) const {
        for (size_t i = 0; i < entries_.size(); ++i) {
            if (entries_[i].id == id) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    /// 命令数。
    int32_t Count() const { return static_cast<int32_t>(entries_.size()); }

    /// 取命令（越界返回空指针）。
    const CommandEntry* At(int32_t index) const {
        if (index < 0 || index >= Count()) {
            return nullptr;
        }
        return &entries_[static_cast<size_t>(index)];
    }

    /// 设可用态（未知 id 返回 false）。
    bool SetEnabled(const std::string& id, bool enabled) {
        const int32_t index = Find(id);
        if (index < 0) {
            return false;
        }
        entries_[static_cast<size_t>(index)].enabled = enabled;
        return true;
    }

    /// 设勾选态（非 toggle 命令返回 false ⇒ 状态不变）。
    bool SetChecked(const std::string& id, bool checked) {
        const int32_t index = Find(id);
        if (index < 0) {
            return false;
        }
        CommandEntry& entry = entries_[static_cast<size_t>(index)];
        if (!entry.toggle) {
            return false;
        }
        entry.checked = checked;
        return true;
    }

    /// 查可用态（未知 id ⇒ false）。
    bool Enabled(const std::string& id) const {
        const int32_t index = Find(id);
        return index >= 0 && entries_[static_cast<size_t>(index)].enabled;
    }

    /// 查勾选态（未知 id 或非 toggle ⇒ false）。
    bool Checked(const std::string& id) const {
        const int32_t index = Find(id);
        if (index < 0) {
            return false;
        }
        const CommandEntry& entry = entries_[static_cast<size_t>(index)];
        return entry.toggle && entry.checked;
    }

    /// 切两态命令（未知 id 或非 toggle ⇒ false）。
    bool Toggle(const std::string& id) {
        const int32_t index = Find(id);
        if (index < 0 || !entries_[static_cast<size_t>(index)].toggle) {
            return false;
        }
        CommandEntry& entry = entries_[static_cast<size_t>(index)];
        entry.checked = !entry.checked;
        return true;
    }

    /// 已启用命令数。
    int32_t EnabledCount() const {
        int32_t count = 0;
        for (const CommandEntry& entry : entries_) {
            if (entry.enabled) {
                ++count;
            }
        }
        return count;
    }

    /// 已勾选命令数。
    int32_t CheckedCount() const {
        int32_t count = 0;
        for (const CommandEntry& entry : entries_) {
            if (entry.toggle && entry.checked) {
                ++count;
            }
        }
        return count;
    }

private:
    std::vector<CommandEntry> entries_;
};

/// 命令分发表：记录被触发的命令（26 篇 §5.1 的"不做什么"：真实命令执行留接口）。
class CommandDispatcher {
public:
    /// 记录一次触发。
    void Record(const std::string& commandId, const std::string& itemId) {
        ++triggerCount_;
        lastCommand_ = commandId;
        lastItem_ = itemId;
    }
    /// 触发次数。
    int32_t TriggerCount() const { return triggerCount_; }
    /// 最后一次触发的命令 id。
    const std::string& LastCommand() const { return lastCommand_; }
    /// 最后一次触发的条目 id。
    const std::string& LastItem() const { return lastItem_; }

private:
    int32_t triggerCount_ = 0;
    std::string lastCommand_;
    std::string lastItem_;
};

}  // namespace ribbonapp

#endif /* XGUI_EXAMPLES_RIBBON_COMMANDREGISTRY_H */
