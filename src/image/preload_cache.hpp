#pragma once

// LRU cache for preloaded nearby images in a directory.

#include <cstdint>
#include <list>
#include <optional>
#include <string>
#include <unordered_map>

#include "butil/str.hpp"
#include "butil/util.hpp"
#include "config.hpp"
#include "core/source.hpp"
#include "image/image_document.hpp"
#include "util/file.hpp"

namespace biv {

class PreloadCache {
public:
    explicit PreloadCache(std::size_t capacity = kPRELOAD_CACHE_CAPACITY) : m_capacity(capacity) {}

    [[nodiscard]] static bool should_preload(const ImageSource& src) {
        const auto* f = std::get_if<FileSource>(&src);
        if (!f)
            return false;
        const auto ext = butil::lower(path_to_utf8(f->path.extension()));
        if (butil::contains(kVIDEO_EXTENSIONS, ext))
            return false;
        const auto sz = file_size_of(f->path);
        return sz > 0 && sz <= kPRELOAD_MAX_BYTES;
    }

    [[nodiscard]] bool contains_fresh(const std::string& key, std::int64_t mtime_ticks) const {
        const auto it = m_index.find(key);
        return it != m_index.end() && it->second->mtime_ticks == mtime_ticks;
    }

    [[nodiscard]] std::optional<ImageDocument> get(const std::string& key, std::int64_t mtime_ticks) {
        const auto it = m_index.find(key);
        if (it == m_index.end())
            return std::nullopt;
        if (it->second->mtime_ticks != mtime_ticks) {
            m_entries.erase(it->second);
            m_index.erase(it);
            return std::nullopt;
        }
        m_entries.splice(m_entries.begin(), m_entries, it->second);
        return it->second->doc;
    }

    void put(std::string key, std::int64_t mtime_ticks, ImageDocument doc) {
        if (m_capacity == 0)
            return;
        if (const auto it = m_index.find(key); it != m_index.end()) {
            it->second->mtime_ticks = mtime_ticks;
            it->second->doc         = std::move(doc);
            m_entries.splice(m_entries.begin(), m_entries, it->second);
            return;
        }
        if (m_entries.size() >= m_capacity) {
            m_index.erase(m_entries.back().key);
            m_entries.pop_back();
        }
        m_entries.push_front(Entry{std::move(key), mtime_ticks, std::move(doc)});
        m_index[m_entries.front().key] = m_entries.begin();
    }

    void invalidate(const std::string& key) {
        if (const auto it = m_index.find(key); it != m_index.end()) {
            m_entries.erase(it->second);
            m_index.erase(it);
        }
    }

    void clear() {
        m_entries.clear();
        m_index.clear();
    }

private:
    struct Entry {
        std::string key;
        std::int64_t mtime_ticks = 0;
        ImageDocument doc;
    };

    std::size_t m_capacity;
    std::list<Entry> m_entries;
    std::unordered_map<std::string, std::list<Entry>::iterator> m_index;
};

}  // namespace biv
