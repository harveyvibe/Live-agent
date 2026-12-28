#pragma once

#include <string>
#include <utility>
#include <variant>

namespace snippet::core {

template <typename T, typename E = std::string> class Result {
public:
  static Result ok(T value) { return Result(std::in_place_index<0>, std::move(value)); }
  static Result err(E error) { return Result(std::in_place_index<1>, std::move(error)); }

  [[nodiscard]] bool is_ok() const noexcept { return data_.index() == 0; }
  [[nodiscard]] bool is_err() const noexcept { return data_.index() == 1; }
  explicit operator bool() const noexcept { return is_ok(); }

  [[nodiscard]] T& value() & { return std::get<0>(data_); }
  [[nodiscard]] const T& value() const& { return std::get<0>(data_); }
  [[nodiscard]] T&& value() && { return std::get<0>(std::move(data_)); }

  [[nodiscard]] E& error() & { return std::get<1>(data_); }
  [[nodiscard]] const E& error() const& { return std::get<1>(data_); }
  [[nodiscard]] E&& error() && { return std::get<1>(std::move(data_)); }

private:
  template <std::size_t I, typename U>
  Result(std::in_place_index_t<I> tag, U&& val) : data_(tag, std::forward<U>(val)) {}

  std::variant<T, E> data_;
};

template <typename E> class Result<void, E> {
public:
  static Result ok() { return Result(true, E{}); }
  static Result err(E error) { return Result(false, std::move(error)); }

  [[nodiscard]] bool is_ok() const noexcept { return ok_; }
  [[nodiscard]] bool is_err() const noexcept { return !ok_; }
  explicit operator bool() const noexcept { return ok_; }

  [[nodiscard]] E& error() & { return error_; }
  [[nodiscard]] const E& error() const& { return error_; }
  [[nodiscard]] E&& error() && { return std::move(error_); }

private:
  Result(bool ok, E error) : ok_(ok), error_(std::move(error)) {}

  bool ok_;
  E error_;
};

} // namespace snippet::core
