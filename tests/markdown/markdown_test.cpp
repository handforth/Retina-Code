// The Markdown parser against the CommonMark 0.31.2 spec's 652 examples and the GitHub spec's extension examples:
// each example's Markdown is parsed, written as HTML the way cmark and cmark-gfm write it, and compared with the
// spec's HTML. The HTML writer is here, not in the editor, which never makes HTML.
//
//   markdown_test spec <spec.json> <gfm-spec.txt> [example]    prints each failure and a count per section
//   markdown_test extra                                        our own examples: alerts, emoji, footnotes and more
//   markdown_test speed <spec.json>                            times parsing the examples repeated to 1 MB
//   markdown_test speed-file <file.md>                         times parsing a file repeated to 1 MB
//   markdown_test profile <spec.json>                          where the speed test's time goes, by function
//   markdown_test fuzz <spec.json> <count> [seed]              mutated examples, checked for a sound tree
//   markdown_test reparse <file.md> <edits> [seed]             random edits read again in part, checked against whole reads
//
// The files next to it: spec.json is CommonMark 0.31.2's examples, from spec.commonmark.org, and gfm-spec.txt is
// github/cmark-gfm's spec, both CC-BY-SA 4.0 by John MacFarlane and, for the second, GitHub. emoji.json is GitHub's
// gemoji list (MIT, gemoji-LICENSE), which make_markdown_tables.py reads with Python's own Unicode tables to write
// source/MarkdownTables.h. features.md uses every feature the preview draws.

#include "../../source/Markdown.cpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

static std::string read_entire_file(const char *path)
{
    std::string bytes;
    FILE *file = std::fopen(path, "rb");
    if (!file)
        return bytes;
    char buffer[65536];
    size_t got;
    while ((got = std::fread(buffer, 1, sizeof buffer, file)) > 0)
        bytes.append(buffer, got);
    std::fclose(file);
    return bytes;
}

static void append_utf8(std::string &out, uint32_t c)
{
    if (c < 0x80) {
        out += char(c);
    } else if (c < 0x800) {
        out += char(0xC0 | (c >> 6));
        out += char(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += char(0xE0 | (c >> 12));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    } else {
        out += char(0xF0 | (c >> 18));
        out += char(0x80 | ((c >> 12) & 0x3F));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    }
}

static std::u16string utf8_to_utf16(const std::string &bytes)
{
    std::u16string out;
    size_t index = 0;
    while (index < bytes.size()) {
        unsigned char c = (unsigned char)bytes[index];
        uint32_t code = c;
        size_t length = 1;
        if (c >= 0xF0) {
            code = c & 0x07;
            length = 4;
        } else if (c >= 0xE0) {
            code = c & 0x0F;
            length = 3;
        } else if (c >= 0xC0) {
            code = c & 0x1F;
            length = 2;
        }
        for (size_t each = 1; each < length && index + each < bytes.size(); ++each)
            code = (code << 6) | ((unsigned char)bytes[index + each] & 0x3F);
        index += length;
        if (code >= 0x10000) {
            code -= 0x10000;
            out += char16_t(0xD800 + (code >> 10));
            out += char16_t(0xDC00 + (code & 0x3FF));
        } else {
            out += char16_t(code);
        }
    }
    return out;
}

// Appends UTF-16 units as UTF-8.
static void append_units(std::string &out, const char16_t *units, size_t length)
{
    size_t index = 0;
    while (index < length) {
        uint32_t c = units[index];
        if (c >= 0xD800 && c <= 0xDBFF && index + 1 < length) {
            c = 0x10000 + ((c - 0xD800) << 10) + (uint32_t(units[index + 1]) - 0xDC00);
            index += 1;
        }
        append_utf8(out, c);
        index += 1;
    }
}

static void append_escaped_html(std::string &out, const char16_t *units, size_t length)
{
    std::string plain;
    append_units(plain, units, length);
    for (char c : plain) {
        if (c == '&')
            out += "&amp;";
        else if (c == '<')
            out += "&lt;";
        else if (c == '>')
            out += "&gt;";
        else if (c == '"')
            out += "&quot;";
        else
            out += c;
    }
}

// cmark's href escaping: these stay, '&' and '\'' become entities, and every other byte becomes %XX.
static void append_escaped_href(std::string &out, const char16_t *units, size_t length)
{
    std::string plain;
    append_units(plain, units, length);
    static const char SAFE[] = "-_.+!*(),%#@?=;:/$~";
    for (char c : plain) {
        unsigned char byte = (unsigned char)c;
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || (byte && std::strchr(SAFE, byte))) {
            out += c;
        } else if (byte == '&') {
            out += "&amp;";
        } else if (byte == '\'') {
            out += "&#x27;";
        } else {
            char hex[4];
            std::snprintf(hex, sizeof hex, "%%%02X", byte);
            out += hex;
        }
    }
}

// The writer's state: where it is, and whether it's inside an image's alt text, which is plain.
struct HtmlWriter {
    std::string out;
    MarkdownData *data;
    const char16_t *units;
    MarkdownInlineData inline_data;
    bool filters_tags;
};

static void ensure_new_line(HtmlWriter &writer)
{
    if (!writer.out.empty() && writer.out.back() != '\n')
        writer.out += '\n';
}

// GitHub's tag filter: these tags' '<' becomes "&lt;".
static void append_filtered_html(HtmlWriter &writer, const char16_t *units, size_t length)
{
    static const char *const FILTERED[] = {"title", "textarea", "style", "xmp", "iframe", "noembed", "noframes", "script", "plaintext"};
    for (size_t index = 0; index < length; ++index) {
        if (writer.filters_tags && units[index] == u'<') {
            size_t name = index + 1 < length && units[index + 1] == u'/' ? index + 2 : index + 1;
            bool is_filtered = false;
            for (const char *tag : FILTERED) {
                size_t tag_length = std::strlen(tag);
                if (name + tag_length <= length && matches_ascii_word(units, uint32_t(name), uint32_t(length), tag)) {
                    char16_t after = name + tag_length < length ? units[name + tag_length] : u'>';
                    if (after == u'>' || after == u' ' || after == u'\t' || after == u'\n' || after == u'/')
                        is_filtered = true;
                }
            }
            if (is_filtered) {
                writer.out += "&lt;";
                continue;
            }
        }
        append_units(writer.out, units + index, 1);
    }
}

