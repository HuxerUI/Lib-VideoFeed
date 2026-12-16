#pragma once

#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace videofeed_test {

struct TestCase {
  std::string name;
  std::function<void()> body;
};

inline std::vector<TestCase>& Registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(std::string name, std::function<void()> body) {
    Registry().push_back({std::move(name), std::move(body)});
  }
};

inline void Require(bool condition, const char* expr, const char* file, int line) {
  if (!condition) {
    std::ostringstream out;
    out << file << ":" << line << ": REQUIRE failed: " << expr;
    throw std::runtime_error(out.str());
  }
}

template <class Error, class Function>
void RequireThrows(Function&& fn, const char* expr, const char* file, int line) {
  try {
    fn();
  } catch (const Error&) {
    return;
  } catch (const std::exception& ex) {
    std::ostringstream out;
    out << file << ":" << line << ": unexpected exception for " << expr << ": " << ex.what();
    throw std::runtime_error(out.str());
  }
  std::ostringstream out;
  out << file << ":" << line << ": expected exception was not thrown for " << expr;
  throw std::runtime_error(out.str());
}

inline int RunAllTests() {
  int passed = 0;
  int failed = 0;
  for (const auto& test : Registry()) {
    try {
      test.body();
      ++passed;
      std::cout << "[PASS] " << test.name << "\n";
    } catch (const std::exception& ex) {
      ++failed;
      std::cerr << "[FAIL] " << test.name << ": " << ex.what() << "\n";
    } catch (...) {
      ++failed;
      std::cerr << "[FAIL] " << test.name << ": unknown exception\n";
    }
  }
  std::cout << "Summary: " << passed << " passed, " << failed << " failed\n";
  return failed == 0 ? 0 : 1;
}

} // namespace videofeed_test

#define VF_CONCAT_IMPL(a, b) a##b
#define VF_CONCAT(a, b) VF_CONCAT_IMPL(a, b)

#define VF_TEST(name)                                                                            \
  static void VF_CONCAT(vf_test_fn_, __LINE__)();                                                \
  static ::videofeed_test::Registrar VF_CONCAT(vf_test_reg_, __LINE__)(                          \
      name, &VF_CONCAT(vf_test_fn_, __LINE__));                                                  \
  static void VF_CONCAT(vf_test_fn_, __LINE__)()

#define REQUIRE(expr) ::videofeed_test::Require(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define REQUIRE_THROWS(ErrorType, expr)                                                          \
  ::videofeed_test::RequireThrows<ErrorType>([&] { (void)(expr); }, #expr, __FILE__, __LINE__)
