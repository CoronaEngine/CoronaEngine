#pragma once

#include <string>
#include <string_view>

// Use the same exact URL before and after Chromium canonicalizes a data document.
inline std::string html_test_page(std::string_view html) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string url = "data:text/html,";
    for (const unsigned char c : html) {
        url += '%';
        url += hex[c >> 4];
        url += hex[c & 15];
    }
    return url;
}
