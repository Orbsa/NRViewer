#pragma once

#include <cstdlib>
#include <format>
#include <iostream>
#include <string>
#include <string_view>

namespace nrviewer::log {

enum class Level { Debug = 0, Info = 1, Warn = 2, Error = 3 };

inline Level threshold = [] {
    if (const char* value = std::getenv("NRVIEWER_LOG"); value != nullptr) {
        std::string_view text(value);
        if (text == "debug") return Level::Debug;
        if (text == "warn") return Level::Warn;
        if (text == "error") return Level::Error;
    }
    return Level::Info;
}();

inline void emit(Level level, std::string_view message) {
    static constexpr const char* names[] = {"debug", "info", "warn", "error"};
    std::cerr << '[' << names[static_cast<int>(level)] << "] " << message << '\n';
}

template <class... Args>
void debug(std::format_string<Args...> format, Args&&... args) {
    if (static_cast<int>(threshold) <= static_cast<int>(Level::Debug)) {
        emit(Level::Debug, std::format(format, std::forward<Args>(args)...));
    }
}

template <class... Args>
void info(std::format_string<Args...> format, Args&&... args) {
    if (static_cast<int>(threshold) <= static_cast<int>(Level::Info)) {
        emit(Level::Info, std::format(format, std::forward<Args>(args)...));
    }
}

template <class... Args>
void warn(std::format_string<Args...> format, Args&&... args) {
    if (static_cast<int>(threshold) <= static_cast<int>(Level::Warn)) {
        emit(Level::Warn, std::format(format, std::forward<Args>(args)...));
    }
}

template <class... Args>
void error(std::format_string<Args...> format, Args&&... args) {
    emit(Level::Error, std::format(format, std::forward<Args>(args)...));
}

}  // namespace nrviewer::log
