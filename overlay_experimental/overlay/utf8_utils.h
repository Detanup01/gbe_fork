#ifndef __INCLUDED_UTF8_UTILS_H__
#define __INCLUDED_UTF8_UTILS_H__

#include <cstddef>
#include <string>

namespace utf8_utils {

inline bool is_continuation_byte(unsigned char c)
{
    return (c & 0xC0) == 0x80;
}

// Returns the length of the longest valid UTF-8 prefix that fits within max_bytes.
inline size_t safe_truncate_length(const std::string& value, size_t max_bytes)
{
    if (value.empty() || max_bytes == 0) return 0;

    size_t pos = 0;
    size_t last_complete = 0;
    while (pos < value.size()) {
        unsigned char c = static_cast<unsigned char>(value[pos]);
        size_t len = 0;
        unsigned char second_min = 0x80;
        unsigned char second_max = 0xBF;

        if (c < 0x80) {
            len = 1;
        } else if (c >= 0xC2 && c <= 0xDF) {
            len = 2;
        } else if (c == 0xE0) {
            len = 3;
            second_min = 0xA0;
        } else if (c >= 0xE1 && c <= 0xEC) {
            len = 3;
        } else if (c == 0xED) {
            len = 3;
            second_max = 0x9F;
        } else if (c >= 0xEE && c <= 0xEF) {
            len = 3;
        } else if (c == 0xF0) {
            len = 4;
            second_min = 0x90;
        } else if (c >= 0xF1 && c <= 0xF3) {
            len = 4;
        } else if (c == 0xF4) {
            len = 4;
            second_max = 0x8F;
        } else {
            // invalid lead byte: skip a single byte so the caller can keep scanning
            ++pos;
            if (pos <= max_bytes) last_complete = pos;
            continue;
        }

        if (pos + len > value.size() || pos + len > max_bytes) {
            break;
        }

        unsigned char c1 = static_cast<unsigned char>(value[pos + 1]);
        if (len >= 2 && (c1 < second_min || c1 > second_max)) {
            ++pos;
            continue;
        }
        bool valid = true;
        for (size_t i = 2; i < len; ++i) {
            if (!is_continuation_byte(static_cast<unsigned char>(value[pos + i]))) {
                valid = false;
                break;
            }
        }
        if (!valid) {
            ++pos;
            continue;
        }

        pos += len;
        last_complete = pos;
    }
    return last_complete;
}

inline std::string sanitize(const std::string& value)
{
    std::string out;
    out.reserve(value.size());
    const char replacement[] = "\xEF\xBF\xBD";

    size_t pos = 0;
    while (pos < value.size()) {
        unsigned char c = static_cast<unsigned char>(value[pos]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++pos;
            continue;
        }

        size_t len = 0;
        unsigned char second_min = 0x80;
        unsigned char second_max = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) {
            len = 2;
        } else if (c == 0xE0) {
            len = 3;
            second_min = 0xA0;
        } else if (c >= 0xE1 && c <= 0xEC) {
            len = 3;
        } else if (c == 0xED) {
            len = 3;
            second_max = 0x9F;
        } else if (c >= 0xEE && c <= 0xEF) {
            len = 3;
        } else if (c == 0xF0) {
            len = 4;
            second_min = 0x90;
        } else if (c >= 0xF1 && c <= 0xF3) {
            len = 4;
        } else if (c == 0xF4) {
            len = 4;
            second_max = 0x8F;
        } else {
            out.append(replacement, 3);
            ++pos;
            continue;
        }

        if (pos + len > value.size()) {
            out.append(replacement, 3);
            ++pos;
            continue;
        }

        unsigned char c1 = static_cast<unsigned char>(value[pos + 1]);
        if (len >= 2 && (c1 < second_min || c1 > second_max)) {
            out.append(replacement, 3);
            ++pos;
            continue;
        }
        bool valid = true;
        for (size_t i = 2; i < len; ++i) {
            if (!is_continuation_byte(static_cast<unsigned char>(value[pos + i]))) {
                valid = false;
                break;
            }
        }
        if (!valid) {
            out.append(replacement, 3);
            ++pos;
            continue;
        }

        out.append(value, pos, len);
        pos += len;
    }
    return out;
}

inline void sanitize_inplace(std::string& value)
{
    value = sanitize(value);
}

inline std::string truncate(const std::string& value, size_t max_bytes)
{
    std::string clean = sanitize(value);
    clean.resize(safe_truncate_length(clean, max_bytes));
    return clean;
}

inline void truncate_inplace(std::string& value, size_t max_bytes)
{
    value = truncate(value, max_bytes);
}

} // namespace utf8_utils

#endif // __INCLUDED_UTF8_UTILS_H__
