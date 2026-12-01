// Searching a folder, for both frontends. See Search.hpp.

#include "Search.hpp"

#include <algorithm>
#include <cstring>

static const uint32_t PREVIEW_UNITS = 160;           // the most of a line a preview shows
static const uint32_t PREVIEW_UNITS_BEFORE = 24;     // the most of it before the match

// Whether name, the characters of a path's last part, starts with the ASCII text. A path's characters are wchar_t on
// Windows and char elsewhere.
static bool name_starts_with(const fs::path::value_type *name, size_t length, const char *text)
{
    for (size_t index = 0; text[index]; ++index) {
        if (index == length || name[index] != fs::path::value_type(text[index]))
            return false;
    }
    return true;
}

// Whether the search leaves out a file or folder by its name: version control's, dependencies', build outputs and
// caches, and the drafts the editor writes next to a file while it runs it.
static bool is_skipped_search_name(const fs::path &path)
{
    static const char *const SKIPPED_NAMES[] = {
        ".git", ".hg", ".svn", "node_modules", "target", "build", "dist", "out", ".venv", "__pycache__",
        "zig-cache", ".zig-cache", "zig-out", ".DS_Store",
    };

    const fs::path::string_type &native = path.native();
    size_t name_start = native.size();
    while (name_start > 0 && native[name_start - 1] != '/' && native[name_start - 1] != fs::path::preferred_separator)
        --name_start;
    const fs::path::value_type *name = native.data() + name_start;
    size_t name_length = native.size() - name_start;

    for (const char *skipped : SKIPPED_NAMES) {
        if (name_length == strlen(skipped) && name_starts_with(name, name_length, skipped))
            return true;
    }
    return name_starts_with(name, name_length, ".retina-code-");
}

// Whether a folder's entry sorts before another in it: by name, ignoring the case of ASCII letters.
static bool search_entry_before(const fs::directory_entry &a, const fs::directory_entry &b)
{
    const fs::path::string_type &first = a.path().native();
    const fs::path::string_type &second = b.path().native();
    size_t length = std::min(first.size(), second.size());
    for (size_t index = 0; index < length; ++index) {
        fs::path::value_type x = first[index], y = second[index];
        x = x >= 'A' && x <= 'Z' ? fs::path::value_type(x - 'A' + 'a') : x;
        y = y >= 'A' && y <= 'Z' ? fs::path::value_type(y - 'A' + 'a') : y;
        if (x != y)
            return x < y;
    }
    return first.size() < second.size();
}

// Adds a file and the first of its matches that fit under MAX_SEARCH_MATCHES to the results, with a preview of each
// match's line. path_prefix_length is how much of the path is the searched folder's.
static void add_file_results(SearchJob &job, const fs::path &path, size_t path_prefix_length, std::u16string_view text,
                             const std::vector<SearchRange> &found)
{
    std::u16string full_path = path.generic_u16string();

    std::lock_guard lock(job.mutex);
    size_t room = MAX_SEARCH_MATCHES - job.matches.size();
    size_t count = std::min(found.size(), room);
    job.is_limited = found.size() > room;

    if (count > 0) {
        SearchFile file;
        file.path_start = uint32_t(job.text.size());
        file.path_length = uint32_t(full_path.size() - path_prefix_length);
        file.first_match = uint32_t(job.matches.size());
        file.match_count = uint32_t(count);
        job.text.insert(job.text.end(), full_path.begin() + path_prefix_length, full_path.end());
        job.files.push_back(file);
    }

    uint32_t line = 0, line_start = 0, scanned = 0;
    for (size_t index = 0; index < count; ++index) {
        SearchRange range = found[index];

        // The lines before the match, counted on from the last match's.
        for (; scanned < range.start; ++scanned) {
            if (text[scanned] == u'\n') {
                line += 1;
                line_start = scanned + 1;
            }
        }

        // The preview starts a little before the match, past any indentation, and ends at the line's end or
        // PREVIEW_UNITS on, never inside a surrogate pair. Looking for the line's end stops there too, so a long line
        // isn't scanned again for each match in it.
        uint32_t start = range.start - std::min(range.start - line_start, PREVIEW_UNITS_BEFORE);
        bool is_cut_before = start > line_start;
        while (start < range.start && (text[start] == u' ' || text[start] == u'\t'))
            ++start;
        if (start < range.start && text[start] >= 0xDC00 && text[start] <= 0xDFFF)
            ++start;
        uint32_t limit = std::min(uint32_t(text.size()), start + PREVIEW_UNITS);
        uint32_t end = range.start;
        while (end < limit && text[end] != u'\n')
            ++end;
        bool is_cut_after = end < text.size() && text[end] != u'\n';
        if (is_cut_after && end > range.start && text[end - 1] >= 0xD800 && text[end - 1] <= 0xDBFF)
            --end;

        SearchMatch match;
        match.line = line;
        match.column = range.start - line_start;
        match.length = range.end - range.start;
        match.preview_start = uint32_t(job.text.size());
        if (is_cut_before)
            job.text.push_back(u'…');
        match.emphasis_start = uint16_t(job.text.size() - match.preview_start + (range.start - start));
        match.emphasis_length = uint16_t(std::min(range.end, end) - range.start);
        for (uint32_t at = start; at < end; ++at)
            job.text.push_back(text[at] == u'\t' ? u' ' : text[at]);
        if (is_cut_after)
            job.text.push_back(u'…');
        match.preview_length = uint16_t(job.text.size() - match.preview_start);
        job.matches.push_back(match);
    }

    if (!job.notified) {
        job.notified = true;
        notify_search_results(job);
    }
}

