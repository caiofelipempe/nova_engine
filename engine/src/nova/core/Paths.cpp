#include "nova/core/Paths.h"

#include <fstream>
#include <system_error>

namespace nova {

namespace {
std::string bytesOf(const std::u8string& s) { return {s.begin(), s.end()}; }
} // namespace

std::string pathToUtf8(const std::filesystem::path& path) { return bytesOf(path.u8string()); }
std::string genericPathToUtf8(const std::filesystem::path& path) { return bytesOf(path.generic_u8string()); }
std::filesystem::path pathFromUtf8(std::string_view text) { return std::filesystem::path(std::u8string(text.begin(), text.end())); }

bool writeFileWhole(const std::filesystem::path& path, std::string_view text, std::string* error) {
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    std::error_code ec, ignored;
    bool ok = false;
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.close(); // flushes: a full disk shows here
        ok = !out.fail();
    }
    if (ok) {
        std::filesystem::rename(temporary, path, ec); // replaces the file
        ok = !ec;
    }
    if (ok) return true;
    std::filesystem::remove(temporary, ignored);
    if (error) *error = "cannot write " + pathToUtf8(path);
    return false;
}

} // namespace nova
