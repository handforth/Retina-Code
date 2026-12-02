// Reading files, for both frontends. See Files.hpp.

#include "Files.hpp"

#include <fstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

fs::path fs_path(std::string_view path)
{
    return fs::path(std::u8string_view(reinterpret_cast<const char8_t *>(path.data()), path.size()));
}

// On Windows, GetFileAttributesExW answers by path without opening the file, half the time of std::filesystem's two
// calls. Elsewhere directory_entry asks the system once.
FileStamp read_file_stamp(const fs::path &path)
{
    FileStamp stamp;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return stamp;

    stamp.write_time = int64_t((uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime);
    stamp.size = int64_t((uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow);
#else
    std::error_code error;
    fs::directory_entry entry(path, error);
    if (error || !entry.is_regular_file(error))
        return stamp;

    uintmax_t size = entry.file_size(error);
    fs::file_time_type write_time = entry.last_write_time(error);
    if (error)
        return FileStamp();

    stamp.write_time = int64_t(write_time.time_since_epoch().count());
    stamp.size = int64_t(size);
#endif
    return stamp;
}

bool is_same_file_stamp(FileStamp a, FileStamp b)
{
    return a.write_time == b.write_time && a.size == b.size;
}

bool read_file(const fs::path &path, std::string &bytes)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    file.seekg(0, std::ios::end);
    std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (size < 0)
        return false;
    bytes.resize(size_t(size));
    file.read(bytes.data(), size);
    return bool(file);
}

// The line breaks the editor turns into '\n' are CRLF, CR, the paragraph separator, and U+FDD0 and U+FDD1, which Qt's
// documents break lines at. The first CR or LF decides the file's line endings, as saving writes them.
bool decode_text_file(std::string_view bytes, char16_t *units, size_t &unit_count, FileFormat &format)
{
    const unsigned char *at = reinterpret_cast<const unsigned char *>(bytes.data());
    const unsigned char *end = at + bytes.size();
    char16_t *out = units;

    format.bom = bytes.starts_with("\xEF\xBB\xBF");
    if (format.bom)
        at += 3;
    format.newline = LineEnding::LF;
    bool found_line_break = false;

    while (at < end) {
        unsigned byte = *at;

        // ASCII.
        if (byte < 0x80) {
            if (byte == 0)
                return false;

            if (byte == '\r') {
                bool is_crlf = at + 1 < end && at[1] == '\n';
                if (!found_line_break)
                    format.newline = is_crlf ? LineEnding::CRLF : LineEnding::CR;
                found_line_break = true;
                *out++ = u'\n';
                at += is_crlf ? 2 : 1;
                continue;
            }

            found_line_break = found_line_break || byte == '\n';
            *out++ = char16_t(byte);
            at += 1;
            continue;
        }

        // A sequence of two to four bytes. The first byte gives its length, and the range its second byte must be in
        // rules out overlong forms, surrogates, and code points past U+10FFFF.
        size_t length;
        uint32_t scalar;
        unsigned lowest = 0x80, highest = 0xBF;
        if (byte >= 0xC2 && byte <= 0xDF) {
            length = 2;
            scalar = byte & 0x1F;
        } else if (byte >= 0xE0 && byte <= 0xEF) {
            length = 3;
            scalar = byte & 0x0F;
            lowest = byte == 0xE0 ? 0xA0 : 0x80;
            highest = byte == 0xED ? 0x9F : 0xBF;
        } else if (byte >= 0xF0 && byte <= 0xF4) {
            length = 4;
            scalar = byte & 0x07;
            lowest = byte == 0xF0 ? 0x90 : 0x80;
            highest = byte == 0xF4 ? 0x8F : 0xBF;
        } else {
            return false;
        }
        if (size_t(end - at) < length || at[1] < lowest || at[1] > highest)
            return false;
        scalar = scalar << 6 | (at[1] & 0x3F);
        for (size_t index = 2; index < length; ++index) {
            if ((at[index] & 0xC0) != 0x80)
                return false;
            scalar = scalar << 6 | (at[index] & 0x3F);
        }
        at += length;

        if (scalar >= 0x10000) {
            *out++ = char16_t(0xD800 + ((scalar - 0x10000) >> 10));
            *out++ = char16_t(0xDC00 + ((scalar - 0x10000) & 0x3FF));
        } else if (scalar == 0x2029 || scalar == 0xFDD0 || scalar == 0xFDD1) {
            *out++ = u'\n';
        } else {
            *out++ = char16_t(scalar);
        }
    }

    unit_count = size_t(out - units);
    return true;
}
