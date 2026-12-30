// Log port: structured logging sink plus formatting helpers for adapters. No OS headers here;
// the composition root installs a concrete sink (e.g. adapters/platform/posix/log.hpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace xs::ports {

enum class LogLevel { Debug, Info, Warn, Error };

class LogPort {
public:
    virtual ~LogPort() = default;
    virtual void log(LogLevel level, const char *tag, const std::string &message) = 0;
    // Optional snapshot of recent on-screen lines; sinks without a ring return an empty list.
    virtual std::vector<std::string> tail(size_t n) const {
        (void)n;
        return {};
    }
};

namespace detail {

inline LogPort *&log_port_storage() {
    static LogPort *port = nullptr;
    return port;
}

}  // namespace detail

// Core avoids <atomic>/thread headers; __atomic builtins provide an acquire/release pointer slot
// for host Clang and webOS GCC ARMv7 builds.
inline void set_log_port(LogPort *port) {
    __atomic_store_n(&detail::log_port_storage(), port, __ATOMIC_RELEASE);
}

inline LogPort *log_port() { return __atomic_load_n(&detail::log_port_storage(), __ATOMIC_ACQUIRE); }

// Last n log lines (for on-screen diagnostics while connecting a session).
inline std::vector<std::string> log_tail(size_t n) {
    LogPort *port = log_port();
    return port ? port->tail(n) : std::vector<std::string>{};
}

inline bool &log_debug_slot() {
    static bool debug = false;
    return debug;
}

inline void set_log_debug(bool enabled) { log_debug_slot() = enabled; }
inline bool log_debug_enabled() { return log_debug_slot(); }