// Inlines as HTML. An image's description is its alt text, plain, so inside one only text is written, until the
// image ends with its title.
static void write_inlines_html(HtmlWriter &writer, const MarkdownInlineData &inlines)
{
    std::string &out = writer.out;
    uint32_t image_depth = 0;
    uint32_t image_link = 0;
    for (const MarkdownInline &event : inlines.inlines) {
        const char16_t *text = inlines.text.data() + event.text_start;
        if (image_depth > 0) {
            switch (event.kind) {
                case MarkdownInlineKind::Text:
                case MarkdownInlineKind::Code:
                case MarkdownInlineKind::Html:
                    append_escaped_html(out, text, event.text_length);
                    break;
                case MarkdownInlineKind::SoftBreak:
                case MarkdownInlineKind::HardBreak:
                    out += ' ';
                    break;
                case MarkdownInlineKind::ImageStart:
                    image_depth += 1;
                    break;
                case MarkdownInlineKind::ImageEnd: {
                    image_depth -= 1;
                    if (image_depth > 0)
                        break;
                    out += '"';
                    const MarkdownLinkTarget &target = inlines.links[image_link];
                    if (target.title_length) {
                        out += " title=\"";
                        append_escaped_html(out, inlines.link_text.data() + target.title_start, target.title_length);
                        out += '"';
                    }
                    out += " />";
                    break;
                }
                default:
                    break;
            }
            continue;
        }

        switch (event.kind) {
            case MarkdownInlineKind::Text:
                append_escaped_html(out, text, event.text_length);
                break;
            case MarkdownInlineKind::Code:
                out += "<code>";
                append_escaped_html(out, text, event.text_length);
                out += "</code>";
                break;
            case MarkdownInlineKind::SoftBreak:
                out += '\n';
                break;
            case MarkdownInlineKind::HardBreak:
                out += "<br />\n";
                break;
            case MarkdownInlineKind::Html:
                append_filtered_html(writer, text, event.text_length);
                break;
            case MarkdownInlineKind::StyleStart:
                out += event.style == MARKDOWN_STRONG ? "<strong>" : event.style == MARKDOWN_EMPHASIS ? "<em>" : "<del>";
                break;
            case MarkdownInlineKind::StyleEnd:
                out += event.style == MARKDOWN_STRONG ? "</strong>" : event.style == MARKDOWN_EMPHASIS ? "</em>" : "</del>";
                break;
            case MarkdownInlineKind::LinkStart: {
                const MarkdownLinkTarget &target = inlines.links[event.link];
                out += "<a href=\"";
                append_escaped_href(out, inlines.link_text.data() + target.destination_start, target.destination_length);
                out += '"';
                if (target.title_length) {
                    out += " title=\"";
                    append_escaped_html(out, inlines.link_text.data() + target.title_start, target.title_length);
                    out += '"';
                }
                out += '>';
                break;
            }
            case MarkdownInlineKind::LinkEnd:
                out += "</a>";
                break;
            case MarkdownInlineKind::ImageStart: {
                const MarkdownLinkTarget &target = inlines.links[event.link];
                out += "<img src=\"";
                append_escaped_href(out, inlines.link_text.data() + target.destination_start, target.destination_length);
                out += "\" alt=\"";
                image_depth = 1;
                image_link = event.link;
                break;
            }
            case MarkdownInlineKind::ImageEnd:
                break;
            case MarkdownInlineKind::FootnoteReference: {
                char reference[160];
                std::snprintf(reference, sizeof reference, "<sup class=\"footnote-ref\"><a href=\"#fn-%u\" id=\"fnref-%u\" data-footnote-ref>%u</a></sup>",
                              event.link, event.link, event.link);
                out += reference;
                break;
            }
        }
    }
}

static void write_leaf_inlines(HtmlWriter &writer, uint32_t block)
{
    parse_markdown_inlines(*writer.data, writer.units, block, writer.inline_data);
    write_inlines_html(writer, writer.inline_data);
}

static void write_block_html(HtmlWriter &writer, uint32_t block, bool is_tight);

static void write_children_html(HtmlWriter &writer, uint32_t block, bool is_tight)
{
    const MarkdownBlock &parent = writer.data->blocks[block];
    if (parent.last_child == NO_MARKDOWN_BLOCK)
        return;
    for (uint32_t child = block + 1; child != NO_MARKDOWN_BLOCK; child = writer.data->blocks[child].next_sibling)
        write_block_html(writer, child, is_tight);
}

static void write_lines_raw(HtmlWriter &writer, const MarkdownBlock &block, bool escapes)
{
    for (uint32_t index = block.lines_first; index < block.lines_first + block.lines_count; ++index) {
        const MarkdownLine &line = writer.data->lines[index];
        std::u16string text(line.virtual_spaces, u' ');
        text.append(writer.units + line.start, writer.units + line.end);
        if (escapes)
            append_escaped_html(writer.out, text.data(), text.size());
        else
            append_filtered_html(writer, text.data(), text.size());
        writer.out += '\n';
    }
}

