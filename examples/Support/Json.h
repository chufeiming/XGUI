//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   Json.h
//  模块:   examples/support（支撑层） / json（最小 JSON）
//  职责:   JSON 的解析与序列化（场景描述、快照元数据用）
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **为什么自己写 JSON**：场景描述（drawbench 的 SceneSpec、layoutlab 的
//      ConstraintSet）要能被序列化并参与黄金回归。引入第三方 JSON 库会让
//      示例的可复现性依赖外部库的版本；自己写 300 行换来"任何机器都能构建"。
//
//      **深度与节点数限额**：JSON 解析是典型的"嵌套即攻击面"——深层嵌套会
//      爆栈，海量节点会耗内存。故解析带**深度上限（64）与节点上限（1e5）**，
//      超限返回错误而不是继续（12 篇 §2.1）。
//
//      **浮点格式化**：序列化用 %.17g 往返，保证"写入再读出得到相同字节"——
//      黄金快照依赖这个性质。
//------------------------------------------------------------------------------
#ifndef XGUI_EXAMPLES_SUPPORT_JSON_H
#define XGUI_EXAMPLES_SUPPORT_JSON_H

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace xgsupport {

/// JSON 值的类型。
enum class JsonType {
    Null = 0,
    Bool,
    Number,
    String,
    Array,
    Object
};

/// JSON 值。
class JsonValue {
public:
    JsonValue() = default;
    explicit JsonValue(bool b) : type_(JsonType::Bool), bool_(b) {}
    explicit JsonValue(double d) : type_(JsonType::Number), num_(d) {}
    explicit JsonValue(int32_t i)
        : type_(JsonType::Number), num_(static_cast<double>(i)) {}
    explicit JsonValue(std::string s)
        : type_(JsonType::String), str_(std::move(s)) {}

    /// 构造数组。
    static JsonValue Array();
    /// 构造对象。
    static JsonValue Object();

    /// 取类型。
    JsonType Type() const { return type_; }
    /// 是否为 null。
    bool IsNull() const { return type_ == JsonType::Null; }

    /// 取布尔值（非布尔返回 false）。
    bool AsBool() const { return bool_; }
    /// 取数值（非数值返回 0）。
    double AsNumber() const { return num_; }
    /// 取字符串（非字符串返回空串）。
    const std::string& AsString() const { return str_; }

    /// 取数组元素数（非数组返回 0）。
    size_t Size() const { return arr_.size(); }
    /// 取数组第 i 个元素（越界返回静态 null）。
    const JsonValue& At(size_t i) const;
    /// 追加数组元素。
    void Push(JsonValue v);

    /// 取对象成员数（非对象返回 0）。
    size_t MemberCount() const { return obj_.size(); }
    /// 取对象成员（不存在返回静态 null）。
    const JsonValue& Get(const std::string& key) const;
    /// 是否有该成员。
    bool Has(const std::string& key) const;
    /// 设置对象成员。
    void Set(const std::string& key, JsonValue v);
    /// 遍历对象成员（按 key 排序，保证序列化稳定）。
    const std::map<std::string, JsonValue>& Members() const { return obj_; }
    /// 遍历数组元素。
    const std::vector<JsonValue>& Items() const { return arr_; }

    /// 序列化为紧凑 JSON（无空格）。
    std::string Dump() const;
    /// 序列化为带缩进的 JSON。
    std::string DumpPretty(int indent = 2) const;

    /// 解析 JSON 文本。
    ///
    /// @param[in]  text      待解析文本。
    /// @param[out] out       解析结果。
    /// @param[out] errorPos  首个错误位置（字节偏移；成功时为 npos）。
    /// @param[out] errorMsg  错误描述（可空）。
    /// @return true 表示解析成功。
    ///
    /// 深度上限 64、节点上限 100000；超限返回 false。
    static bool Parse(const std::string& text, JsonValue& out,
                      size_t& errorPos, std::string& errorMsg);

    /// 解析深度上限。
    static constexpr int kMaxDepth = 64;
    /// 解析节点数上限。
    static constexpr int kMaxNodes = 100000;

private:
    void dumpTo(std::string& out, int indent, int depth) const;

    JsonType type_ = JsonType::Null;
    bool bool_ = false;
    double num_ = 0.0;
    std::string str_;
    std::vector<JsonValue> arr_;
    std::map<std::string, JsonValue> obj_;
};

} // namespace xgsupport

#endif // XGUI_EXAMPLES_SUPPORT_JSON_H
