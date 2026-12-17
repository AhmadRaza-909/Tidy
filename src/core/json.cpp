// json::Value: the in-memory document (SPEC.md section 2, "custom JSON
// parser"). Parsing is in json_parse.cpp, writing in json_write.cpp.
#include "core/json.h"

#include <cmath>

namespace tidy::json {
namespace {

const std::wstring& EmptyString() {
    static const std::wstring empty;
    return empty;
}

} // namespace

Value::Value(std::int64_t v)
    : type_(Type::Number), isInteger_(true), int_(v), double_(static_cast<double>(v)) {}

Value::Value(double v) : type_(Type::Number), double_(v) {
    if (std::isfinite(v) && std::floor(v) == v && std::fabs(v) < 9.0e15) {
        isInteger_ = true;
        int_ = static_cast<std::int64_t>(v);
    }
}

Value Value::MakeArray() {
    Value v;
    v.type_ = Type::Array;
    return v;
}

Value Value::MakeObject() {
    Value v;
    v.type_ = Type::Object;
    return v;
}

std::int64_t Value::AsInt(std::int64_t fallback) const {
    if (type_ != Type::Number) {
        return fallback;
    }
    if (isInteger_) {
        return int_;
    }
    if (!std::isfinite(double_) || std::fabs(double_) > 9.0e18) {
        return fallback;
    }
    return static_cast<std::int64_t>(double_);
}

double Value::AsDouble(double fallback) const {
    return type_ == Type::Number ? double_ : fallback;
}

const std::wstring& Value::AsString() const {
    return type_ == Type::String ? string_ : EmptyString();
}

void Value::Push(Value v) {
    type_ = Type::Array;
    items_.push_back(std::move(v));
}

const Value* Value::Find(std::wstring_view key) const {
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i] == key) {
            return &values_[i];
        }
    }
    return nullptr;
}

Value* Value::Find(std::wstring_view key) {
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i] == key) {
            return &values_[i];
        }
    }
    return nullptr;
}

Value& Value::Set(std::wstring_view key, Value v) {
    type_ = Type::Object;
    if (Value* existing = Find(key)) {
        *existing = std::move(v);
        return *existing;
    }
    keys_.emplace_back(key);
    values_.push_back(std::move(v));
    return values_.back();
}

bool Value::Remove(std::wstring_view key) {
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i] == key) {
            keys_.erase(keys_.begin() + static_cast<std::ptrdiff_t>(i));
            values_.erase(values_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

} // namespace tidy::json