static void write_block_html(HtmlWriter &writer, uint32_t index, bool is_tight)
{
    MarkdownData &data = *writer.data;
    const MarkdownBlock &block = data.blocks[index];
    std::string &out = writer.out;
    switch (block.kind) {
        case MarkdownBlockKind::Document:
            write_children_html(writer, index, false);
            break;

        case MarkdownBlockKind::BlockQuote:
            ensure_new_line(writer);
            if (block.alert != MarkdownAlert::None)
                out += std::string("<blockquote alert=\"") + MARKDOWN_ALERT_NAMES[int(block.alert) - 1] + "\">\n";
            else
                out += "<blockquote>\n";
            write_children_html(writer, index, false);
            ensure_new_line(writer);
            out += "</blockquote>\n";
            break;

        // Our own forms, for the tests of what CommonMark's and GitHub's specs don't cover.
        case MarkdownBlockKind::FootnoteDefinition:
            ensure_new_line(writer);
            out += "<footnote number=\"" + std::to_string(block.footnote.number) + "\">\n";
            write_children_html(writer, index, false);
            ensure_new_line(writer);
            out += "</footnote>\n";
            break;

        case MarkdownBlockKind::FrontMatter:
            out += "<frontmatter lines=\"" + std::to_string(block.lines_count) + "\" />\n";
            break;

        case MarkdownBlockKind::List: {
            ensure_new_line(writer);
            if (block.list.is_ordered && block.list.start_number != 1)
                out += "<ol start=\"" + std::to_string(block.list.start_number) + "\">\n";
            else
                out += block.list.is_ordered ? "<ol>\n" : "<ul>\n";
            write_children_html(writer, index, block.list.is_tight);
            ensure_new_line(writer);
            out += block.list.is_ordered ? "</ol>\n" : "</ul>\n";
            break;
        }

        case MarkdownBlockKind::ListItem:
            ensure_new_line(writer);
            out += "<li>";
            if (block.item.task == 1)
                out += "<input disabled=\"\" type=\"checkbox\"> ";
            else if (block.item.task == 2)
                out += "<input checked=\"\" disabled=\"\" type=\"checkbox\"> ";
            write_children_html(writer, index, is_tight);
            out += "</li>\n";
            break;

        // An alert's marker can leave its paragraph with no lines, and then it isn't there.
        case MarkdownBlockKind::Paragraph:
            if (block.lines_count == 0)
                break;
            if (!is_tight) {
                ensure_new_line(writer);
                out += "<p>";
            }
            write_leaf_inlines(writer, index);
            if (!is_tight)
                out += "</p>\n";
            break;

        case MarkdownBlockKind::Heading:
            ensure_new_line(writer);
            out += "<h" + std::to_string(block.heading_level) + ">";
            write_leaf_inlines(writer, index);
            out += "</h" + std::to_string(block.heading_level) + ">\n";
            break;

        case MarkdownBlockKind::ThematicBreak:
            ensure_new_line(writer);
            out += "<hr />\n";
            break;

        case MarkdownBlockKind::CodeBlock: {
            ensure_new_line(writer);
            out += "<pre><code";
            if (block.code.info_end > block.code.info_start) {
                std::vector<char16_t> info;
                append_markdown_unescaped(info, writer.units, block.code.info_start, block.code.info_end);
                size_t word = 0;
                while (word < info.size() && info[word] != u' ' && info[word] != u'\t')
                    word += 1;
                if (word > 0) {
                    out += " class=\"language-";
                    append_escaped_html(out, info.data(), word);
                    out += '"';
                }
            }
            out += '>';
            write_lines_raw(writer, block, true);
            out += "</code></pre>\n";
            break;
        }

        case MarkdownBlockKind::HtmlBlock:
            ensure_new_line(writer);
            write_lines_raw(writer, block, false);
            break;

        case MarkdownBlockKind::Table: {
            ensure_new_line(writer);
            out += "<table>\n<thead>\n<tr>\n";
            uint32_t columns = block.table.column_count;
            for (uint32_t row = 0; row < block.lines_count; ++row) {
                if (row == 1)
                    out += "</tr>\n</thead>\n<tbody>\n<tr>\n";
                else if (row > 1)
                    out += "<tr>\n";
                find_markdown_table_cells(data, writer.units, index, row);
                std::vector<uint32_t> starts = data.cell_starts, ends = data.cell_ends;
                for (uint32_t cell = 0; cell < columns; ++cell) {
                    const char *tag = row == 0 ? "th" : "td";
                    out += std::string("<") + tag;
                    MarkdownTableAlignment alignment = data.table_alignments[block.table.alignments_first + cell];
                    if (alignment == MarkdownTableAlignment::Left)
                        out += " align=\"left\"";
                    else if (alignment == MarkdownTableAlignment::Center)
                        out += " align=\"center\"";
                    else if (alignment == MarkdownTableAlignment::Right)
                        out += " align=\"right\"";
                    out += '>';
                    parse_markdown_cell_inlines(data, writer.units, starts[cell], ends[cell], writer.inline_data);
                    write_inlines_html(writer, writer.inline_data);
                    out += std::string("</") + tag + ">\n";
                }
                if (row > 0)
                    out += "</tr>\n";
            }
            if (block.lines_count == 1)
                out += "</tr>\n</thead>\n";
            else
                out += "</tbody>\n";
            out += "</table>\n";
            break;
        }

        default:
            break;
    }
}

// CommonMark's examples are read without GitHub's extended autolinks, which CommonMark doesn't have, and GitHub's with
// them and its tag filter.
static std::string markdown_to_html(MarkdownData &data, const std::u16string &markdown, bool is_github, bool allows_front_matter = false)
{
    data.reads_extended_autolinks = is_github;
    bool filters_tags = is_github;
    parse_markdown_blocks(data, markdown.data(), uint32_t(markdown.size()), allows_front_matter);
    HtmlWriter writer;
    writer.data = &data;
    writer.units = markdown.data();
    writer.filters_tags = filters_tags;
    write_block_html(writer, 0, false);
    return writer.out;
}

//
// Reading the specs.
//

struct SpecExample {
    std::string markdown, html, section;
    int number;
    bool is_extension;
};

// A JSON string from at, '"' included, decoded into out. Returns where it ends.
static size_t read_json_string(const std::string &json, size_t at, std::string &out)
{
    size_t index = at + 1;
    while (index < json.size() && json[index] != '"') {
        char c = json[index];
        if (c != '\\') {
            out += c;
            index += 1;
            continue;
        }
        char escape = json[index + 1];
        index += 2;
        switch (escape) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                uint32_t code = uint32_t(std::strtoul(json.substr(index, 4).c_str(), nullptr, 16));
                index += 4;
                if (code >= 0xD800 && code <= 0xDBFF && json[index] == '\\' && json[index + 1] == 'u') {
                    uint32_t low = uint32_t(std::strtoul(json.substr(index + 2, 4).c_str(), nullptr, 16));
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    index += 6;
                }
                append_utf8(out, code);
                break;
            }
            default: out += escape; break;
        }
    }
    return index + 1;
}

