#pragma once
#include "shortcut_keys.hpp"

namespace okuread::prototype
{
enum class ShortcutError { none, invalid, duplicate, unavailable, save_failed };
struct ShortcutChange
{
    ShortcutError error{};
    unsigned bit{}, registered{};
};

// OS registration IDs identify owned chords, not commands. This allows a
// reset to reuse already-owned chords even when two actions have traded keys.
// The injected operations keep the transaction testable without global input.
class ShortcutRegistration
{
  public:
    template<class Acquire>
    void start(const ShortcutSet &keys, Acquire acquire)
    {
        for (unsigned i = 0; i < shortcut_count; ++i)
            if (acquire(i + 1, keys[i]))
                ids_[i] = i + 1;
    }
    template<class Release>
    void stop(Release release)
    {
        for (const auto id : ids_)
            if (id) release(id);
        ids_ = {};
    }
    [[nodiscard]] unsigned mask() const noexcept
    {
        unsigned result{};
        for (unsigned i = 0; i < shortcut_count; ++i)
            if (ids_[i]) result |= 1U << i;
        return result;
    }
    [[nodiscard]] std::optional<unsigned> action(unsigned id) const noexcept
    {
        if (id)
            for (unsigned i = 0; i < shortcut_count; ++i)
                if (ids_[i] == id) return i;
        return {};
    }

    // Apply retries the selected key, even when unchanged. A different
    // unavailable key must not block the edit. Reset retries every default.
    template<class Acquire, class Release, class Save>
    [[nodiscard]] ShortcutChange change(const ShortcutSet &current, const ShortcutSet &next,
                                        std::optional<unsigned> selected, Acquire acquire, Release release, Save save)
    {
        for (unsigned i = 0; i < shortcut_count; ++i)
        {
            if (!next[i].allowed()) return {ShortcutError::invalid, i, mask()};
            for (unsigned j = 0; j < i; ++j)
                if (next[i] == next[j])
                    return {ShortcutError::duplicate, selected == j ? i : j, mask()};
        }
        Ids staged{};
        const auto release_difference = [&](const Ids &from, const Ids &keep) {
            for (const auto id : from)
                if (id && !contains(keep, id)) release(id);
        };
        for (unsigned i = 0; i < shortcut_count; ++i)
        {
            if (selected && i != *selected && current[i] == next[i])
            {
                staged[i] = ids_[i];
                continue;
            }
            for (unsigned j = 0; j < shortcut_count; ++j)
                if (current[j] == next[i]) staged[i] = ids_[j];
            if (staged[i]) continue;

            unsigned id = 1;
            while (contains(ids_, id) || contains(staged, id)) ++id;
            if (!acquire(id, next[i]))
            {
                release_difference(staged, ids_);
                return {ShortcutError::unavailable, i, mask()};
            }
            staged[i] = id;
        }
        if (next != current && !save())
        {
            release_difference(staged, ids_);
            return {ShortcutError::save_failed, 0, mask()};
        }
        release_difference(ids_, staged);
        ids_ = staged;
        return {ShortcutError::none, 0, mask()};
    }

  private:
    using Ids = std::array<unsigned, shortcut_count>;
    static bool contains(const Ids &ids, unsigned id) noexcept
    {
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    }
    Ids ids_{};
};
} // namespace okuread::prototype
