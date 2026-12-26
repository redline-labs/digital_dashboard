// SPDX-License-Identifier: GPL-3.0-or-later
//
// A map as a sorted sequence, with the parts of std::map's interface a parsed
// file needs. std::map and std::flat_map are both unusable in a constant
// expression before C++26.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <stdexcept>
#include <utility>
#include <vector>

namespace text_parse
{

// Just enough of a vector, in place, for a map that has to outlive the constant
// evaluation that filled it.
template <typename T, size_t Capacity>
class InplaceVector
{
public:
    constexpr void push_back(T value)
    {
        if (size_ == Capacity)
        {
            throw std::length_error("InplaceVector is full");
        }
        items_[size_++] = std::move(value);
    }

    constexpr size_t size() const { return size_; }
    constexpr T* begin() { return items_.data(); }
    constexpr T* end() { return items_.data() + size_; }
    constexpr const T* begin() const { return items_.data(); }
    constexpr const T* end() const { return items_.data() + size_; }

private:
    std::array<T, Capacity> items_ {};
    size_t size_ { 0 };
};

// Inserting moves elements: a reference into the map does not survive the next
// operator[], unlike std::map's. Storage may be a std::span of const items, for
// a map that is only looked things up in.
template <typename Key, typename T, typename Storage = std::vector<std::pair<Key, T>>>
class FlatMap
{
public:
    constexpr FlatMap() = default;

    // Over items already sorted by key, with none repeated.
    constexpr explicit FlatMap(Storage sorted)
        : items_(std::move(sorted))
    {
    }

    constexpr auto begin() const { return items_.begin(); }
    constexpr auto end() const { return items_.end(); }
    constexpr size_t size() const { return items_.size(); }
    constexpr bool empty() const { return items_.size() == 0; }

    constexpr auto find(const Key& key) const
    {
        const auto it = lower_bound(items_, key);
        return it != items_.end() && it->first == key ? it : items_.end();
    }

    constexpr size_t count(const Key& key) const { return find(key) == end() ? 0 : 1; }
    constexpr bool contains(const Key& key) const { return find(key) != end(); }

    constexpr const T& at(const Key& key) const
    {
        const auto it = find(key);
        if (it == end())
        {
            throw std::out_of_range("FlatMap::at");
        }
        return it->second;
    }

    constexpr T& operator[](const Key& key)
    {
        const auto position = lower_bound(items_, key) - items_.begin();
        if (auto it = items_.begin() + position; it != items_.end() && it->first == key)
        {
            return it->second;
        }

        // Append, then walk it down. Files are written in key order, so this is
        // usually no walk at all.
        items_.push_back(std::pair<Key, T> { key, T {} });
        for (auto it = items_.end() - 1; it != items_.begin() + position; --it)
        {
            std::swap(*it, *(it - 1));
        }
        return (items_.begin() + position)->second;
    }

private:
    static constexpr auto lower_bound(auto& items, const Key& key)
    {
        return std::lower_bound(items.begin(), items.end(), key,
                                [](const auto& item, const Key& wanted)
                                { return item.first < wanted; });
    }

    Storage items_ {};
};

} // namespace text_parse
