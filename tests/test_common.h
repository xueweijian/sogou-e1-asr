#pragma once

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <type_traits>

namespace sogou_e1_test {

template <typename T>
inline void StreamVal(std::ostringstream& oss, const T& v) {
    if constexpr (std::is_enum_v<T>) {
        oss << static_cast<long long>(v);
    } else {
        oss << v;
    }
}

inline int& FailureCount() {
    static int failures = 0;
    return failures;
}

inline void ReportFailure(const char* file, int line, const std::string& msg) {
    ++FailureCount();
    std::cerr << "[FAIL] " << file << ":" << line << " - " << msg << "\n";
}

#define ASSERT_TRUE(cond)                                                          \
    do {                                                                           \
        if (!(cond)) {                                                             \
            ::sogou_e1_test::ReportFailure(__FILE__, __LINE__,                     \
                                           std::string("Expected true: ") + #cond);\
        }                                                                          \
    } while (0)

#define ASSERT_FALSE(cond) ASSERT_TRUE(!(cond))

#define ASSERT_EQ(a, b)                                                            \
    do {                                                                           \
        const auto _va = (a);                                                      \
        const auto _vb = (b);                                                      \
        if (!(_va == _vb)) {                                                       \
            std::ostringstream _oss;                                               \
            _oss << "Expected " << #a << " == " << #b << " (";                     \
            ::sogou_e1_test::StreamVal(_oss, _va);                                 \
            _oss << " vs ";                                                        \
            ::sogou_e1_test::StreamVal(_oss, _vb);                                 \
            _oss << ")";                                                           \
            ::sogou_e1_test::ReportFailure(__FILE__, __LINE__, _oss.str());        \
        }                                                                          \
    } while (0)

#define ASSERT_GE(a, b)                                                            \
    do {                                                                           \
        const auto _va = (a);                                                      \
        const auto _vb = (b);                                                      \
        if (!(_va >= _vb)) {                                                       \
            std::ostringstream _oss;                                               \
            _oss << "Expected " << #a << " >= " << #b << " (" << _va << " vs "     \
                 << _vb << ")";                                                    \
            ::sogou_e1_test::ReportFailure(__FILE__, __LINE__, _oss.str());        \
        }                                                                          \
    } while (0)

#define ASSERT_LE(a, b)                                                            \
    do {                                                                           \
        const auto _va = (a);                                                      \
        const auto _vb = (b);                                                      \
        if (!(_va <= _vb)) {                                                       \
            std::ostringstream _oss;                                               \
            _oss << "Expected " << #a << " <= " << #b << " (" << _va << " vs "     \
                 << _vb << ")";                                                    \
            ::sogou_e1_test::ReportFailure(__FILE__, __LINE__, _oss.str());        \
        }                                                                          \
    } while (0)

#define ASSERT_NEAR(a, b, tol)                                                     \
    do {                                                                           \
        const double _va = static_cast<double>(a);                                 \
        const double _vb = static_cast<double>(b);                                 \
        if (std::fabs(_va - _vb) > static_cast<double>(tol)) {                     \
            std::ostringstream _oss;                                               \
            _oss << "Expected |" << #a << " - " << #b << "| <= " << (tol)          \
                 << " (" << _va << " vs " << _vb << ")";                           \
            ::sogou_e1_test::ReportFailure(__FILE__, __LINE__, _oss.str());        \
        }                                                                          \
    } while (0)

class TempDir {
public:
    explicit TempDir(const std::string& name) {
        std::error_code ec;
        path_ = std::filesystem::temp_directory_path(ec) / ("sogou_e1_test_" + name);
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& Path() const { return path_; }
    std::string Str() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

}  // namespace sogou_e1_test
