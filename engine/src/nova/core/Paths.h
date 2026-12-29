#pragma once

/// @file
/// @brief Paths as UTF-8 text, and files written whole.

#include <filesystem>
#include <string>
#include <string_view>

namespace nova {

/// @brief A path as UTF-8 text: for names, logs, ImGui and JSON. `path::string()` gives the system
///        code page on Windows ("é" is not valid UTF-8 there) and throws for characters outside it.
std::string pathToUtf8(const std::filesystem::path& path);

/// @brief Same as pathToUtf8(), with `/` between folders on every platform.
std::string genericPathToUtf8(const std::filesystem::path& path);

/// @brief A path from UTF-8 text (typed in ImGui, a name of the scene).
std::filesystem::path pathFromUtf8(std::string_view text);

/// @brief Replaces a file with `text`, whole or not at all: it is written beside the file, then renamed
///        over it. If anything fails (disk full, no permission), the previous file stays as it was.
/// @return False if it could not be written, with the reason in `error` (if given).
bool writeFileWhole(const std::filesystem::path& path, std::string_view text, std::string* error = nullptr);

} // namespace nova