static void read_commonmark_spec(const std::string &json, std::vector<SpecExample> &examples)
{
    size_t at = 0;
    while ((at = json.find("\"markdown\":", at)) != std::string::npos) {
        SpecExample example;
        example.is_extension = false;
        at = read_json_string(json, json.find('"', at + 11), example.markdown);
        at = json.find("\"html\":", at);
        at = read_json_string(json, json.find('"', at + 7), example.html);
        at = json.find("\"example\":", at);
        example.number = std::atoi(json.c_str() + at + 10);
        at = json.find("\"section\":", at);
        at = read_json_string(json, json.find('"', at + 10), example.section);
        examples.push_back(example);
    }
}

// The GitHub spec's examples marked as an extension's. Its '→' stands for a tab. A checkout that turned its line
// endings into CR LF gets them back.
static void read_github_spec(std::string text, std::vector<SpecExample> &examples)
{
    size_t kept = 0;
    for (size_t index = 0; index < text.size(); ++index) {
        if (text[index] != '\r')
            text[kept++] = text[index];
    }
    text.resize(kept);

    const std::string FENCE = "````````````````````````````````";
    const std::string ARROW = "\xE2\x86\x92";
    size_t at = 0;
    int number = 0;
    std::string section;
    while (true) {
        size_t start = text.find(FENCE + " example", at);
        if (start == std::string::npos)
            break;
        number += 1;
        size_t line_end = text.find('\n', start);
        std::string kind = text.substr(start + FENCE.size() + 8, line_end - start - FENCE.size() - 8);
        size_t dot = text.find("\n.\n", line_end);
        size_t close = dot == std::string::npos ? std::string::npos : text.find("\n" + FENCE, dot);
        if (close == std::string::npos)
            break;
        size_t section_start = text.rfind("\n## ", start);
        if (section_start != std::string::npos)
            section = text.substr(section_start + 4, text.find('\n', section_start + 1) - section_start - 4);
        if (kind.size() > 1) {
            SpecExample example;
            example.is_extension = true;
            example.number = number;
            example.section = "GitHub: " + section;
            example.markdown = text.substr(line_end + 1, dot + 1 - line_end - 1);
            example.html = text.substr(dot + 3, close + 1 - dot - 3);
            if (example.markdown == "\n")
                example.markdown.clear();
            for (std::string *each : {&example.markdown, &example.html}) {
                size_t arrow;
                while ((arrow = each->find(ARROW)) != std::string::npos)
                    each->replace(arrow, ARROW.size(), "\t");
            }
            examples.push_back(example);
        }
        at = close + FENCE.size();
    }
}

// A sampling profiler for the speed test: a thread that stops the parsing thread every few hundred microseconds, reads
// where it is, and counts the function it's in.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <map>
#pragma comment(lib, "dbghelp.lib")

static HANDLE profiled_thread;
static volatile bool is_profiling;
static std::map<DWORD64, uint32_t> profile_samples;

static DWORD WINAPI sample_profiled_thread(void *)
{
    while (is_profiling) {
        SuspendThread(profiled_thread);
        CONTEXT context = {};
        context.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(profiled_thread, &context))
            profile_samples[context.Rip] += 1;
        ResumeThread(profiled_thread);
        Sleep(0);
    }
    return 0;
}

static void print_profile()
{
    HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);
    std::map<std::string, uint32_t> by_function;
    uint32_t total = 0;
    for (const std::pair<const DWORD64, uint32_t> &sample : profile_samples) {
        char buffer[sizeof(SYMBOL_INFO) + 256] = {};
        SYMBOL_INFO *symbol = (SYMBOL_INFO *)buffer;
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 255;
        DWORD64 displacement = 0;
        std::string name = SymFromAddr(process, sample.first, &displacement, symbol) ? symbol->Name : "?";
        by_function[name] += sample.second;
        total += sample.second;
    }
    std::vector<std::pair<uint32_t, std::string>> sorted;
    for (const std::pair<const std::string, uint32_t> &function : by_function)
        sorted.push_back({function.second, function.first});
    std::sort(sorted.begin(), sorted.end());
    for (size_t index = sorted.size(); index > 0 && index + 25 > sorted.size(); --index)
        std::printf("%6.1f%%  %s\n", 100.0 * sorted[index - 1].first / total, sorted[index - 1].second.c_str());
}

//
// Fuzzing: spec examples changed at random, parsed, and checked for a sound tree and sound ranges. Built with
// AddressSanitizer, a read or write outside any buffer stops it.
//

static uint64_t fuzz_random_state = 0x9E3779B97F4A7C15ull;

static uint32_t fuzz_random(uint32_t below)
{
    fuzz_random_state ^= fuzz_random_state << 13;
    fuzz_random_state ^= fuzz_random_state >> 7;
    fuzz_random_state ^= fuzz_random_state << 17;
    return below ? uint32_t(fuzz_random_state % below) : 0;
}

static int fuzz_failures = 0;

static void report_fuzz_failure(const char *what, const std::u16string &input)
{
    fuzz_failures += 1;
    std::string bytes;
    append_units(bytes, input.data(), input.size());
    std::printf("FUZZ FAIL: %s\n  input: %s\n", what, bytes.c_str());
}

