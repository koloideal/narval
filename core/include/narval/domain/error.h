#pragma once

#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace narval {

enum class ErrorCode {
    InvalidArgument,
    InvalidFormat,
    Unsupported,
    OutOfBounds,
    AlreadyExists,
    NotFound,
    MemoryConflict,
    PermissionDenied,
    IoFailure,
    Unimplemented,
};

struct Error {
    ErrorCode code;
    std::string message;

    static Error make(ErrorCode code, std::string message) {
        return Error{code, std::move(message)};
    }
};

template<typename T>
class Result {
public:
    static Result success(T value) {
        return Result(std::move(value));
    }

    static Result failure(Error error) {
        return Result(std::move(error));
    }

    bool has_value() const {
        return std::holds_alternative<T>(storage_);
    }

    explicit operator bool() const {
        return has_value();
    }

    const T& value() const& {
        return std::get<T>(storage_);
    }

    T& value() & {
        return std::get<T>(storage_);
    }

    T&& value() && {
        return std::move(std::get<T>(storage_));
    }

    const Error& error() const {
        return std::get<Error>(storage_);
    }

private:
    explicit Result(T value) : storage_(std::move(value)) {}
    explicit Result(Error error) : storage_(std::move(error)) {}

    std::variant<T, Error> storage_;
};

template<>
class Result<void> {
public:
    static Result success() {
        return Result();
    }

    static Result failure(Error error) {
        return Result(std::move(error));
    }

    bool has_value() const {
        return !error_.has_value();
    }

    explicit operator bool() const {
        return has_value();
    }

    const Error& error() const {
        return *error_;
    }

private:
    Result() = default;
    explicit Result(Error error) : error_(std::move(error)) {}

    std::optional<Error> error_;
};

} // namespace narval
