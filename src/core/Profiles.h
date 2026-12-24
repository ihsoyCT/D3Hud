// Profiles: whole setups the user keeps next to d3hud.ini, as d3hud.<name>.ini. Names are UTF-8 (the program itself only
// writes plain ASCII ones, but the files can be renamed or copied in Explorer). Pure logic apart from listing the folder.
#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "Paths.h"

namespace d3hud {

inline std::filesystem::path ProfilePath(const std::filesystem::path& dir, const std::string& name) {
    return dir / FromUtf8("d3hud." + name + ".ini");
}

// The profile a file holds; empty when it is none ("d3hud.ini" itself, "d3hud_drops.csv").
inline std::string ProfileName(const std::filesystem::path& file) {
    constexpr std::string_view head = "d3hud.", tail = ".ini";
    const std::string name = Utf8(file.filename());
    if (name.size() <= head.size() + tail.size() || !name.starts_with(head) || !name.ends_with(tail)) return {};
    return name.substr(head.size(), name.size() - head.size() - tail.size());
}

// What is left of a typed name: letters, digits, - and _.
inline std::string CleanProfileName(std::string_view typed) {
    std::string name;
    for (const char c : typed)
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') name += c;
    return name;
}

inline std::vector<std::string> ListProfiles(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (std::string name = ProfileName(it->path()); !name.empty()) names.push_back(std::move(name));
    std::sort(names.begin(), names.end());
    return names;
}

}  // namespace d3hud