void search_job(SearchJob &job)
{
    std::vector<fs::path> folders;               // the folders left to search, the next one last
    std::vector<fs::directory_entry> entries;    // the files and folders in the folder being searched
    std::string bytes;                           // a file as read
    std::vector<char16_t> units;                 // and decoded
    std::vector<SearchRange> found;

    // The results' paths start after the searched folder's.
    folders.push_back(fs_path(job.folder));
    std::u16string folder_path = folders[0].generic_u16string();
    size_t path_prefix_length = folder_path.size() + (folder_path.ends_with(u'/') ? 0 : 1);

    while (!folders.empty() && !job.stop && !job.is_limited) {
        // The folder's files and folders, sorted by name, leaving out links and the names the search skips.
        fs::path folder = std::move(folders.back());
        folders.pop_back();
        entries.clear();
        std::error_code error;
        fs::directory_iterator entry(folder, fs::directory_options::skip_permission_denied, error);
        for (; !error && entry != fs::directory_iterator(); entry.increment(error)) {
            fs::file_type type = entry->symlink_status(error).type();
            if ((type == fs::file_type::regular || type == fs::file_type::directory) && !is_skipped_search_name(entry->path()))
                entries.push_back(*entry);
        }
        std::sort(entries.begin(), entries.end(), search_entry_before);

        // Its folders are searched next, in order, after its files.
        for (size_t index = entries.size(); index-- > 0;) {
            if (entries[index].is_directory(error))
                folders.push_back(entries[index].path());
        }

        for (const fs::directory_entry &file : entries) {
            if (job.stop || job.is_limited)
                break;
            if (file.is_directory(error))
                continue;

            // The text: an open tab's, or the file's when it's UTF-8 text no larger than the search reads.
            std::u16string_view text;
            bool is_open = false;
            for (const SearchOpenText &open : job.open_texts) {
                if (open.path == file.path()) {
                    text = std::u16string_view(job.open_units.data() + open.units_start, open.unit_count);
                    is_open = true;
                    break;
                }
            }
            if (!is_open) {
                uintmax_t size = file.file_size(error);
                if (error || size > MAX_SEARCH_FILE_SIZE || !read_file(file.path(), bytes))
                    continue;
                if (units.size() < bytes.size())
                    units.resize(bytes.size());
                size_t unit_count;
                FileFormat format;
                if (!decode_text_file(bytes, units.data(), unit_count, format))
                    continue;
                text = std::u16string_view(units.data(), unit_count);
            }

            // One match more than fits tells whether the search stops here.
            found.clear();
            uint32_t room = MAX_SEARCH_MATCHES - uint32_t(job.matches.size());
            find_search_matches(job, text, room + 1, found);
            if (!found.empty())
                add_file_results(job, file.path(), path_prefix_length, text, found);
        }
    }

    std::lock_guard lock(job.mutex);
    job.finished = true;
    if (!job.notified) {
        job.notified = true;
        notify_search_results(job);
    }
}