// The tree: the document first, every parent before its children and a container, every leaf's lines inside the
// text. Every leaf's inlines: ranges inside their buffers, links that exist, and styles that nest.
static void check_parse(MarkdownData &data, const std::u16string &input, MarkdownInlineData &inlines)
{
    uint32_t length = uint32_t(input.size());
    if (data.blocks.empty() || data.blocks[0].kind != MarkdownBlockKind::Document) {
        report_fuzz_failure("no document block", input);
        return;
    }
    for (uint32_t index = 1; index < data.blocks.size(); ++index) {
        const MarkdownBlock &block = data.blocks[index];
        if (block.parent >= index || !is_container(data.blocks[block.parent].kind)) {
            report_fuzz_failure("a block's parent comes after it or isn't a container", input);
            return;
        }
        if (block.lines_first + block.lines_count > data.lines.size()) {
            report_fuzz_failure("a block's lines run past the lines", input);
            return;
        }
        for (uint32_t line = block.lines_first; line < block.lines_first + block.lines_count; ++line) {
            if (data.lines[line].start > data.lines[line].end || data.lines[line].end > length) {
                report_fuzz_failure("a line runs past the text", input);
                return;
            }
        }
        if (block.next_sibling != NO_MARKDOWN_BLOCK && (block.next_sibling <= index || data.blocks[block.next_sibling].parent != block.parent)) {
            report_fuzz_failure("a block's next sibling is wrong", input);
            return;
        }

        bool is_inline_leaf = block.kind == MarkdownBlockKind::Paragraph || block.kind == MarkdownBlockKind::Heading;
        uint32_t rows = block.kind == MarkdownBlockKind::Table ? block.lines_count : 0;
        for (uint32_t pass = 0; pass < (is_inline_leaf ? 1u : 0u) + rows * block.table.column_count; ++pass) {
            if (is_inline_leaf) {
                parse_markdown_inlines(data, input.data(), index, inlines);
            } else {
                uint32_t row = pass / block.table.column_count, cell = pass % block.table.column_count;
                find_markdown_table_cells(data, input.data(), index, row);
                parse_markdown_cell_inlines(data, input.data(), data.cell_starts[cell], data.cell_ends[cell], inlines);
            }

            std::vector<uint16_t> styles;
            int links_open = 0;
            for (const MarkdownInline &event : inlines.inlines) {
                if (event.text_start + event.text_length > inlines.text.size() || event.source_start > length) {
                    report_fuzz_failure("an inline's range runs past its text", input);
                    return;
                }
                if ((event.kind == MarkdownInlineKind::LinkStart || event.kind == MarkdownInlineKind::ImageStart)) {
                    if (event.link >= inlines.links.size()) {
                        report_fuzz_failure("a link that doesn't exist", input);
                        return;
                    }
                    const MarkdownLinkTarget &target = inlines.links[event.link];
                    if (target.destination_start + target.destination_length > inlines.link_text.size() ||
                        target.title_start + target.title_length > inlines.link_text.size()) {
                        report_fuzz_failure("a link's text runs past the link text", input);
                        return;
                    }
                }
                if (event.kind == MarkdownInlineKind::StyleStart)
                    styles.push_back(event.style);
                if (event.kind == MarkdownInlineKind::StyleEnd) {
                    if (styles.empty() || styles.back() != event.style) {
                        report_fuzz_failure("styles don't nest", input);
                        return;
                    }
                    styles.pop_back();
                }
                links_open += event.kind == MarkdownInlineKind::LinkStart || event.kind == MarkdownInlineKind::ImageStart ? 1 : 0;
                links_open -= event.kind == MarkdownInlineKind::LinkEnd || event.kind == MarkdownInlineKind::ImageEnd ? 1 : 0;
                if (links_open < 0) {
                    report_fuzz_failure("a link ends before it starts", input);
                    return;
                }
            }
            if (!styles.empty() || links_open != 0) {
                report_fuzz_failure("a style or link doesn't end", input);
                return;
            }
        }
    }
}

