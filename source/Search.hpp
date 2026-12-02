#pragma once

// Searching a folder, for both frontends: every text file in it and in the folders inside it, read the way a tab
// opens a file, and the matches in each, with where they are and a preview of their line. search_job() does it on a
// thread of its own. Results come in a file at a time, already in order: in each folder its files sorted by name,
// then its folders.
//
// The frontend supplies two functions. find_search_matches() finds the query's matches in one file's text with the
// frontend's own matcher. notify_search_results() tells the frontend's thread that the job has new results.

#include "Files.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

static const uint32_t MAX_SEARCH_MATCHES = 5000;                   // the search stops after this many
static const uintmax_t MAX_SEARCH_FILE_SIZE = 16 * 1024 * 1024;    // larger files are left out

// A file with matches. Its path is relative to the folder searched, with '/' between names.
struct SearchFile {
    uint32_t path_start, path_length;      // in SearchJob::text
    uint32_t first_match, match_count;     // in SearchJob::matches
};

// Lines and columns count from 0, columns in UTF-16 units. The preview is part of the match's line, with "…" where
// it was cut, and the emphasis is where the match is in it.
struct SearchMatch {
    uint32_t line, column, length;
    uint32_t preview_start;                // in SearchJob::text
    uint16_t preview_length;
    uint16_t emphasis_start, emphasis_length;
};

// What find_search_matches() finds: the UTF-16 units [start, end) of a file's text.
struct SearchRange {
    uint32_t start, end;
};

// A file open in the editor with unsaved changes, whose text the search reads instead of the file's.
struct SearchOpenText {
    fs::path path;                         // starting with SearchJob::folder as it's spelled there
    uint32_t units_start, unit_count;      // in SearchJob::open_units
};

struct SearchJob {
    // What to search, which the frontend sets before the job starts.
    std::string folder;                    // UTF-8, with its letters' case as the file system has it
    std::vector<SearchOpenText> open_texts;
    std::vector<char16_t> open_units;
    const void *matcher;                   // the frontend's compiled query, for find_search_matches()
    void *frontend;                        // the frontend's, for notify_search_results()

    // Shared with the frontend's thread, under mutex.
    std::mutex mutex;
    std::vector<SearchFile> files;
    std::vector<SearchMatch> matches;
    std::vector<char16_t> text;            // every file's path and every match's preview
    bool is_limited;                       // the search stopped at MAX_SEARCH_MATCHES
    bool finished;                         // the job has returned
    bool notified;                         // notify_search_results() was called, and the frontend hasn't looked since
    std::atomic_bool stop;
};

// Searches job.folder. The frontend makes the job with new SearchJob(), sets what to search, runs this on a thread,
// and sets job.stop to end it early.
void search_job(SearchJob &job);

// The frontend's: appends the matches in text to found, in order, at most limit of them. It can end early once
// job.stop is set.
void find_search_matches(SearchJob &job, std::u16string_view text, uint32_t limit, std::vector<SearchRange> &found);

// The frontend's: called from the job's thread, under job.mutex, when results come in and job.notified was false.
void notify_search_results(SearchJob &job);
