#pragma once

// Reading files, for both frontends: running a file, searching a folder, and opening a file in a tab. Paths are
// UTF-8 wherever the code keeps them as text.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace fs = std::filesystem;

enum class LineEnding : uint8_t { LF, CRLF, CR };

// How a file was written, so saving writes it back the same way.
struct FileFormat {
    LineEnding newline = LineEnding::LF;
    bool bom = false;
};

// When a file was last written, in the system's clock ticks (100 ns on Windows), and its size in bytes. Together they change
// whenever anything writes the file. A file that isn't there has size -1.
struct FileStamp {
    int64_t write_time = 0;
    int64_t size = -1;
};

fs::path fs_path(std::string_view path);

// One call to the file system, which doesn't open the file. A folder counts as no file.
FileStamp read_file_stamp(const fs::path &path);

bool is_same_file_stamp(FileStamp a, FileStamp b);

// Reads a whole file into bytes.
bool read_file(const fs::path &path, std::string &bytes);

// Decodes a file's UTF-8 bytes into units the way the editor keeps text: without the byte order mark, and with every
// line break as '\n'. units must have room for bytes.size() units, which is always enough. Returns false for bytes
// that aren't UTF-8 text: a sequence UTF-8 doesn't allow, or a NUL. format gets the byte order mark and the first
// line break, which decides the file's line endings.
bool decode_text_file(std::string_view bytes, char16_t *units, size_t &unit_count, FileFormat &format);
