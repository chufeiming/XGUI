/*==============================================================================
 *  XGUI — 示例应用：ideshell（IDE 外壳）
 *------------------------------------------------------------------------------
 *  文件:   SolutionModel.h
 *  模块:   examples（示例应用） / ideshell / model（私有业务模型）
 *  职责:   解决方案（项目树 + 文件表 + 每文件状态）与错误列表（可排序视图模型 + 过滤器）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **这两个模型是本应用私有的业务语义**（26 篇 §5.4）："解决方案"是 IDE 领域
 *      概念（项目、文件、脏标记、固定标签），"错误列表"是编译器诊断的视图模型
 *      （可排序 + 可筛选 + 可搜索）——引擎与 Component 都不知道这些。
 *
 *      **错误列表的排序必须是稳定且确定的**：同一分值保持插入序 ⇒ 快照可回归。
 *      实现用 `std::stable_sort` + 显式比较器（**不递归**、无异常）。
 *
 *      **header-only 的理由**：示例的业务契约要能被 `tests/Unit/Examples/` 的
 *      单元测试直接断言 ⇒ 模型以 inline 形式落地。
 *------------------------------------------------------------------------------
 *  依赖:   C++ 标准库（无引擎依赖）
 *  导出:   ideshell::DocState、ideshell::FileEntry、ideshell::Project、
 *          ideshell::Solution、ideshell::Severity、ideshell::ErrorEntry、
 *          ideshell::ErrorList
 *  不变量: · 文件路径在解决方案内唯一；
 *          · 错误列表的可见集合是"总数"的子集且保持排序后的顺序
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4：ideshell 私有业务模型）
 *============================================================================*/
