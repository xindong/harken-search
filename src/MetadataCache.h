#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <utility>

namespace harken {

// Estimates owned storage for the live entries. Inline string storage is already
// included in sizeof(value_type). Allocator bookkeeping and unused buckets are
// outside this estimate.
inline std::size_t CachedStringStorage(const std::string& value) {
    static const auto inlineCapacity = std::string{}.capacity();
    return value.capacity() > inlineCapacity ? value.capacity() + 1 : 0;
}

inline std::size_t CachedTagStorage(const std::unordered_map<std::string, std::string>& tags) {
    std::size_t bytes = 0;
    for (const auto& [key, value] : tags) {
        bytes += sizeof(std::unordered_map<std::string, std::string>::value_type);
        bytes += CachedStringStorage(key) + CachedStringStorage(value);
    }
    return bytes;
}

// Measures the existing cache as it changes. Reading the total never walks the
// map or changes cache policy, even when the browser has a large directory open.
template <typename T, typename DynamicStorage>
class MetadataCache {
    using Entries = std::unordered_map<std::string, T>;
public:
    using const_iterator = typename Entries::const_iterator;

    MetadataCache() = default;
    MetadataCache(const MetadataCache&) = delete;
    MetadataCache& operator=(const MetadataCache&) = delete;

    void insert_or_assign(const std::string& key, T&& value) {
        const auto found = entries_.find(key);
        const auto previous = found == entries_.end() ? 0 : EntryStorage(*found);
        const auto it = entries_.insert_or_assign(key, std::move(value)).first;
        bytes_ = bytes_ - previous + EntryStorage(*it);
    }

    const_iterator find(const std::string& key) const { return entries_.find(key); }
    const_iterator end() const { return entries_.end(); }
    std::size_t count(const std::string& key) const { return entries_.count(key); }

    void erase(const std::string& key) {
        const auto it = find(key);
        if (it != end()) erase(it);
    }

    void erase(const_iterator it) {
        bytes_ -= EntryStorage(*it);
        entries_.erase(it);
    }

    void clear() {
        entries_.clear();
        bytes_ = 0;
    }

    std::size_t bytes() const { return bytes_; }

private:
    static std::size_t EntryStorage(const typename Entries::value_type& entry) {
        return sizeof(entry) + CachedStringStorage(entry.first) + DynamicStorage{}(entry.second);
    }

    Entries entries_;
    std::size_t bytes_ = 0;
};

}