static void run_fuzz(const std::vector<SpecExample> &examples, uint32_t count, uint64_t seed)
{
    static const char16_t *const PIECES[] = {
        u"*", u"_", u"~", u"`", u"[", u"]", u"(", u")", u"<", u">", u"!", u"\\", u"#", u"-", u"|", u":", u"@", u"&", u";",
        u"^", u" ", u"  ", u"\n", u"\n\n", u"\t", u"    ", u"> ", u"- ", u"1. ", u"```", u"~~~", u"---", u"===", u"[^1]",
        u"[^1]: x", u"www.", u"http://", u"a@b.c", u"&amp;", u"&#x", u"<!--", u"-->", u"<div>", u"</div>", u"<a href=",
        u"\"", u"'", u"é", u"日", u"\U0001F366", u"\xD800", u"\xDC00", u":rocket:", u"[!NOTE]", u"[ ] ", u"[x] ",
        u"|-|", u"| --- |", u"![", u"](", u"x", u"word",
    };
    const uint32_t piece_count = uint32_t(sizeof PIECES / sizeof PIECES[0]);
    fuzz_random_state ^= seed * 0x2545F4914F6CDD1Dull;
    MarkdownData data;
    MarkdownInlineData inlines;
    std::u16string input;
    for (uint32_t round = 0; round < count; ++round) {
        // One to three examples joined, then up to 8 changes: a piece inserted, a run deleted, or a run repeated.
        input.clear();
        uint32_t joined = 1 + fuzz_random(3);
        for (uint32_t each = 0; each < joined; ++each)
            input += utf8_to_utf16(examples[fuzz_random(uint32_t(examples.size()))].markdown);
        uint32_t changes = fuzz_random(9);
        for (uint32_t change = 0; change < changes; ++change) {
            uint32_t at = fuzz_random(uint32_t(input.size()) + 1);
            switch (fuzz_random(3)) {
                case 0:
                    input.insert(at, PIECES[fuzz_random(piece_count)]);
                    break;
                case 1:
                    input.erase(at, fuzz_random(6));
                    break;
                case 2:
                    if (at < input.size())
                        input.insert(at, input.substr(at, fuzz_random(12)));
                    break;
            }
        }
        data.reads_extended_autolinks = fuzz_random(2) == 0;

        // A slow input is timed again, three times, since the machine can pause any one run; slow every time is a hang.
        bool allows_front_matter = fuzz_random(2) == 0;
        double fastest = 1e9;
        for (int attempt = 0; attempt < 4 && fastest > 50; ++attempt) {
            std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            parse_markdown_blocks(data, input.data(), uint32_t(input.size()), allows_front_matter);
            check_parse(data, input, inlines);
            fastest = std::min(fastest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        if (fastest > 50)
            report_fuzz_failure("took over 50 ms every time", input);
        if (fuzz_failures > 20) {
            count = round + 1;
            break;
        }
        if (round > 0 && round % 1000000 == 0)
            std::printf("  %u inputs\n", round);
    }
    std::printf("%u inputs, %d failures\n", count, fuzz_failures);
}

// What neither spec covers: GitHub's alerts, emoji codes, footnotes and heading anchors, front matter, and a few
// combinations, from GitHub's documentation.
struct ExtraExample {
    const char *markdown;
    const char *html;
    bool allows_front_matter;
};

static const ExtraExample EXTRA_EXAMPLES[] = {
    {"> [!NOTE]\n> Useful information.\n", "<blockquote alert=\"note\">\n<p>Useful information.</p>\n</blockquote>\n", false},
    {"> [!warning]\n> Careful.\n", "<blockquote alert=\"warning\">\n<p>Careful.</p>\n</blockquote>\n", false},
    {"> [!NOTE] more\n> text\n", "<blockquote>\n<p>[!NOTE] more\ntext</p>\n</blockquote>\n", false},
    {"> [!TIP]\n>\n> Two paragraphs.\n", "<blockquote alert=\"tip\">\n<p>Two paragraphs.</p>\n</blockquote>\n", false},
    {":rocket: launch :tada:\n", "<p>\xF0\x9F\x9A\x80 launch \xF0\x9F\x8E\x89</p>\n", false},
    {":not_an_emoji: and `:rocket:`\n", "<p>:not_an_emoji: and <code>:rocket:</code></p>\n", false},
    {"Text[^b] and[^a].\n\n[^a]: First.\n[^b]: Second.\n",
     "<p>Text<sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1\" data-footnote-ref>1</a></sup> and"
     "<sup class=\"footnote-ref\"><a href=\"#fn-2\" id=\"fnref-2\" data-footnote-ref>2</a></sup>.</p>\n"
     "<footnote number=\"2\">\n<p>First.</p>\n</footnote>\n<footnote number=\"1\">\n<p>Second.</p>\n</footnote>\n", false},
    {"No[^missing] note.\n", "<p>No[^missing] note.</p>\n", false},
    {"[^a]: Unused.\n", "<footnote number=\"0\">\n<p>Unused.</p>\n</footnote>\n", false},
    {"[^a]: First line\n    second paragraph line\n\n    Indented paragraph.\n\nOutside[^a].\n",
     "<footnote number=\"1\">\n<p>First line\nsecond paragraph line</p>\n<p>Indented paragraph.</p>\n</footnote>\n"
     "<p>Outside<sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1\" data-footnote-ref>1</a></sup>.</p>\n", false},
    {"---\ntitle: x\n---\n# Hi\n", "<frontmatter lines=\"1\" />\n<h1>Hi</h1>\n", true},
    {"---\nnot closed\n", "<hr />\n<p>not closed</p>\n", true},
    {"---\ntitle: x\n---\n# Hi\n", "<hr />\n<h2>title: x</h2>\n<h1>Hi</h1>\n", false},
    {"1. [x] done\n2. [ ] to do\n",
     "<ol>\n<li><input checked=\"\" disabled=\"\" type=\"checkbox\"> done</li>\n<li><input disabled=\"\" type=\"checkbox\"> to do</li>\n</ol>\n", false},
    {"a | b\n--|--:\n1 | 2\n",
     "<table>\n<thead>\n<tr>\n<th>a</th>\n<th align=\"right\">b</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td>1</td>\n<td align=\"right\">2</td>\n</tr>\n</tbody>\n</table>\n", false},
    {"_foo@bar.com_\n", "<p><em><a href=\"mailto:foo@bar.com\">foo@bar.com</a></em></p>\n", false},
    {"Visit www.example.com/a_b.\n", "<p>Visit <a href=\"http://www.example.com/a_b\">www.example.com/a_b</a>.</p>\n", false},
};

static int run_extra_examples()
{
    MarkdownData data;
    int failed = 0;
    for (const ExtraExample &example : EXTRA_EXAMPLES) {
        std::string html = markdown_to_html(data, utf8_to_utf16(example.markdown), true, example.allows_front_matter);
        if (html != example.html) {
            failed += 1;
            std::printf("FAIL extra\n  markdown: %s\n  expected: %s\n  got:      %s\n", example.markdown, example.html, html.c_str());
        }
    }

    // GitHub's anchors: lowercase, punctuation but '-' and '_' gone, spaces as '-'.
    struct AnchorExample {
        const char *heading, *anchor;
    };
    static const AnchorExample ANCHORS[] = {
        {"Hello, World!", "hello-world"}, {"Foo-bar_baz qux", "foo-bar_baz-qux"}, {"C++ & Rust", "c--rust"}, {"Caf\xC3\xA9 2", "caf\xC3\xA9-2"},
    };
    for (const AnchorExample &example : ANCHORS) {
        std::u16string heading = utf8_to_utf16(example.heading);
        std::vector<char16_t> anchor;
        append_markdown_heading_anchor(anchor, heading.data(), uint32_t(heading.size()));
        std::string got;
        append_units(got, anchor.data(), anchor.size());
        if (got != example.anchor) {
            failed += 1;
            std::printf("FAIL anchor %s: expected %s, got %s\n", example.heading, example.anchor, got.c_str());
        }
    }
    size_t count = sizeof EXTRA_EXAMPLES / sizeof EXTRA_EXAMPLES[0] + sizeof ANCHORS / sizeof ANCHORS[0];
    std::printf("extra: %zu passed, %d failed\n", count - size_t(failed), failed);
    return failed;
}

// Whether two reads of a document agree on everything a reader of the blocks uses. Prints the first difference.
static bool is_same_markdown(const MarkdownData &a, const MarkdownData &b)
{
    if (a.blocks.size() != b.blocks.size() || a.lines.size() != b.lines.size() || a.table_alignments.size() != b.table_alignments.size() ||
        a.footnote_count != b.footnote_count || a.definition_starts != b.definition_starts || a.link_definitions.size() != b.link_definitions.size()) {
        std::printf("  counts differ: blocks %zu/%zu, lines %zu/%zu, alignments %zu/%zu, footnotes %u/%u, definitions %zu/%zu\n", a.blocks.size(),
                    b.blocks.size(), a.lines.size(), b.lines.size(), a.table_alignments.size(), b.table_alignments.size(), a.footnote_count,
                    b.footnote_count, a.definition_starts.size(), b.definition_starts.size());
        return false;
    }
    for (size_t index = 0; index < a.blocks.size(); ++index) {
        const MarkdownBlock &x = a.blocks[index], &y = b.blocks[index];
        bool is_same = x.kind == y.kind && x.heading_level == y.heading_level && x.alert == y.alert && x.parent == y.parent &&
                       x.next_sibling == y.next_sibling && x.last_child == y.last_child && x.first_line == y.first_line && x.last_line == y.last_line &&
                       x.source_start == y.source_start && x.source_end == y.source_end && x.lines_first == y.lines_first && x.lines_count == y.lines_count;
        if (is_same && x.kind == MarkdownBlockKind::List)
            is_same = x.list.start_number == y.list.start_number && x.list.marker == y.list.marker && x.list.is_ordered == y.list.is_ordered &&
                      x.list.is_tight == y.list.is_tight;
        if (is_same && x.kind == MarkdownBlockKind::ListItem)
            is_same = x.item.task == y.item.task;
        if (is_same && x.kind == MarkdownBlockKind::CodeBlock)
            is_same = x.code.fence_char == y.code.fence_char && x.code.fence_length == y.code.fence_length &&
                      (!x.code.fence_char || (x.code.info_start == y.code.info_start && x.code.info_end == y.code.info_end));
        if (is_same && x.kind == MarkdownBlockKind::Table)
            is_same = x.table.alignments_first == y.table.alignments_first && x.table.column_count == y.table.column_count;
        if (is_same && x.kind == MarkdownBlockKind::FootnoteDefinition)
            is_same = x.footnote.label_start == y.footnote.label_start && x.footnote.label_end == y.footnote.label_end &&
                      x.footnote.number == y.footnote.number;
        if (!is_same) {
            std::printf("  block %zu differs: kind %d/%d, parent %u/%u, next %u/%u, last child %u/%u, lines %u-%u/%u-%u, source %u-%u/%u-%u, "
                        "lines_first %u/%u count %u/%u\n",
                        index, int(x.kind), int(y.kind), x.parent, y.parent, x.next_sibling, y.next_sibling, x.last_child, y.last_child, x.first_line,
                        x.last_line, y.first_line, y.last_line, x.source_start, x.source_end, y.source_start, y.source_end, x.lines_first,
                        y.lines_first, x.lines_count, y.lines_count);
            return false;
        }
    }
    for (size_t index = 0; index < a.lines.size(); ++index) {
        const MarkdownLine &x = a.lines[index], &y = b.lines[index];
        if (x.start != y.start || x.end != y.end || x.virtual_spaces != y.virtual_spaces) {
            std::printf("  line %zu differs: %u-%u/%u-%u\n", index, x.start, x.end, y.start, y.end);
            return false;
        }
    }
    for (size_t index = 0; index < a.table_alignments.size(); ++index) {
        if (a.table_alignments[index] != b.table_alignments[index]) {
            std::printf("  table alignment %zu differs\n", index);
            return false;
        }
    }
    return true;
}

// reparse <file.md> <edits> [seed]: random edits to the file repeated ten times, each read again only in the part it
// changed, checked against reading the whole document; with the share read in part and the time of each way.
static int run_reparse_test(const char *path, int edit_count, uint32_t seed)
{
    std::string document = read_entire_file(path);
    std::string all;
    for (int copy = 0; copy < 10; ++copy)
        all += document + "\n";
    std::u16string units = utf8_to_utf16(all);

    static const char16_t *const PIECES[] = {u"a", u" ", u"\n", u"\n\n", u"# ", u"- ", u"> ", u"`", u"```", u"|", u"*", u"1. ", u"[^1]", u"    ",
                                             u"\t", u"===", u"---", u"<details>\n", u"</details>\n", u"[x]: /url\n", u"| a | b |\n|---|---|\n", u"~~~"};
    MarkdownData live, scratch, fresh;
    parse_markdown_blocks(live, units.data(), uint32_t(units.size()), true);
    uint32_t state = seed;
    int partial = 0, failures = 0;
    double partial_time = 0, full_time = 0;
    std::u16string document_units = utf8_to_utf16(document);
    for (int edit = 0; edit < edit_count; ++edit) {
        state = state * 1664525u + 1013904223u;
        uint32_t at = units.empty() ? 0 : (state >> 8) % uint32_t(units.size());
        state = state * 1664525u + 1013904223u;
        uint32_t old_length = 0, new_length = 0;

        // Mostly small edits, and now and then a large one spanning many blocks: a block of lines deleted, or a piece of
        // the document pasted elsewhere. Large deletions shrink it, so a small document gets the file pasted at its end.
        uint32_t kind = (state >> 8) % 12;
        if (units.size() < 2000) {
            at = uint32_t(units.size());
            units += document_units;
            new_length = uint32_t(document_units.size());
        } else if (kind == 0) {
            state = state * 1664525u + 1013904223u;
            old_length = std::min(uint32_t(units.size()) - at, 1 + (state >> 8) % 3000);
            units.erase(at, old_length);
        } else if (kind == 1) {
            state = state * 1664525u + 1013904223u;
            uint32_t from = (state >> 8) % uint32_t(units.size());
            state = state * 1664525u + 1013904223u;
            std::u16string piece = units.substr(from, 1 + (state >> 8) % 2000);
            units.insert(at, piece);
            new_length = uint32_t(piece.size());
        } else if (kind < 5) {
            state = state * 1664525u + 1013904223u;
            old_length = std::min(uint32_t(units.size()) - at, 1 + (state >> 8) % 20);
            units.erase(at, old_length);
        } else {
            state = state * 1664525u + 1013904223u;
            std::u16string piece = PIECES[(state >> 8) % (sizeof PIECES / sizeof PIECES[0])];
            units.insert(at, piece);
            new_length = uint32_t(piece.size());
        }

        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        bool is_partial = reparse_markdown_blocks(live, scratch, units.data(), uint32_t(units.size()), at, old_length, new_length);
        if (!is_partial)
            parse_markdown_blocks(live, units.data(), uint32_t(units.size()), true);
        std::chrono::steady_clock::time_point read = std::chrono::steady_clock::now();
        parse_markdown_blocks(fresh, units.data(), uint32_t(units.size()), true);
        std::chrono::steady_clock::time_point done = std::chrono::steady_clock::now();
        if (is_partial) {
            partial += 1;
            partial_time += std::chrono::duration<double, std::milli>(read - start).count();
            full_time += std::chrono::duration<double, std::milli>(done - read).count();
        }

        if (!is_same_markdown(live, fresh)) {
            std::printf("edit %d at %u (-%u +%u), %s: differs from a whole read\n", edit, at, old_length, new_length, is_partial ? "read in part" : "read whole");
            failures += 1;
            for (size_t index = 0; index < 12 && (index < live.blocks.size() || index < fresh.blocks.size()); ++index) {
                const MarkdownBlock *x = index < live.blocks.size() ? &live.blocks[index] : nullptr;
                const MarkdownBlock *y = index < fresh.blocks.size() ? &fresh.blocks[index] : nullptr;
                std::printf("    %2zu: in part kind %d at %u-%u parent %u | whole kind %d at %u-%u parent %u\n", index, x ? int(x->kind) : -1,
                            x ? x->source_start : 0, x ? x->source_end : 0, x ? x->parent : 0, y ? int(y->kind) : -1, y ? y->source_start : 0,
                            y ? y->source_end : 0, y ? y->parent : 0);
            }
            std::printf("    old length %zu\n", units.size() - new_length + old_length);
            parse_markdown_blocks(live, units.data(), uint32_t(units.size()), true);
            if (failures >= 5)
                break;
        }
    }
    std::printf("%d edits to %zu units: %d read in part, %d failures; a part read %.3f ms on average, the whole %.3f ms\n", edit_count, units.size(),
                partial, failures, partial ? partial_time / partial : 0.0, partial ? full_time / partial : 0.0);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && std::strcmp(argv[1], "extra") == 0)
        return run_extra_examples() ? 1 : 0;

    // fuzz <spec.json> <count> [seed]
    if (argc >= 4 && std::strcmp(argv[1], "fuzz") == 0) {
        std::vector<SpecExample> examples;
        read_commonmark_spec(read_entire_file(argv[2]), examples);
        run_fuzz(examples, uint32_t(std::strtoul(argv[3], nullptr, 10)), argc >= 5 ? std::strtoull(argv[4], nullptr, 10) : 1);
        return fuzz_failures ? 1 : 0;
    }

    if (argc >= 4 && std::strcmp(argv[1], "reparse") == 0)
        return run_reparse_test(argv[2], std::atoi(argv[3]), argc >= 5 ? uint32_t(std::atoi(argv[4])) : 1);
    if (argc >= 3 && std::strcmp(argv[1], "profile") == 0) {
        std::vector<SpecExample> examples;
        read_commonmark_spec(read_entire_file(argv[2]), examples);
        std::string all;
        while (all.size() < 1000000) {
            for (const SpecExample &example : examples)
                all += example.markdown + "\n";
        }
        std::u16string units = utf8_to_utf16(all);
        MarkdownData data;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &profiled_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
        is_profiling = true;
        HANDLE sampler = CreateThread(nullptr, 0, sample_profiled_thread, nullptr, 0, nullptr);
        for (int round = 0; round < 200; ++round)
            parse_markdown_blocks(data, units.data(), uint32_t(units.size()), false);
        is_profiling = false;
        WaitForSingleObject(sampler, INFINITE);
        print_profile();
        return 0;
    }

    // speed <spec.json> times the examples repeated; speed-file <file.md> times a document repeated, to 1 MB.
    if (argc >= 3 && (std::strcmp(argv[1], "speed") == 0 || std::strcmp(argv[1], "speed-file") == 0)) {
        std::string all;
        if (std::strcmp(argv[1], "speed") == 0) {
            std::vector<SpecExample> examples;
            read_commonmark_spec(read_entire_file(argv[2]), examples);
            while (all.size() < 1000000) {
                for (const SpecExample &example : examples)
                    all += example.markdown + "\n";
            }
        } else {
            std::string document = read_entire_file(argv[2]);
            while (all.size() < 1000000)
                all += document + "\n";
        }
        std::u16string units = utf8_to_utf16(all);
        MarkdownData data;
        MarkdownInlineData inlines;
        double best_blocks = 1e9, best_all = 1e9;
        for (int round = 0; round < 10; ++round) {
            std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            parse_markdown_blocks(data, units.data(), uint32_t(units.size()), false);
            std::chrono::steady_clock::time_point blocks_done = std::chrono::steady_clock::now();
            for (uint32_t block = 0; block < data.blocks.size(); ++block) {
                MarkdownBlockKind kind = data.blocks[block].kind;
                if (kind == MarkdownBlockKind::Paragraph || kind == MarkdownBlockKind::Heading)
                    parse_markdown_inlines(data, units.data(), block, inlines);
            }
            std::chrono::steady_clock::time_point done = std::chrono::steady_clock::now();
            best_blocks = std::min(best_blocks, std::chrono::duration<double, std::milli>(blocks_done - start).count());
            best_all = std::min(best_all, std::chrono::duration<double, std::milli>(done - start).count());
        }
        std::printf("%zu bytes, %zu blocks: blocks %.2f ms, blocks and every inline %.2f ms (best of 10)\n", all.size(), data.blocks.size(),
                    best_blocks, best_all);
        return 0;
    }

    if (argc < 4 || std::strcmp(argv[1], "spec") != 0) {
        std::printf("usage: markdown_test spec <spec.json> <gfm-spec.txt> [example] | speed <spec.json>\n");
        return 1;
    }
    std::vector<SpecExample> examples;
    read_commonmark_spec(read_entire_file(argv[2]), examples);
    read_github_spec(read_entire_file(argv[3]), examples);
    int only = argc >= 5 ? std::atoi(argv[4]) : 0;

    MarkdownData data;
    int passed = 0, failed = 0;
    std::string last_section;
    int section_passed = 0, section_total = 0;
    for (const SpecExample &example : examples) {
        if (only && example.number != only)
            continue;
        if (example.section != last_section) {
            if (section_total && section_passed != section_total)
                std::printf("  %-40s %d/%d\n", last_section.c_str(), section_passed, section_total);
            last_section = example.section;
            section_passed = section_total = 0;
        }
        std::string html = markdown_to_html(data, utf8_to_utf16(example.markdown), example.is_extension);
        section_total += 1;
        if (html == example.html) {
            passed += 1;
            section_passed += 1;
            continue;
        }
        failed += 1;
        if (only || failed <= 400)
            std::printf("FAIL %s %d (%s)\n  markdown: %s\n  expected: %s\n  got:      %s\n", example.is_extension ? "GitHub" : "CommonMark",
                        example.number, example.section.c_str(), example.markdown.c_str(), example.html.c_str(), html.c_str());
    }
    if (section_total && section_passed != section_total)
        std::printf("  %-40s %d/%d\n", last_section.c_str(), section_passed, section_total);
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