#ifndef XGUI_EXAMPLES_IDESHELL_SOLUTIONMODEL_H
#define XGUI_EXAMPLES_IDESHELL_SOLUTIONMODEL_H

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace ideshell {

/* ── 解决方案 ────────────────────────────────────────────────────────────── */

/// 文档状态（脏标记）。
enum class DocState : int32_t {
    Clean = 0,  ///< 已保存
    Dirty = 1,  ///< 有未保存修改
};

/// 文件条目。
struct FileEntry {
    std::string path;                   ///< 相对路径（"src/main.cpp"）
    std::string name;                   ///< 文件名（"main.cpp"）
    DocState state = DocState::Clean;   ///< 脏标记
    bool pinned = false;                ///< 是否固定（不可被关闭）
};

/// 项目（持有文件表）。
struct Project {
    std::string name;               ///< 项目名
    std::vector<FileEntry> files;   ///< 文件表
};

/// 解决方案：项目树 + 文件表 + 每文件状态。
class Solution {
public:
    /// 加项目（返回项目下标；重名返回 -1）。
    int32_t AddProject(const std::string& name) {
        if (name.empty()) {
            return -1;
        }
        for (const Project& project : projects_) {
            if (project.name == name) {
                return -1;
            }
        }
        Project project;
        project.name = name;
        projects_.push_back(project);
        return static_cast<int32_t>(projects_.size()) - 1;
    }

    /// 加文件（返回文件下标；路径重复返回 -1）。
    int32_t AddFile(int32_t projectIndex, const std::string& path) {
        if (projectIndex < 0 || projectIndex >= ProjectCount()) {
            return -1;
        }
        if (path.empty() || FindFileByPath(path) >= 0) {
            return -1;
        }
        FileEntry file;
        file.path = path;
        const size_t slash = path.find_last_of('/');
        file.name = (slash == std::string::npos) ? path : path.substr(slash + 1);
        projects_[static_cast<size_t>(projectIndex)].files.push_back(file);
        return static_cast<int32_t>(
            projects_[static_cast<size_t>(projectIndex)].files.size()) - 1;
    }

    /// 重命名文件（只改文件名，保留目录）。
    bool RenameFile(int32_t projectIndex, int32_t fileIndex, const std::string& newName) {
        FileEntry* file = MutableFile(projectIndex, fileIndex);
        if (file == nullptr || newName.empty()) {
            return false;
        }
        const size_t slash = file->path.find_last_of('/');
        const std::string dir = (slash == std::string::npos) ? std::string() : file->path.substr(0, slash + 1);
        const std::string newPath = dir + newName;
        if (newPath != file->path && FindFileByPath(newPath) >= 0) {
            return false;  // 路径冲突 ⇒ 拒绝
        }
        file->name = newName;
        file->path = newPath;
        return true;
    }

    /// 设脏标记。
    bool SetDirty(int32_t projectIndex, int32_t fileIndex, bool dirty) {
        FileEntry* file = MutableFile(projectIndex, fileIndex);
        if (file == nullptr) {
            return false;
        }
        file->state = dirty ? DocState::Dirty : DocState::Clean;
        return true;
    }

    /// 设固定标记。
    bool SetPinned(int32_t projectIndex, int32_t fileIndex, bool pinned) {
        FileEntry* file = MutableFile(projectIndex, fileIndex);
        if (file == nullptr) {
            return false;
        }
        file->pinned = pinned;
        return true;
    }

    /**
     * @brief 移动文件（拖放的语义：把文件挪到另一个项目）。
     * @return true 表示移动成功。
     * @note 固定（pinned）的文件**不可**被移动（钉住的标签不该被拖走）。
     */
    bool MoveFile(int32_t fromProject, int32_t fromFile, int32_t toProject) {
        if (fromProject < 0 || fromProject >= ProjectCount() || toProject < 0 ||
            toProject >= ProjectCount() || fromProject == toProject) {
            return false;
        }
        FileEntry* file = MutableFile(fromProject, fromFile);
        if (file == nullptr || file->pinned) {
            return false;
        }
        const FileEntry moved = *file;
        projects_[static_cast<size_t>(fromProject)].files.erase(
            projects_[static_cast<size_t>(fromProject)].files.begin() + fromFile);
        projects_[static_cast<size_t>(toProject)].files.push_back(moved);
        return true;
    }

    /// 项目数。
    int32_t ProjectCount() const { return static_cast<int32_t>(projects_.size()); }
    /// 文件总数。
    int32_t FileCount() const {
        int32_t count = 0;
        for (const Project& project : projects_) {
            count += static_cast<int32_t>(project.files.size());
        }
        return count;
    }
    /// 脏文件数。
    int32_t DirtyCount() const {
        int32_t count = 0;
        for (const Project& project : projects_) {
            for (const FileEntry& file : project.files) {
                if (file.state == DocState::Dirty) {
                    ++count;
                }
            }
        }
        return count;
    }
    /// 固定文件数。
    int32_t PinnedCount() const {
        int32_t count = 0;
        for (const Project& project : projects_) {
            for (const FileEntry& file : project.files) {
                if (file.pinned) {
                    ++count;
                }
            }
        }
        return count;
    }
    /// 取项目（越界返回 nullptr）。
    const Project* GetProject(int32_t index) const {
        if (index < 0 || index >= ProjectCount()) {
            return nullptr;
        }
        return &projects_[static_cast<size_t>(index)];
    }
    /// 取文件（越界返回 nullptr）。
    const FileEntry* GetFile(int32_t projectIndex, int32_t fileIndex) const {
        const Project* project = GetProject(projectIndex);
        if (project == nullptr || fileIndex < 0 ||
            fileIndex >= static_cast<int32_t>(project->files.size())) {
            return nullptr;
        }
        return &project->files[static_cast<size_t>(fileIndex)];
    }
    /// 按路径找文件（找不到返回 -1）。
    int32_t FindFileByPath(const std::string& path) const {
        for (size_t p = 0; p < projects_.size(); ++p) {
            const std::vector<FileEntry>& files = projects_[p].files;
            for (size_t f = 0; f < files.size(); ++f) {
                if (files[f].path == path) {
                    return static_cast<int32_t>(f);
                }
            }
        }
        return -1;
    }

private:
    /// 取可写文件（越界返回 nullptr）。
    FileEntry* MutableFile(int32_t projectIndex, int32_t fileIndex) {
        if (projectIndex < 0 || projectIndex >= ProjectCount()) {
            return nullptr;
        }
        std::vector<FileEntry>& files = projects_[static_cast<size_t>(projectIndex)].files;
        if (fileIndex < 0 || fileIndex >= static_cast<int32_t>(files.size())) {
            return nullptr;
        }
        return &files[static_cast<size_t>(fileIndex)];
    }

    std::vector<Project> projects_;
};

/* ── 错误列表 ────────────────────────────────────────────────────────────── */

/// 诊断严重级。
enum class Severity : int32_t {
    Error = 0,    ///< 错误
    Warning = 1,  ///< 警告
    Info = 2      ///< 信息
};

/// 严重级的稳定文本。
inline const char* SeverityText(Severity severity) {
    switch (severity) {
        case Severity::Error: return "error";
        case Severity::Warning: return "warning";
        case Severity::Info: return "info";
        default: return "unknown";
    }
}

/// 诊断条目。
struct ErrorEntry {
    std::string file;                   ///< 文件
    int32_t line = 0;                   ///< 行号（1 基）
    int32_t column = 0;                 ///< 列号（1 基）
    Severity severity = Severity::Error;///< 严重级
    std::string message;                ///< 消息
};

/// 错误列表：全量 + 排序 + 筛选后的可见集合。
class ErrorList {
public:
    /// 排序键。
    enum class SortKey : int32_t {
        File = 0,     ///< 按文件
        Line = 1,     ///< 按行号
        Severity = 2, ///< 按严重级
        Message = 3   ///< 按消息
    };

    /// 加一条诊断。
    int32_t Add(const ErrorEntry& entry) {
        entries_.push_back(entry);
        return static_cast<int32_t>(entries_.size()) - 1;
    }

    /// 总条数。
    int32_t TotalCount() const { return static_cast<int32_t>(entries_.size()); }
    /// 可见条数（筛选后）。
    int32_t VisibleCount() const { return static_cast<int32_t>(visible_.size()); }
    /// 可见集合。
    const std::vector<ErrorEntry>& Visible() const { return visible_; }

    /**
     * @brief 排序（稳定；同分保持插入序 ⇒ 快照确定）。
     * @param[in] key       排序键。
     * @param[in] ascending true 为升序。
     */
    void Sort(SortKey key, bool ascending) {
        std::stable_sort(entries_.begin(), entries_.end(),
                         [key, ascending](const ErrorEntry& a, const ErrorEntry& b) {
                             if (a.severity != b.severity) {
                                 /* ⚠ 严重级枚举**越小越严重**（Error=0）⇒ 降序
                                 *   （ascending=false）时最严重的排在前面。 */
                                 return ascending ? (a.severity > b.severity)
                                                  : (a.severity < b.severity);
                             }
                             if (a.file != b.file) {
                                 return ascending ? (a.file < b.file) : (a.file > b.file);
                             }
                             if (a.line != b.line) {
                                 return ascending ? (a.line < b.line) : (a.line > b.line);
                             }
                             if (key == SortKey::Message && a.message != b.message) {
                                 return ascending ? (a.message < b.message) : (a.message > b.message);
                             }
                             return false;
                         });
        RebuildVisible();
    }

    /**
     * @brief 筛选（严重级下限 + 文本子串）。
     * @param[in] minSeverity 最低严重级（含）。
     * @param[in] text        文本子串（空 ⇒ 不过滤文本；区分大小写）。
     * @return 可见条数。
     */
    int32_t Filter(Severity minSeverity, const std::string& text) {
        filterSeverity_ = minSeverity;
        filterText_ = text;
        RebuildVisible();
        return VisibleCount();
    }

    /// 搜索（子串，区分大小写；返回命中条数）。
    int32_t Search(const std::string& needle) const {
        if (needle.empty()) {
            return TotalCount();
        }
        int32_t count = 0;
        for (const ErrorEntry& entry : entries_) {
            if (entry.message.find(needle) != std::string::npos ||
                entry.file.find(needle) != std::string::npos) {
                ++count;
            }
        }
        return count;
    }

    /// 首个可见条目（越界返回 nullptr）。
    const ErrorEntry* FirstVisible() const {
        if (visible_.empty()) {
            return nullptr;
        }
        return &visible_.front();
    }

private:
    /// 重建可见集合（按当前筛选条件）。
    void RebuildVisible() {
        visible_.clear();
        for (const ErrorEntry& entry : entries_) {
            if (entry.severity > filterSeverity_) {
                continue;
            }
            if (!filterText_.empty() && entry.message.find(filterText_) == std::string::npos &&
                entry.file.find(filterText_) == std::string::npos) {
                continue;
            }
            visible_.push_back(entry);
        }
    }

    std::vector<ErrorEntry> entries_;
    std::vector<ErrorEntry> visible_;
    Severity filterSeverity_ = Severity::Info;
    std::string filterText_;
};

}  // namespace ideshell

#endif /* XGUI_EXAMPLES_IDESHELL_SOLUTIONMODEL_H */
