// Domain errors and result values. No HTTP/errno values leak into core.
#pragma once

#include <optional>
#include <string>
#include <utility>

namespace xs {

struct DomainError {
    std::string code;
    std::string message_key;
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)) {}
    static Result failure(DomainError error) {
        Result r;
        r.error_ = std::move(error);
        return r;
    }
    bool ok() const { return value_.has_value(); }
    explicit operator bool() const { return ok(); }
    const T &operator*() const { return *value_; }
    T &operator*() { return *value_; }
    const T *operator->() const { return &*value_; }
    T *operator->() { return &*value_; }
    const DomainError &error() const { return error_; }

private:
    Result() = default;
    std::optional<T> value_;
    DomainError error_;
};

template <>
class Result<void> {
public:
    Result() : ok_(true) {}
    static Result failure(DomainError error) {
        Result r;
        r.ok_ = false;
        r.error_ = std::move(error);
        return r;
    }
    bool ok() const { return ok_; }
    explicit operator bool() const { return ok_; }
    const DomainError &error() const { return error_; }

private:
    bool ok_ = false;
    DomainError error_;
};

}  // namespace xs
