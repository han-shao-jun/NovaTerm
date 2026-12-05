/**
 * @file   TerminalStateCache.h
 * @brief  有界 revision 日志缓存与重复文本过滤。
 */
#pragma once

#include "core/terminal/TerminalState.h"
#include "TerminalStateFilter.h"

#include <algorithm>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_set>

class TerminalStateCache final
{
public:
    TerminalStateCache() { _seen.reserve(MaxLines + 1); }
    TerminalStateCache(const TerminalStateCache&) = delete;
    TerminalStateCache& operator=(const TerminalStateCache&) = delete;

    struct Entry
    {
        NovaTerm::u64 revision;
        std::string text;
    };

    void append(NovaTerm::u64 revision, const std::string& text)
    {
        if (!TerminalStateFilter::meaningful(text) || text.size() > MaxBytes)
            return;
        if (_seen.find(text) != _seen.end()) {
            ++_duplicates;
            return;
        }
        // std::deque 尾插不会使已有元素引用失效，_seen 直接借用元素正文避免二次拷贝。
        _entries.push_back({revision, text});
        try {
            _seen.insert(_entries.back().text);
        } catch (...) {
            _entries.pop_back();
            throw;
        }
        _bytes += text.size();
        while (_entries.size() > MaxLines || _bytes > MaxBytes)
            evictOldest();
    }

    void clear()
    {
        _seen.clear();
        _entries.clear();
        _bytes = 0;
        _floor = 0;
        _duplicates = 0;
    }

    [[nodiscard]] const std::deque<Entry>& entries() const { return _entries; }
    [[nodiscard]] NovaTerm::u64 floor() const { return _floor; }
    [[nodiscard]] NovaTerm::u64 duplicates() const { return _duplicates; }

    static constexpr std::size_t MaxBytes = NovaTerm::TerminalState::MaxBytes;
    static constexpr std::size_t MaxLines = NovaTerm::TerminalState::MaxLines;

private:
    void evictOldest()
    {
        // 必须先从借用索引中移除，再弹出 deque 首元素。
        const Entry& oldest = _entries.front();
        _floor = std::max(_floor, oldest.revision);
        _bytes -= oldest.text.size();
        _seen.erase(oldest.text);
        _entries.pop_front();
    }

    std::deque<Entry> _entries;
    std::unordered_set<std::string_view> _seen;
    std::size_t _bytes{0};
    NovaTerm::u64 _floor{0};
    NovaTerm::u64 _duplicates{0};
};
