/**
 * @file   KeyMapper.h
 * @brief  核心输入类型 → libvterm 键码 / 修饰符映射。
 *
 * libvterm 使用 VTermKey 与 VTermModifier 表达键盘事件。本文件定义
 * 不依赖 Qt 的核心输入类型（Key / KeyModifier），并把它们映射到
 * libvterm。Qt 事件（QKeyEvent 等）到核心输入类型的翻译由门面层
 * （coreqt / TerminalCore facade）负责，核心层不感知 Qt。
 */
#pragma once
#include "core/CoreTypes.h"
#include "core/terminal/TerminalInput.h"

#include <vterm_keycodes.h>

#include <cstdint>

namespace KeyMapper {

/**
 * @brief 将核心 Key 转换为 VTermKey 枚举。
 * @param key 核心特殊键。
 * @param outKey 输出参数：对应的 VTermKey。
 * @return true 表示存在映射；false 表示该键无对应 VTermKey（应回退到字符输入路径）。
 */
bool keyToVTermKey(NovaTerm::Key key, VTermKey& outKey);

/**
 * @brief 将核心 KeyModifier 位标志转换为 VTermModifier 位掩码。
 */
VTermModifier modToVTermMod(NovaTerm::KeyModifier mod);

/**
 * @brief 将 Ctrl+<key> 组合转换为 ASCII 控制字符码点。
 *
 * @param baseCodepoint 未施加修饰的基础字符码点（如 'A' / '@' / '['）。
 *        ASCII 可打印区间的键码等于其码点，门面可直接传入 QKeyEvent::key()。
 * @param outCodepoint 输出参数：控制字符码点（如 'A' → 0x01）。
 * @return true 表示存在映射；false 表示该组合无对应控制字符。
 */
bool codepointToControlCharacter(uint32_t baseCodepoint, uint32_t& outCodepoint);

} // namespace KeyMapper
