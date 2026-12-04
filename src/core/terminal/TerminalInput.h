#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace NovaTerm {
// 非文本特殊键，不依赖 Qt 或 libvterm。文本字符作为码点经字符输入路径处理。
enum class Key : std::uint8_t {
    None,
    Enter,
    Tab,
    Backspace,
    Escape,
    Up,
    Down,
    Left,
    Right,
    Insert,
    Delete,
    Home,
    End,
    PageUp,
    PageDown,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
};

// 兼容既有命名，避免双份键码枚举漂移。
using InputKey = Key;

// 键盘修饰符位标志（Shift=1, Alt=2, Ctrl=4），不依赖 Qt 或 libvterm。
enum class KeyModifier : std::uint8_t {
    None = 0,
    Shift = 1 << 0,
    Alt = 1 << 1,
    Ctrl = 1 << 2,
};

inline KeyModifier operator|(KeyModifier a, KeyModifier b)
{
    return KeyModifier(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

inline KeyModifier& operator|=(KeyModifier& a, KeyModifier b)
{
    a = a | b;
    return a;
}

inline bool hasModifier(KeyModifier set, KeyModifier flag)
{
    return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(flag)) != 0;
}

struct TerminalInputAction {
    enum class Kind { Text, Key, Paste, Bytes };
    Kind kind{Kind::Text};
    std::string text;
    InputKey key{InputKey::None};
    unsigned modifiers{0}; // Shift=1, Alt=2, Ctrl=4, independent of Qt/libvterm.
};
} // namespace NovaTerm