namespace detail {

template <typename T>
std::string arg_string(const T &v) {
    using D = typename std::decay<T>::type;
    if constexpr (std::is_same<D, std::string>::value) {
        return v;
    } else if constexpr (std::is_same<D, const char *>::value || std::is_same<D, char *>::value) {
        if constexpr (std::is_array<T>::value) return std::string(v);
        else return v ? std::string(v) : std::string("(null)");
    } else if constexpr (std::is_convertible<D, const char *>::value) {
        const char *p = v;
        return p ? std::string(p) : std::string("(null)");
    } else if constexpr (std::is_same<D, char>::value) {
        return std::string(1, v);
    } else if constexpr (std::is_arithmetic<D>::value) {
        return std::to_string(v);
    } else {
        return "?";
    }
}

template <typename T>
unsigned long long as_unsigned(const T &v) {
    if constexpr (std::is_arithmetic<T>::value) return static_cast<unsigned long long>(v);
    else return 0;
}

template <typename T>
long long as_signed(const T &v) {
    if constexpr (std::is_arithmetic<T>::value) return static_cast<long long>(v);
    else return 0;
}

template <typename T>
double as_double(const T &v) {
    if constexpr (std::is_arithmetic<T>::value) return static_cast<double>(v);
    else return 0;
}

inline std::string fixed_double(double value, int precision) {
    if (precision < 0) precision = 6;
    if (precision > 9) precision = 9;
    bool negative = value < 0;
    if (negative) value = -value;
    unsigned long long scale = 1;
    for (int i = 0; i < precision; i++) scale *= 10;
    unsigned long long whole = static_cast<unsigned long long>(value);
    double frac_d = (value - static_cast<double>(whole)) * static_cast<double>(scale);
    unsigned long long frac = static_cast<unsigned long long>(frac_d + 0.5);
    if (frac >= scale) {
        frac -= scale;
        whole += 1;
    }
    std::string out = std::string(negative ? "-" : "") + std::to_string(whole);
    if (precision > 0) {
        std::string f = std::to_string(frac);
        if (f.size() < static_cast<size_t>(precision))
            f = std::string(static_cast<size_t>(precision) - f.size(), '0') + f;
        out += "." + f;
    }
    return out;
}

inline std::string hex_string(unsigned long long value, bool upper) {
    if (value == 0) return "0";
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    while (value) {
        out.push_back(digits[value & 0xf]);
        value >>= 4;
    }
    for (size_t i = 0, j = out.size() - 1; i < j; i++, j--) std::swap(out[i], out[j]);
    return out;
}

template <typename T>
std::string format_arg(char spec, int width, int precision, bool left, bool zero_pad, const T &arg) {
    std::string text;
    if (spec == 's') {
        text = arg_string(arg);
        if (precision >= 0 && text.size() > static_cast<size_t>(precision))
            text.resize(static_cast<size_t>(precision));
    } else if (spec == 'c') {
        text = std::string(1, static_cast<char>(as_signed(arg)));
    } else if (spec == 'f') {
        text = fixed_double(as_double(arg), precision);
    } else if (spec == 'x' || spec == 'X') {
        text = hex_string(as_unsigned(arg), spec == 'X');
        if (precision > 0 && text.size() < static_cast<size_t>(precision))
            text = std::string(static_cast<size_t>(precision) - text.size(), '0') + text;
    } else if (spec == 'o') {
        unsigned long long v = as_unsigned(arg);
        if (v == 0) text = "0";
        while (v) {
            text.insert(text.begin(), static_cast<char>('0' + (v & 7)));
            v >>= 3;
        }
    } else if (std::is_signed<T>::value && !std::is_same<typename std::decay<T>::type, const char *>::value &&
               !std::is_same<typename std::decay<T>::type, char *>::value) {
        text = std::to_string(as_signed(arg));
        if (precision > 0 && text.size() < static_cast<size_t>(precision))
            text = std::string(static_cast<size_t>(precision) - text.size(), '0') + text;
    } else {
        text = std::to_string(as_unsigned(arg));
        if (precision > 0 && text.size() < static_cast<size_t>(precision))
            text = std::string(static_cast<size_t>(precision) - text.size(), '0') + text;
    }
    if (width > 0 && text.size() < static_cast<size_t>(width)) {
        char pad = (zero_pad && !left) ? '0' : ' ';
        std::string fill(static_cast<size_t>(width) - text.size(), pad);
        if (left) text += fill;
        else if (pad == '0' && !text.empty() && text[0] == '-') text = "-" + fill + text.substr(1);
        else text = fill + text;
    }
    return text;
}

template <typename Tuple, size_t I = 0>
bool append_arg(Tuple &tuple, size_t index, char spec, int width, int precision, bool left, bool zero_pad,
                std::string &out) {
    if constexpr (I < std::tuple_size<Tuple>::value) {
        if (index == I) {
            out += format_arg(spec, width, precision, left, zero_pad, std::get<I>(tuple));
            return true;
        }
        return append_arg<Tuple, I + 1>(tuple, index, spec, width, precision, left, zero_pad, out);
    } else {
        (void) tuple;
        (void) index;
        (void) spec;
        (void) width;
        (void) precision;
        (void) left;
        (void) zero_pad;
        (void) out;
        return false;
    }
}

template <typename... Args>
std::string format_log(const char *fmt, const Args &... args) {
    std::string out;
    if (!fmt) return out;
    std::tuple<const Args &...> tuple(args...);
    size_t next_arg = 0;
    const std::string f(fmt);
    for (size_t i = 0; i < f.size(); ++i) {
        if (f[i] != '%') {
            out.push_back(f[i]);
            continue;
        }
        if (i + 1 < f.size() && f[i + 1] == '%') {
            out.push_back('%');
            ++i;
            continue;
        }
        size_t j = i + 1;
        bool left = false, zero_pad = false;
        while (j < f.size() && (f[j] == '-' || f[j] == '+' || f[j] == ' ' || f[j] == '#' || f[j] == '0')) {
            if (f[j] == '-') left = true;
            if (f[j] == '0') zero_pad = true;
            ++j;
        }
        int width = 0;
        while (j < f.size() && f[j] >= '0' && f[j] <= '9') width = width * 10 + (f[j++] - '0');
        int precision = -1;
        if (j < f.size() && f[j] == '.') {
            ++j;
            precision = 0;
            while (j < f.size() && f[j] >= '0' && f[j] <= '9') precision = precision * 10 + (f[j++] - '0');
        }
        while (j < f.size() && (f[j] == 'l' || f[j] == 'h' || f[j] == 'z' || f[j] == 'j' || f[j] == 't')) ++j;
        if (j >= f.size()) break;
        char spec = f[j];
        if (spec == '%') {
            out.push_back('%');
        } else if (append_arg(tuple, next_arg++, spec, width, precision, left, zero_pad, out)) {
            // consumed
        }
        i = j;
    }
    return out;
}

}  // namespace detail

template <typename... Args>
inline void log_message(LogLevel level, const char *tag, const char *fmt, const Args &... args) {
    LogPort *port = log_port();
    if (!port) return;
    port->log(level, tag ? tag : "", detail::format_log(fmt, args...));
}

}  // namespace xs::ports

#define LOGI(tag, ...) ::xs::ports::log_message(::xs::ports::LogLevel::Info, tag, __VA_ARGS__)
#define LOGW(tag, ...) ::xs::ports::log_message(::xs::ports::LogLevel::Warn, tag, __VA_ARGS__)
#define LOGE(tag, ...) ::xs::ports::log_message(::xs::ports::LogLevel::Error, tag, __VA_ARGS__)
#define LOGD(tag, ...)                                                              \
    do {                                                                            \
        if (::xs::ports::log_debug_enabled())                                       \
            ::xs::ports::log_message(::xs::ports::LogLevel::Debug, tag, __VA_ARGS__); \
    } while (0)
