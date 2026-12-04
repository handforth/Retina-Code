// Markdown, read the way CommonMark 0.31.2 and GitHub read it. See Markdown.hpp.
//
// The block parse follows the reference implementation's line algorithm (cmark's blocks.c). For each line: walk the
// open containers from the document down, consuming each one's marker, until one doesn't match; try to open new
// blocks where the line starts one; then add what's left of the line to the open leaf, or as a lazy continuation of
// an open paragraph. Blocks are appended to MarkdownData::blocks as they open, so the array is in document order with
// every parent before its children, and only the chain of last children from the document down is ever open.

#include "Markdown.hpp"
#include "MarkdownTables.h"

#include <algorithm>
#include <cstring>

static const uint32_t TAB_STOP = 4;
static const uint32_t CODE_INDENT = 4;
static const uint32_t MAX_LINK_LABEL_LENGTH = 999;

//
// Characters.
//

static bool is_space_or_tab(char16_t c)
{
    return c == u' ' || c == u'\t';
}

static bool is_ascii_letter(char16_t c)
{
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z');
}

static bool is_ascii_digit(char16_t c)
{
    return c >= u'0' && c <= u'9';
}

static bool is_ascii_alphanumeric(char16_t c)
{
    return is_ascii_letter(c) || is_ascii_digit(c);
}

static char16_t ascii_lowercase(char16_t c)
{
    return c >= u'A' && c <= u'Z' ? char16_t(c + 32) : c;
}

// The ASCII punctuation characters, which a backslash escapes.
static bool is_ascii_punctuation(char16_t c)
{
    return (c >= u'!' && c <= u'/') || (c >= u':' && c <= u'@') || (c >= u'[' && c <= u'`') || (c >= u'{' && c <= u'~');
}

// Unicode whitespace as CommonMark counts it: the Zs category, tab, line feed, form feed and carriage return.
static bool is_unicode_whitespace(uint32_t c)
{
    return c == u' ' || c == u'\t' || c == u'\n' || c == u'\f' || c == u'\r' || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Unicode punctuation as CommonMark counts it: the P and S general categories.
static bool is_unicode_punctuation(uint32_t c)
{
    if (c < 0x80)
        return is_ascii_punctuation(char16_t(c));

    size_t low = 0, high = sizeof MARKDOWN_PUNCTUATION / sizeof MARKDOWN_PUNCTUATION[0];
    while (low < high) {
        size_t middle = (low + high) / 2;
        if (c > MARKDOWN_PUNCTUATION[middle].last)
            low = middle + 1;
        else if (c < MARKDOWN_PUNCTUATION[middle].first)
            high = middle;
        else
            return true;
    }
    return false;
}

// The code point at at, joining a surrogate pair, and how many units it takes.
static uint32_t code_point_at(const char16_t *text, uint32_t at, uint32_t end, uint32_t &length)
{
    char16_t first = text[at];
    if (first >= 0xD800 && first <= 0xDBFF && at + 1 < end && text[at + 1] >= 0xDC00 && text[at + 1] <= 0xDFFF) {
        length = 2;
        return 0x10000 + ((uint32_t(first) - 0xD800) << 10) + (uint32_t(text[at + 1]) - 0xDC00);
    }
    length = 1;
    return first;
}

// The code point that ends just before at.
static uint32_t code_point_before(const char16_t *text, uint32_t start, uint32_t at)
{
    char16_t last = text[at - 1];
    if (last >= 0xDC00 && last <= 0xDFFF && at - 1 > start && text[at - 2] >= 0xD800 && text[at - 2] <= 0xDBFF)
        return 0x10000 + ((uint32_t(text[at - 2]) - 0xD800) << 10) + (uint32_t(last) - 0xDC00);
    return last;
}

static void push_code_point(std::vector<char16_t> &out, uint32_t c)
{
    if (c >= 0x10000) {
        c -= 0x10000;
        out.push_back(char16_t(0xD800 + (c >> 10)));
        out.push_back(char16_t(0xDC00 + (c & 0x3FF)));
    } else {
        out.push_back(char16_t(c));
    }
}

static uint64_t hash_units(uint64_t hash, const char16_t *units, uint32_t length)
{
    for (uint32_t index = 0; index < length; ++index) {
        hash ^= units[index];
        hash *= 1099511628211ull;
    }
    return hash;
}

static const uint64_t FNV_OFFSET_BASIS = 14695981039346656037ull;

//
// The line being read.
//

// Where the parse is in the line it's reading. Columns count a tab to the next multiple of 4.
struct MarkdownLineState {
    const char16_t *units;
    uint32_t line_start, line_end;      // the line, without its '\n'
    uint32_t line_number;
    uint32_t offset;                    // the next unit to read
    uint32_t column;
    uint32_t first_nonspace;            // the first unit at or after offset that isn't a space or tab
    uint32_t first_nonspace_column;
    uint32_t indent;                    // columns from column to first_nonspace_column
    bool is_blank;                      // nothing but spaces and tabs from offset on
    bool partially_consumed_tab;        // the last advance took only some of a tab's columns
    uint32_t nonspace_found_at;         // the offset first_nonspace was found from, or UINT32_MAX
};

// The unit at at, or '\n' past the line's end, which every scan stops at.
static char16_t peek(const MarkdownLineState &line, uint32_t at)
{
    return at < line.line_end ? line.units[at] : u'\n';
}

static void find_first_nonspace(MarkdownLineState &line)
{
    if (line.nonspace_found_at == line.offset)
        return;
    line.nonspace_found_at = line.offset;

    uint32_t chars_to_tab = TAB_STOP - (line.column % TAB_STOP);
    line.first_nonspace = line.offset;
    line.first_nonspace_column = line.column;
    while (true) {
        char16_t c = peek(line, line.first_nonspace);
        if (c == u' ') {
            line.first_nonspace += 1;
            line.first_nonspace_column += 1;
            chars_to_tab -= 1;
            if (chars_to_tab == 0)
                chars_to_tab = TAB_STOP;
        } else if (c == u'\t') {
            line.first_nonspace += 1;
            line.first_nonspace_column += chars_to_tab;
            chars_to_tab = TAB_STOP;
        } else {
            break;
        }
    }

    line.indent = line.first_nonspace_column - line.column;
    line.is_blank = peek(line, line.first_nonspace) == u'\n';
}

// Moves count units, or with by_columns count columns, a tab's columns maybe only partly.
static void advance_offset(MarkdownLineState &line, uint32_t count, bool by_columns)
{
    while (count > 0 && line.offset < line.line_end) {
        char16_t c = line.units[line.offset];
        if (c == u'\t') {
            uint32_t chars_to_tab = TAB_STOP - (line.column % TAB_STOP);
            if (by_columns) {
                line.partially_consumed_tab = chars_to_tab > count;
                uint32_t columns = std::min(count, chars_to_tab);
                line.column += columns;
                line.offset += line.partially_consumed_tab ? 0 : 1;
                count -= columns;
            } else {
                line.partially_consumed_tab = false;
                line.column += chars_to_tab;
                line.offset += 1;
                count -= 1;
            }
        } else {
            line.partially_consumed_tab = false;
            line.offset += 1;
            line.column += 1;
            count -= 1;
        }
    }
}

//
// Scanning block starts.
//

// An ATX heading's opening: 1 to 6 '#' and then a space, a tab or the line's end. Returns the number of '#'.
static uint32_t scan_atx_heading_start(const MarkdownLineState &line, uint32_t at)
{
    uint32_t level = 0;
    while (level < 7 && peek(line, at + level) == u'#')
        level += 1;
    if (level == 0 || level > 6)
        return 0;

    char16_t after = peek(line, at + level);
    return after == u' ' || after == u'\t' || after == u'\n' ? level : 0;
}

// A code fence: three or more '`' or '~', and for backticks no backtick in the info string after. Returns its length.
static uint32_t scan_opening_code_fence(const MarkdownLineState &line, uint32_t at)
{
    char16_t fence = peek(line, at);
    if (fence != u'`' && fence != u'~')
        return 0;

    uint32_t length = 0;
    while (peek(line, at + length) == fence)
        length += 1;
    if (length < 3)
        return 0;

    if (fence == u'`') {
        for (uint32_t index = at + length; index < line.line_end; ++index) {
            if (line.units[index] == u'`')
                return 0;
        }
    }
    return length;
}

// A closing fence of fence characters at least as long as the opening, then only spaces and tabs.
static uint32_t scan_closing_code_fence(const MarkdownLineState &line, uint32_t at, char16_t fence)
{
    uint32_t length = 0;
    while (peek(line, at + length) == fence)
        length += 1;
    if (length < 3)
        return 0;

    for (uint32_t index = at + length; index < line.line_end; ++index) {
        if (!is_space_or_tab(line.units[index]))
            return 0;
    }
    return length;
}

// A setext heading's underline: '=' for level 1 or '-' for level 2, repeated, then only spaces and tabs.
static uint32_t scan_setext_underline(const MarkdownLineState &line, uint32_t at)
{
    char16_t c = peek(line, at);
    if (c != u'=' && c != u'-')
        return 0;

    uint32_t index = at;
    while (peek(line, index) == c)
        index += 1;
    while (is_space_or_tab(peek(line, index)))
        index += 1;
    if (peek(line, index) != u'\n')
        return 0;
    return c == u'=' ? 1 : 2;
}

// Three or more '*', '-' or '_', the same one, with only spaces and tabs between and after.
static bool scan_thematic_break(const MarkdownLineState &line, uint32_t at)
{
    char16_t c = peek(line, at);
    if (c != u'*' && c != u'-' && c != u'_')
        return false;

    uint32_t count = 0;
    for (uint32_t index = at; index < line.line_end; ++index) {
        char16_t each = line.units[index];
        if (each == c)
            count += 1;
        else if (!is_space_or_tab(each))
            return false;
    }
    return count >= 3;
}

// Whether the units from at match word, ignoring ASCII case.
static bool matches_ascii_word(const char16_t *units, uint32_t at, uint32_t end, const char *word)
{
    for (uint32_t index = 0; word[index]; ++index) {
        if (at + index >= end || ascii_lowercase(units[at + index]) != char16_t(word[index]))
            return false;
    }
    return true;
}

static const char *const HTML_BLOCK_TAGS[] = {
    "address", "article", "aside", "base", "basefont", "blockquote", "body", "caption", "center", "col", "colgroup",
    "dd", "details", "dialog", "dir", "div", "dl", "dt", "fieldset", "figcaption", "figure", "footer", "form", "frame",
    "frameset", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header", "hr", "html", "iframe", "legend", "li", "link",
    "main", "menu", "menuitem", "nav", "noframes", "ol", "optgroup", "option", "p", "param", "search", "section",
    "summary", "table", "tbody", "td", "tfoot", "th", "thead", "title", "tr", "track", "ul",
};

static const char *const HTML_RAW_TAGS[] = {"pre", "script", "style", "textarea"};

// A tag name from at: an ASCII letter, then letters, digits and '-'. Returns its length.
static uint32_t scan_tag_name(const char16_t *units, uint32_t at, uint32_t end)
{
    if (at >= end || !is_ascii_letter(units[at]))
        return 0;
    uint32_t index = at + 1;
    while (index < end && (is_ascii_alphanumeric(units[index]) || units[index] == u'-'))
        index += 1;
    return index - at;
}

static bool is_tag_name(const char16_t *units, uint32_t at, uint32_t length, const char *const *names, size_t count)
{
    for (size_t index = 0; index < count; ++index) {
        const char *name = names[index];
        uint32_t each = 0;
        while (each < length && name[each] && ascii_lowercase(units[at + each]) == char16_t(name[each]))
            each += 1;
        if (each == length && name[each] == 0)
            return true;
    }
    return false;
}

static bool is_html_whitespace(char16_t c)
{
    return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == u'\f';
}

// An HTML open tag from at, '<' included: its name, attributes with optional values, an optional '/', and '>'. The
// whitespace may hold line endings. Returns where the tag ends, after '>', or 0.
static uint32_t scan_html_open_tag(const char16_t *units, uint32_t at, uint32_t end)
{
    if (at >= end || units[at] != u'<')
        return 0;
    uint32_t index = at + 1;
    uint32_t name = scan_tag_name(units, index, end);
    if (!name)
        return 0;
    index += name;

    while (true) {
        uint32_t spaces = index;
        while (index < end && is_html_whitespace(units[index]))
            index += 1;
        if (index >= end)
            return 0;
        if (units[index] == u'>')
            return index + 1;
        if (units[index] == u'/')
            return index + 1 < end && units[index + 1] == u'>' ? index + 2 : 0;

        // An attribute needs whitespace before it: a name, then maybe '=' and a value.
        char16_t c = units[index];
        if (spaces == index || !(is_ascii_letter(c) || c == u'_' || c == u':'))
            return 0;
        index += 1;
        while (index < end && (is_ascii_alphanumeric(units[index]) || units[index] == u'_' || units[index] == u'.' ||
                               units[index] == u':' || units[index] == u'-'))
            index += 1;

        uint32_t before_value = index;
        while (index < end && is_html_whitespace(units[index]))
            index += 1;
        if (index >= end || units[index] != u'=') {
            index = before_value;
            continue;
        }
        index += 1;
        while (index < end && is_html_whitespace(units[index]))
            index += 1;
        if (index >= end)
            return 0;

        char16_t quote = units[index];
        if (quote == u'"' || quote == u'\'') {
            index += 1;
            while (index < end && units[index] != quote)
                index += 1;
            if (index >= end)
                return 0;
            index += 1;
        } else {
            uint32_t value_start = index;
            while (index < end && !is_html_whitespace(units[index]) && units[index] != u'"' && units[index] != u'\'' &&
                   units[index] != u'=' && units[index] != u'<' && units[index] != u'>' && units[index] != u'`')
                index += 1;
            if (index == value_start)
                return 0;
        }
    }
}

// An HTML closing tag from at: "</", a name, optional whitespace and '>'. Returns where it ends, or 0.
static uint32_t scan_html_closing_tag(const char16_t *units, uint32_t at, uint32_t end)
{
    if (at + 1 >= end || units[at] != u'<' || units[at + 1] != u'/')
        return 0;
    uint32_t index = at + 2;
    uint32_t name = scan_tag_name(units, index, end);
    if (!name)
        return 0;
    index += name;
    while (index < end && is_html_whitespace(units[index]))
        index += 1;
    return index < end && units[index] == u'>' ? index + 1 : 0;
}

// Which of the seven kinds of HTML block starts at at, or 0. The seventh, a complete tag alone on its line, can't
// interrupt a paragraph.
static uint8_t scan_html_block_start(const MarkdownLineState &line, uint32_t at, bool can_be_kind_7)
{
    const char16_t *units = line.units;
    uint32_t end = line.line_end;
    if (peek(line, at) != u'<')
        return 0;

    uint32_t after = at + 1;
    if (peek(line, after) == u'!') {
        if (peek(line, after + 1) == u'-' && peek(line, after + 2) == u'-')
            return 2;
        if (is_ascii_letter(peek(line, after + 1)))
            return 4;
        if (end - at >= 9 && std::u16string_view(units + at, 9) == u"<![CDATA[")
            return 5;
        return 0;
    }
    if (peek(line, after) == u'?')
        return 3;

    bool is_closing = peek(line, after) == u'/';
    uint32_t name_start = is_closing ? after + 1 : after;
    uint32_t name = scan_tag_name(units, name_start, end);
    if (name) {
        char16_t next = peek(line, name_start + name);
        bool ends_name = next == u' ' || next == u'\t' || next == u'\n' || next == u'>';
        if (!is_closing && ends_name && is_tag_name(units, name_start, name, HTML_RAW_TAGS, 4))
            return 1;
        bool ends_block_name = ends_name || (next == u'/' && peek(line, name_start + name + 1) == u'>');
        if (ends_block_name && is_tag_name(units, name_start, name, HTML_BLOCK_TAGS, sizeof HTML_BLOCK_TAGS / sizeof HTML_BLOCK_TAGS[0]))
            return 6;
    }

    if (!can_be_kind_7)
        return 0;
    uint32_t tag_end = is_closing ? scan_html_closing_tag(units, at, end) : scan_html_open_tag(units, at, end);
    if (!tag_end || (!is_closing && is_tag_name(units, name_start, name, HTML_RAW_TAGS, 4)))
        return 0;
    for (uint32_t index = tag_end; index < end; ++index) {
        if (!is_space_or_tab(units[index]))
            return 0;
    }
    return 7;
}

// Whether the line from at holds the end of an HTML block of kind 1 to 5.
static bool scan_html_block_end(const MarkdownLineState &line, uint32_t at, uint8_t kind)
{
    const char16_t *units = line.units;
    uint32_t end = line.line_end;
    for (uint32_t index = at; index < end; ++index) {
        switch (kind) {
            case 1:
                if (units[index] == u'<' && index + 1 < end && units[index + 1] == u'/') {
                    for (const char *name : HTML_RAW_TAGS) {
                        uint32_t length = uint32_t(std::strlen(name));
                        if (matches_ascii_word(units, index + 2, end, name) && index + 2 + length < end &&
                            units[index + 2 + length] == u'>')
                            return true;
                    }
                }
                break;
            case 2:
                if (units[index] == u'-' && index + 2 < end && units[index + 1] == u'-' && units[index + 2] == u'>')
                    return true;
                break;
            case 3:
                if (units[index] == u'?' && index + 1 < end && units[index + 1] == u'>')
                    return true;
                break;
            case 4:
                if (units[index] == u'>')
                    return true;
                break;
            case 5:
                if (units[index] == u']' && index + 2 < end && units[index + 1] == u']' && units[index + 2] == u'>')
                    return true;
                break;
        }
    }
    return false;
}

// A list marker from at: '-', '+' or '*', or up to 9 digits and '.' or ')', then a space, a tab or the line's end.
// One that would interrupt a paragraph must be followed by text, and an ordered one must start at 1. Returns the
// marker's length, and fills list.
static uint32_t scan_list_marker(const MarkdownLineState &line, uint32_t at, bool interrupts_paragraph, MarkdownListData &list)
{
    char16_t c = peek(line, at);
    uint32_t index = at;
    if (c == u'*' || c == u'-' || c == u'+') {
        index += 1;
        list.is_ordered = false;
        list.marker = c;
        list.start_number = 0;
    } else if (is_ascii_digit(c)) {
        uint32_t number = 0, digits = 0;
        while (digits < 9 && is_ascii_digit(peek(line, index))) {
            number = number * 10 + uint32_t(peek(line, index) - u'0');
            index += 1;
            digits += 1;
        }
        char16_t delimiter = peek(line, index);
        if ((delimiter != u'.' && delimiter != u')') || (interrupts_paragraph && number != 1))
            return 0;
        index += 1;
        list.is_ordered = true;
        list.marker = delimiter;
        list.start_number = number;
    } else {
        return 0;
    }

    char16_t after = peek(line, index);
    if (after != u' ' && after != u'\t' && after != u'\n')
        return 0;
    if (interrupts_paragraph) {
        uint32_t text = index;
        while (is_space_or_tab(peek(line, text)))
            text += 1;
        if (peek(line, text) == u'\n')
            return 0;
    }
    return index - at;
}

//
// The block tree.
//

static bool is_container(MarkdownBlockKind kind)
{
    return kind == MarkdownBlockKind::Document || kind == MarkdownBlockKind::BlockQuote || kind == MarkdownBlockKind::List ||
           kind == MarkdownBlockKind::ListItem || kind == MarkdownBlockKind::FootnoteDefinition;
}

// Leaves that take the rest of every line given to them, so no new block can start inside them.
static bool takes_lines(MarkdownBlockKind kind)
{
    return kind == MarkdownBlockKind::Paragraph || kind == MarkdownBlockKind::Heading || kind == MarkdownBlockKind::CodeBlock ||
           kind == MarkdownBlockKind::HtmlBlock || kind == MarkdownBlockKind::Table || kind == MarkdownBlockKind::FrontMatter;
}

static bool can_contain(MarkdownBlockKind parent, MarkdownBlockKind child)
{
    if (parent == MarkdownBlockKind::List)
        return child == MarkdownBlockKind::ListItem;
    return is_container(parent) && child != MarkdownBlockKind::ListItem;
}

// The state of one parse: the data being filled and the line being read.
struct MarkdownParse {
    MarkdownData &data;
    MarkdownLineState line;
    uint32_t tip;                // the innermost open block
};

static void finish_block(MarkdownParse &parse, uint32_t block);

// The last line's end, for a block closing before this line is added.
static uint32_t previous_line_end(const MarkdownParse &parse)
{
    return parse.line.line_start > 0 ? parse.line.line_start - 1 : 0;
}

// Closes the tip and returns its parent, which becomes the tip.
static uint32_t close_tip(MarkdownParse &parse)
{
    uint32_t block = parse.tip;
    uint32_t parent = parse.data.blocks[block].parent;
    finish_block(parse, block);
    parse.tip = parent;
    return parent;
}

// Opens a block as the last child of parent, closing open blocks until one can hold it. It starts at the unit start.
static uint32_t add_block(MarkdownParse &parse, uint32_t parent, MarkdownBlockKind kind, uint32_t start)
{
    // Every open block below parent closes, as does parent itself while it can't hold the new one.
    while (parse.tip != parent)
        close_tip(parse);
    while (!can_contain(parse.data.blocks[parent].kind, kind))
        parent = close_tip(parse);

    MarkdownBlock block = {};
    block.kind = kind;
    block.is_open = true;
    block.parent = parent;
    block.next_sibling = NO_MARKDOWN_BLOCK;
    block.last_child = NO_MARKDOWN_BLOCK;
    block.first_line = parse.line.line_number;
    block.last_line = parse.line.line_number;
    block.lines_first = uint32_t(parse.data.lines.size());
    block.source_start = start;
    block.source_end = parse.line.line_end;

    uint32_t index = uint32_t(parse.data.blocks.size());
    MarkdownBlock &holder = parse.data.blocks[parent];
    if (holder.last_child != NO_MARKDOWN_BLOCK)
        parse.data.blocks[holder.last_child].next_sibling = index;
    holder.last_child = index;
    parse.data.blocks.push_back(block);
    parse.tip = index;
    return index;
}

// The block and every block holding it span the line being read.
static void note_line_in_block(MarkdownParse &parse, uint32_t block)
{
    for (uint32_t each = block; each != NO_MARKDOWN_BLOCK; each = parse.data.blocks[each].parent) {
        parse.data.blocks[each].last_line = parse.line.line_number;
        parse.data.blocks[each].source_end = parse.line.line_end;
    }
}

// Adds the rest of the line, from the offset, to the leaf.
static void add_line(MarkdownParse &parse, uint32_t block)
{
    MarkdownLineState &line = parse.line;
    MarkdownLine added = {line.offset, line.line_end, 0};
    if (line.partially_consumed_tab) {
        added.start += 1;
        added.virtual_spaces = TAB_STOP - (line.column % TAB_STOP);
    }
    parse.data.lines.push_back(added);
    parse.data.blocks[block].lines_count += 1;
    note_line_in_block(parse, block);
}

// Joins a leaf's lines with '\n' into data.content, virtual spaces as spaces, and notes where each joined line starts.
static void join_leaf_lines(MarkdownData &data, const char16_t *units, const MarkdownLine *lines, uint32_t count)
{
    data.content.clear();
    data.content_line_starts.clear();
    for (uint32_t index = 0; index < count; ++index) {
        const MarkdownLine &line = lines[index];
        if (index > 0)
            data.content.push_back(u'\n');
        data.content_line_starts.push_back(uint32_t(data.content.size()));
        for (uint32_t space = 0; space < line.virtual_spaces; ++space)
            data.content.push_back(u' ');
        data.content.insert(data.content.end(), units + line.start, units + line.end);
    }
}

//
// Links: labels, destinations and titles, as link reference definitions and inline links both read them.
//

// A character reference from at, '&' included: "&name;", "&#digits;" or "&#xhex;". Appends its characters to out and
// returns its length, or 0 when it isn't one.
static uint32_t decode_entity(const char16_t *text, uint32_t at, uint32_t end, std::vector<char16_t> &out)
{
    uint32_t index = at + 1;
    if (index < end && text[index] == u'#') {
        index += 1;
        bool is_hex = index < end && (text[index] == u'x' || text[index] == u'X');
        if (is_hex)
            index += 1;

        uint32_t value = 0, digits = 0;
        while (index < end) {
            char16_t c = text[index];
            uint32_t digit;
            if (is_ascii_digit(c))
                digit = uint32_t(c - u'0');
            else if (is_hex && ascii_lowercase(c) >= u'a' && ascii_lowercase(c) <= u'f')
                digit = uint32_t(ascii_lowercase(c) - u'a' + 10);
            else
                break;
            value = value * (is_hex ? 16 : 10) + digit;
            digits += 1;
            index += 1;
            if (digits > (is_hex ? 6u : 7u))
                return 0;
        }
        if (digits == 0 || index >= end || text[index] != u';')
            return 0;

        // Zero, surrogates and anything past Unicode's end become the replacement character.
        if (value == 0 || (value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF)
            value = 0xFFFD;
        push_code_point(out, value);
        return index + 1 - at;
    }

    // A name: letters and digits, at most 32, then ';'.
    uint32_t name_start = index;
    while (index < end && index - name_start < 32 && is_ascii_alphanumeric(text[index]))
        index += 1;
    uint32_t name_length = index - name_start;
    if (name_length == 0 || index >= end || text[index] != u';')
        return 0;

    char name[33];
    for (uint32_t each = 0; each < name_length; ++each)
        name[each] = char(text[name_start + each]);
    name[name_length] = 0;
    size_t low = 0, high = sizeof MARKDOWN_ENTITIES / sizeof MARKDOWN_ENTITIES[0];
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = std::strcmp(MARKDOWN_ENTITIES[middle].name, name);
        if (order < 0) {
            low = middle + 1;
        } else if (order > 0) {
            high = middle;
        } else {
            for (const char16_t *c = MARKDOWN_ENTITIES[middle].characters; *c; ++c)
                out.push_back(*c);
            return index + 1 - at;
        }
    }
    return 0;
}

// Appends text with backslash escapes and character references resolved, as destinations, titles and info strings
// show.
static void append_unescaped(std::vector<char16_t> &out, const char16_t *text, uint32_t start, uint32_t end)
{
    uint32_t index = start;
    while (index < end) {
        char16_t c = text[index];
        if (c == u'\\' && index + 1 < end && is_ascii_punctuation(text[index + 1])) {
            out.push_back(text[index + 1]);
            index += 2;
            continue;
        }
        if (c == u'&') {
            uint32_t length = decode_entity(text, index, end, out);
            if (length) {
                index += length;
                continue;
            }
        }
        out.push_back(c);
        index += 1;
    }
}

// A link label from at, '[' included: up to 999 characters, no unescaped brackets, not only whitespace. Returns where
// it ends, after ']', or 0.
static uint32_t scan_link_label(const char16_t *text, uint32_t at, uint32_t end)
{
    if (at >= end || text[at] != u'[')
        return 0;
    uint32_t index = at + 1;
    bool has_text = false;
    while (index < end && index - at - 1 <= MAX_LINK_LABEL_LENGTH) {
        char16_t c = text[index];
        if (c == u'[')
            return 0;
        if (c == u']')
            return has_text ? index + 1 : 0;
        if (c == u'\\' && index + 1 < end && is_ascii_punctuation(text[index + 1])) {
            index += 2;
            has_text = true;
            continue;
        }
        if (!is_unicode_whitespace(c))
            has_text = true;
        index += 1;
    }
    return 0;
}

// Appends a label's full Unicode case folding, its whitespace runs as one space and none at its ends, so labels that
// differ only in case and spacing match.
static void append_normalized_label(std::vector<char16_t> &out, const char16_t *text, uint32_t start, uint32_t end)
{
    size_t out_start = out.size();
    bool in_space = false;
    uint32_t index = start;
    while (index < end) {
        uint32_t length;
        uint32_t c = code_point_at(text, index, end, length);
        index += length;
        if (is_unicode_whitespace(c)) {
            in_space = true;
            continue;
        }
        if (in_space && out.size() > out_start)
            out.push_back(u' ');
        in_space = false;

        if (c < 0x80) {
            out.push_back(ascii_lowercase(char16_t(c)));
            continue;
        }
        size_t low = 0, high = sizeof MARKDOWN_CASE_FOLDS / sizeof MARKDOWN_CASE_FOLDS[0];
        const char16_t *folded = nullptr;
        while (low < high) {
            size_t middle = (low + high) / 2;
            if (MARKDOWN_CASE_FOLDS[middle].code_point < c)
                low = middle + 1;
            else if (MARKDOWN_CASE_FOLDS[middle].code_point > c)
                high = middle;
            else {
                folded = MARKDOWN_CASE_FOLDS[middle].folded;
                break;
            }
        }
        if (folded) {
            for (const char16_t *each = folded; *each; ++each)
                out.push_back(*each);
        } else {
            push_code_point(out, c);
        }
    }
}

// Spaces and tabs, at most one line ending, then spaces and tabs again.
static uint32_t skip_spaces_and_one_line_ending(const char16_t *text, uint32_t at, uint32_t end)
{
    uint32_t index = at;
    while (index < end && is_space_or_tab(text[index]))
        index += 1;
    if (index < end && text[index] == u'\n') {
        index += 1;
        while (index < end && is_space_or_tab(text[index]))
            index += 1;
    }
    return index;
}

// A link destination from at: "<...>" without line endings or unescaped '<' and '>', or a run without spaces or
// control characters whose parentheses balance. Sets the destination's start and end, without the brackets, and
// returns where it ends, or NO_MARKDOWN_BLOCK when there isn't one.
static uint32_t scan_link_destination(const char16_t *text, uint32_t at, uint32_t end, uint32_t &start, uint32_t &stop)
{
    if (at < end && text[at] == u'<') {
        uint32_t index = at + 1;
        while (index < end) {
            char16_t c = text[index];
            if (c == u'>') {
                start = at + 1;
                stop = index;
                return index + 1;
            }
            if (c == u'\n' || c == u'<')
                return NO_MARKDOWN_BLOCK;
            index += c == u'\\' && index + 1 < end && is_ascii_punctuation(text[index + 1]) ? 2 : 1;
        }
        return NO_MARKDOWN_BLOCK;
    }

    uint32_t index = at;
    uint32_t depth = 0;
    while (index < end) {
        char16_t c = text[index];
        if (c == u'\\' && index + 1 < end && is_ascii_punctuation(text[index + 1])) {
            index += 2;
            continue;
        }
        if (c == u'(') {
            depth += 1;
            if (depth > 32)
                return NO_MARKDOWN_BLOCK;
        } else if (c == u')') {
            if (depth == 0)
                break;
            depth -= 1;
        } else if (c <= u' ' || c == 0x7F) {
            break;
        }
        index += 1;
    }
    if (index == at || depth != 0)
        return NO_MARKDOWN_BLOCK;
    start = at;
    stop = index;
    return index;
}

// A link title from at: "...", '...' or (...), with escapes. Sets the title's start and end, without the quotes, and
// returns where it ends, or 0.
static uint32_t scan_link_title(const char16_t *text, uint32_t at, uint32_t end, uint32_t &start, uint32_t &stop)
{
    if (at >= end)
        return 0;
    char16_t open = text[at];
    char16_t close = open == u'(' ? u')' : open;
    if (open != u'"' && open != u'\'' && open != u'(')
        return 0;

    uint32_t index = at + 1;
    while (index < end) {
        char16_t c = text[index];
        if (c == u'\\' && index + 1 < end && is_ascii_punctuation(text[index + 1])) {
            index += 2;
            continue;
        }
        if (c == close) {
            start = at + 1;
            stop = index;
            return index + 1;
        }
        if (open == u'(' && c == u'(')
            return 0;
        index += 1;
    }
    return 0;
}

// The link reference definition with this normalized label, or NO_MARKDOWN_BLOCK. The hash finds it, and comparing
// the labels makes sure.
static uint32_t find_link_definition(const MarkdownData &data, const char16_t *label, uint32_t length)
{
    std::unordered_map<uint64_t, uint32_t>::const_iterator found = data.link_definition_indexes.find(hash_units(FNV_OFFSET_BASIS, label, length));
    if (found == data.link_definition_indexes.end())
        return NO_MARKDOWN_BLOCK;

    uint32_t index = found->second;
    uint32_t start = data.link_definition_labels[2 * index], kept_length = data.link_definition_labels[2 * index + 1];
    if (kept_length != length || std::memcmp(data.label_text.data() + start, label, length * sizeof(char16_t)) != 0)
        return NO_MARKDOWN_BLOCK;
    return index;
}

// Keeps a link reference definition, unless its label has one already: the first wins. The label is between
// label_start and label_end in text, and the destination and title are decoded as they're kept.
static void add_link_definition(MarkdownData &data, const char16_t *text, uint32_t label_start, uint32_t label_end,
                                uint32_t destination_start, uint32_t destination_end, uint32_t title_start, uint32_t title_end)
{
    uint32_t normalized_start = uint32_t(data.label_text.size());
    append_normalized_label(data.label_text, text, label_start, label_end);
    uint32_t normalized_length = uint32_t(data.label_text.size()) - normalized_start;
    if (find_link_definition(data, data.label_text.data() + normalized_start, normalized_length) != NO_MARKDOWN_BLOCK) {
        data.label_text.resize(normalized_start);
        return;
    }

    MarkdownLinkDefinition definition;
    definition.destination_start = uint32_t(data.definition_text.size());
    append_unescaped(data.definition_text, text, destination_start, destination_end);
    definition.destination_length = uint32_t(data.definition_text.size()) - definition.destination_start;
    definition.title_start = uint32_t(data.definition_text.size());
    append_unescaped(data.definition_text, text, title_start, title_end);
    definition.title_length = uint32_t(data.definition_text.size()) - definition.title_start;

    uint32_t index = uint32_t(data.link_definitions.size());
    data.link_definitions.push_back(definition);
    data.link_definition_labels.push_back(normalized_start);
    data.link_definition_labels.push_back(normalized_length);
    data.link_definition_indexes[hash_units(FNV_OFFSET_BASIS, data.label_text.data() + normalized_start, normalized_length)] = index;
}

// Reads link reference definitions from the start of a paragraph's text in data.content, keeping the first of each
// label. Returns where the definitions end, at the start of a line, or 0 when the paragraph doesn't start with one.
static uint32_t read_link_definitions(MarkdownData &data)
{
    const char16_t *text = data.content.data();
    uint32_t end = uint32_t(data.content.size());
    uint32_t consumed = 0;
    while (consumed < end && text[consumed] == u'[') {
        uint32_t label_end = scan_link_label(text, consumed, end);
        if (!label_end || label_end >= end || text[label_end] != u':')
            break;

        uint32_t destination_start = 0, destination_end = 0;
        uint32_t index = skip_spaces_and_one_line_ending(text, label_end + 1, end);
        uint32_t after_destination = scan_link_destination(text, index, end, destination_start, destination_end);
        if (after_destination == NO_MARKDOWN_BLOCK)
            break;

        // A title needs whitespace before it, and after it nothing but spaces to the line's end. Without one that
        // fits, the definition ends after the destination, if only spaces follow it there.
        uint32_t title_start = 0, title_end = 0;
        uint32_t before_title = skip_spaces_and_one_line_ending(text, after_destination, end);
        uint32_t after_title = before_title > after_destination ? scan_link_title(text, before_title, end, title_start, title_end) : 0;
        uint32_t line_end = after_title;
        if (after_title) {
            while (line_end < end && is_space_or_tab(text[line_end]))
                line_end += 1;
            if (line_end < end && text[line_end] != u'\n')
                after_title = 0;
        }
        if (!after_title) {
            title_start = title_end = 0;
            line_end = after_destination;
            while (line_end < end && is_space_or_tab(text[line_end]))
                line_end += 1;
            if (line_end < end && text[line_end] != u'\n')
                break;
        }
        uint32_t definition_start = consumed;
        consumed = line_end < end ? line_end + 1 : end;
        add_link_definition(data, text, definition_start + 1, label_end - 1, destination_start, destination_end,
                            title_start, title_end);
    }
    return consumed;
}

//
// GitHub's tables and footnote definitions.
//

// Splits a table row into cells at each '|' that no backslash escapes, without the pipes at its ends or the spaces
// around each cell. Returns how many cells there are.
static uint32_t split_table_row(const char16_t *units, uint32_t start, uint32_t end, std::vector<uint32_t> &cell_starts,
                                std::vector<uint32_t> &cell_ends)
{
    cell_starts.clear();
    cell_ends.clear();
    while (start < end && is_space_or_tab(units[start]))
        start += 1;
    while (end > start && is_space_or_tab(units[end - 1]))
        end -= 1;
    if (start < end && units[start] == u'|')
        start += 1;
    if (end > start && units[end - 1] == u'|' && !(end - 1 > start && units[end - 2] == u'\\'))
        end -= 1;
    if (start >= end && (start == 0 || units[start - 1] != u'|'))
        return 0;

    uint32_t cell = start;
    uint32_t index = start;
    while (true) {
        if (index >= end || units[index] == u'|') {
            uint32_t cell_start = cell, cell_end = index;
            while (cell_start < cell_end && is_space_or_tab(units[cell_start]))
                cell_start += 1;
            while (cell_end > cell_start && is_space_or_tab(units[cell_end - 1]))
                cell_end -= 1;
            cell_starts.push_back(cell_start);
            cell_ends.push_back(cell_end);
            if (index >= end)
                break;
            cell = index + 1;
        } else if (units[index] == u'\\' && index + 1 < end) {
            index += 1;
        }
        index += 1;
    }
    return uint32_t(cell_starts.size());
}

// A table's delimiter row: cells of '-' with an optional ':' at either end, which says the column's alignment.
// Appends the alignments to data.table_alignments and returns how many columns, or 0 when it isn't one.
static uint32_t read_table_delimiter_row(MarkdownData &data, const MarkdownLineState &line, uint32_t at)
{
    // Only '|', ':', '-', spaces and tabs. A row of only '-' and spaces, without a pipe, is a setext underline or a
    // thematic break instead.
    bool has_pipe = false;
    for (uint32_t index = at; index < line.line_end; ++index) {
        char16_t c = line.units[index];
        if (c != u'|' && c != u':' && c != u'-' && !is_space_or_tab(c))
            return 0;
        has_pipe = has_pipe || c == u'|';
    }
    uint32_t count = split_table_row(line.units, at, line.line_end, data.cell_starts, data.cell_ends);
    if (count == 0 || (!has_pipe && count == 1 && data.cell_ends[0] - data.cell_starts[0] < 2))
        return 0;

    size_t first = data.table_alignments.size();
    for (uint32_t cell = 0; cell < count; ++cell) {
        uint32_t start = data.cell_starts[cell], end = data.cell_ends[cell];
        bool is_left = start < end && line.units[start] == u':';
        bool is_right = end > start && line.units[end - 1] == u':' && end - 1 > start - (is_left ? 0 : 1);
        uint32_t dashes_start = start + (is_left ? 1 : 0), dashes_end = end - (is_right ? 1 : 0);
        bool is_valid = dashes_start < dashes_end;
        for (uint32_t index = dashes_start; index < dashes_end; ++index)
            is_valid = is_valid && line.units[index] == u'-';
        if (!is_valid) {
            data.table_alignments.resize(first);
            return 0;
        }
        MarkdownTableAlignment alignment = is_left && is_right ? MarkdownTableAlignment::Center
                                          : is_left            ? MarkdownTableAlignment::Left
                                          : is_right           ? MarkdownTableAlignment::Right
                                                               : MarkdownTableAlignment::None;
        data.table_alignments.push_back(alignment);
    }
    return count;
}

// A footnote definition's start: "[^", a label without spaces or ']', and "]:". Returns its length.
static uint32_t scan_footnote_definition(const MarkdownLineState &line, uint32_t at)
{
    if (peek(line, at) != u'[' || peek(line, at + 1) != u'^')
        return 0;
    uint32_t index = at + 2;
    while (index < line.line_end && line.units[index] != u']' && !is_space_or_tab(line.units[index]))
        index += 1;
    if (index == at + 2 || peek(line, index) != u']' || peek(line, index + 1) != u':')
        return 0;
    return index + 2 - at;
}

static uint64_t hash_footnote_label(MarkdownData &data, const char16_t *units, uint32_t start, uint32_t end)
{
    size_t kept = data.label_text.size();
    append_normalized_label(data.label_text, units, start, end);
    uint64_t hash = hash_units(FNV_OFFSET_BASIS, data.label_text.data() + kept, uint32_t(data.label_text.size() - kept));
    data.label_text.resize(kept);
    return hash;
}

//
// Closing blocks.
//

// Whether a block's last line was blank, or a list's or item's last descendant's was.
static bool ends_with_blank_line(const MarkdownData &data, uint32_t block)
{
    uint32_t each = block;
    while (each != NO_MARKDOWN_BLOCK) {
        const MarkdownBlock &looked_at = data.blocks[each];
        if (looked_at.last_line_blank)
            return true;
        if (looked_at.kind != MarkdownBlockKind::List && looked_at.kind != MarkdownBlockKind::ListItem)
            return false;
        each = looked_at.last_child;
    }
    return false;
}

// Reads the link reference definitions off a paragraph's start. Says whether it has text left.
static bool read_paragraph_definitions(MarkdownParse &parse, uint32_t paragraph)
{
    MarkdownData &data = parse.data;
    MarkdownBlock &block = data.blocks[paragraph];
    if (block.lines_count == 0)
        return false;
    const MarkdownLine &first = data.lines[block.lines_first];
    if (first.virtual_spaces > 0 || first.start >= first.end || parse.line.units[first.start] != u'[')
        return true;
    join_leaf_lines(data, parse.line.units, &data.lines[block.lines_first], block.lines_count);
    uint32_t consumed = read_link_definitions(data);
    if (consumed > 0)
        data.definition_starts.push_back(block.source_start);

    // Definitions end at a line's start, so whole lines go.
    uint32_t consumed_lines = 0;
    while (consumed_lines < block.lines_count && data.content_line_starts[consumed_lines] < consumed)
        consumed_lines += 1;
    block.lines_first += consumed_lines;
    block.lines_count -= consumed_lines;

    for (size_t index = consumed; index < data.content.size(); ++index) {
        if (!is_space_or_tab(data.content[index]) && data.content[index] != u'\n')
            return true;
    }
    return false;
}

// Removes the last block, a paragraph that held only link reference definitions. Its lines stay unused. Its previous
// sibling is the nearest block before it with the same parent, past that sibling's own descendants.
static void remove_last_block(MarkdownData &data, uint32_t index)
{
    uint32_t parent = data.blocks[index].parent;
    uint32_t previous = index - 1;
    while (previous != parent && data.blocks[previous].parent != parent)
        previous -= 1;
    if (previous == parent) {
        data.blocks[parent].last_child = NO_MARKDOWN_BLOCK;
    } else {
        data.blocks[previous].next_sibling = NO_MARKDOWN_BLOCK;
        data.blocks[parent].last_child = previous;
    }
    data.blocks.pop_back();
}

static bool is_blank_line(const char16_t *units, const MarkdownLine &line)
{
    for (uint32_t index = line.start; index < line.end; ++index) {
        if (!is_space_or_tab(units[index]))
            return false;
    }
    return true;
}

// GitHub's alert names, after "[!".
static const char *const MARKDOWN_ALERT_NAMES[] = {"note", "tip", "important", "warning", "caution"};

// What closing a block settles: a paragraph's link reference definitions, which leave the paragraph out when they're
// all it held; an indented code block's trailing blank lines; a list's tightness; a task item's check box; and a block
// quote's alert.
static void finish_block(MarkdownParse &parse, uint32_t index)
{
    MarkdownData &data = parse.data;
    const char16_t *units = parse.line.units;
    data.blocks[index].is_open = false;

    switch (data.blocks[index].kind) {
        case MarkdownBlockKind::Paragraph:
            if (!read_paragraph_definitions(parse, index)) {
                remove_last_block(data, index);
                return;
            }
            break;

        case MarkdownBlockKind::CodeBlock: {
            MarkdownBlock &block = data.blocks[index];
            while (block.code.fence_char == 0 && block.lines_count > 0 &&
                   is_blank_line(units, data.lines[block.lines_first + block.lines_count - 1]))
                block.lines_count -= 1;
            break;
        }

        // Loose when an item that isn't the last ends with a blank line, or blank lines come between an item's
        // blocks.
        case MarkdownBlockKind::List: {
            bool is_tight = true;
            uint32_t item = data.blocks[index].last_child != NO_MARKDOWN_BLOCK ? index + 1 : NO_MARKDOWN_BLOCK;
            while (item != NO_MARKDOWN_BLOCK && is_tight) {
                const MarkdownBlock &looked_at = data.blocks[item];
                if (looked_at.last_line_blank && looked_at.next_sibling != NO_MARKDOWN_BLOCK)
                    is_tight = false;
                uint32_t child = looked_at.last_child != NO_MARKDOWN_BLOCK ? item + 1 : NO_MARKDOWN_BLOCK;
                while (child != NO_MARKDOWN_BLOCK && is_tight) {
                    bool is_followed = looked_at.next_sibling != NO_MARKDOWN_BLOCK || data.blocks[child].next_sibling != NO_MARKDOWN_BLOCK;
                    if (is_followed && ends_with_blank_line(data, child))
                        is_tight = false;
                    child = data.blocks[child].next_sibling;
                }
                item = looked_at.next_sibling;
            }
            data.blocks[index].list.is_tight = is_tight;
            break;
        }

        // A task item's first paragraph starts with "[ ]", "[x]" or "[X]" and a space, which become its check box.
        case MarkdownBlockKind::ListItem: {
            MarkdownBlock &block = data.blocks[index];
            block.item.task = 0;
            if (block.last_child == NO_MARKDOWN_BLOCK || data.blocks[index + 1].kind != MarkdownBlockKind::Paragraph)
                break;
            const MarkdownBlock &paragraph = data.blocks[index + 1];
            MarkdownLine &line = data.lines[paragraph.lines_first];
            uint32_t start = line.start;
            if (line.virtual_spaces == 0 && line.end - start >= 4 && units[start] == u'[' && units[start + 2] == u']' &&
                (units[start + 1] == u' ' || units[start + 1] == u'x' || units[start + 1] == u'X') && is_space_or_tab(units[start + 3])) {
                block.item.task = units[start + 1] == u' ' ? 1 : 2;
                line.start += 4;
            }
            break;
        }

        // GitHub's alerts: a block quote whose first line is "[!NOTE]", "[!TIP]", "[!IMPORTANT]", "[!WARNING]" or
        // "[!CAUTION]", in any case. The line becomes the alert's title.
        case MarkdownBlockKind::BlockQuote: {
            MarkdownBlock &block = data.blocks[index];
            if (block.last_child == NO_MARKDOWN_BLOCK || data.blocks[index + 1].kind != MarkdownBlockKind::Paragraph)
                break;
            MarkdownBlock &paragraph = data.blocks[index + 1];
            const MarkdownLine &line = data.lines[paragraph.lines_first];
            uint32_t end = line.end;
            while (end > line.start && is_space_or_tab(units[end - 1]))
                end -= 1;
            if (end - line.start < 4 || units[line.start] != u'[' || units[line.start + 1] != u'!' || units[end - 1] != u']')
                break;
            for (uint8_t alert = 0; alert < 5; ++alert) {
                const char *name = MARKDOWN_ALERT_NAMES[alert];
                if (std::strlen(name) == end - line.start - 3 && matches_ascii_word(units, line.start + 2, end - 1, name)) {
                    block.alert = MarkdownAlert(alert + 1);
                    paragraph.lines_first += 1;
                    paragraph.lines_count -= 1;
                }
            }
            break;
        }

        default:
            break;
    }

}

//
// Reading lines.
//

// An ATX heading's closing '#'s go, with the spaces before them, when spaces come before them or they're all there is.
// Trailing spaces go either way.
static void remove_closing_hashes(const char16_t *units, MarkdownLine &line)
{
    uint32_t end = line.end;
    while (end > line.start && is_space_or_tab(units[end - 1]))
        end -= 1;
    uint32_t hashes = end;
    while (hashes > line.start && units[hashes - 1] == u'#')
        hashes -= 1;
    if (hashes < end && (hashes == line.start || is_space_or_tab(units[hashes - 1]))) {
        end = hashes;
        while (end > line.start && is_space_or_tab(units[end - 1]))
            end -= 1;
    }
    line.end = end;
}

// Reads one line: the open blocks it continues, the blocks it starts, and the text left for a leaf.
static void parse_line(MarkdownParse &parse)
{
    MarkdownData &data = parse.data;
    MarkdownLineState &line = parse.line;
    const char16_t *units = line.units;

    // The open blocks the line continues, each taking its marker, from the document down.
    uint32_t container = 0;
    bool all_matched = true;
    while (data.blocks[container].last_child != NO_MARKDOWN_BLOCK && data.blocks[data.blocks[container].last_child].is_open) {
        uint32_t child = data.blocks[container].last_child;
        const MarkdownBlock &block = data.blocks[child];
        find_first_nonspace(line);
        bool matched = true;
        switch (block.kind) {
            case MarkdownBlockKind::BlockQuote:
                matched = line.indent <= 3 && peek(line, line.first_nonspace) == u'>';
                if (matched) {
                    advance_offset(line, line.indent + 1, true);
                    if (is_space_or_tab(peek(line, line.offset)))
                        advance_offset(line, 1, true);
                }
                break;

            case MarkdownBlockKind::ListItem:
                if (line.indent >= block.item.content_column)
                    advance_offset(line, block.item.content_column, true);
                else if (line.is_blank && block.last_child != NO_MARKDOWN_BLOCK)
                    advance_offset(line, line.first_nonspace - line.offset, false);
                else
                    matched = false;
                break;

            case MarkdownBlockKind::FootnoteDefinition:
                if (line.indent >= CODE_INDENT)
                    advance_offset(line, CODE_INDENT, true);
                else if (line.is_blank)
                    advance_offset(line, line.first_nonspace - line.offset, false);
                else
                    matched = false;
                break;

            case MarkdownBlockKind::CodeBlock:
                if (block.code.fence_char == 0) {
                    if (line.indent >= CODE_INDENT)
                        advance_offset(line, CODE_INDENT, true);
                    else if (line.is_blank)
                        advance_offset(line, line.first_nonspace - line.offset, false);
                    else
                        matched = false;
                } else {
                    // A closing fence ends the block and the line.
                    uint32_t closing = 0;
                    if (line.indent <= 3 && peek(line, line.first_nonspace) == block.code.fence_char)
                        closing = scan_closing_code_fence(line, line.first_nonspace, block.code.fence_char);
                    if (closing >= block.code.fence_length) {
                        note_line_in_block(parse, child);
                        close_tip(parse);
                        return;
                    }
                    for (uint32_t spaces = block.code.fence_indent; spaces > 0 && is_space_or_tab(peek(line, line.offset)); --spaces)
                        advance_offset(line, 1, true);
                }
                break;

            case MarkdownBlockKind::Heading:
            case MarkdownBlockKind::ThematicBreak:
                matched = false;
                break;

            case MarkdownBlockKind::HtmlBlock:
                matched = block.html_kind <= 5 || !line.is_blank;
                break;

            case MarkdownBlockKind::Paragraph:
            case MarkdownBlockKind::Table:
                matched = !line.is_blank;
                break;

            default:
                break;
        }
        if (!matched) {
            all_matched = false;
            break;
        }
        container = child;
    }
    uint32_t last_matched = container;

    // The blocks the line starts, inside the innermost block it continued.
    MarkdownBlockKind container_kind = data.blocks[container].kind;
    bool maybe_lazy = data.blocks[parse.tip].kind == MarkdownBlockKind::Paragraph;
    while (container_kind != MarkdownBlockKind::CodeBlock && container_kind != MarkdownBlockKind::HtmlBlock) {
        find_first_nonspace(line);
        bool is_indented = line.indent >= CODE_INDENT;
        uint32_t at = line.first_nonspace;
        char16_t c = peek(line, at);
        MarkdownListData list = {};
        uint32_t length;
        uint8_t html_kind;

        if (!is_indented && c == u'>') {
            advance_offset(line, at + 1 - line.offset, false);
            if (is_space_or_tab(peek(line, line.offset)))
                advance_offset(line, 1, true);
            container = add_block(parse, container, MarkdownBlockKind::BlockQuote, at);
        } else if (!is_indented && (length = scan_atx_heading_start(line, at)) != 0) {
            advance_offset(line, at + length - line.offset, false);
            container = add_block(parse, container, MarkdownBlockKind::Heading, at);
            data.blocks[container].heading_level = uint8_t(length);
        } else if (!is_indented && (length = scan_opening_code_fence(line, at)) != 0) {
            container = add_block(parse, container, MarkdownBlockKind::CodeBlock, at);
            MarkdownCodeData &code = data.blocks[container].code;
            code.fence_char = c;
            code.fence_length = length;
            code.fence_indent = at - line.offset;
            code.info_start = at + length;
            code.info_end = line.line_end;
            while (code.info_start < code.info_end && is_space_or_tab(units[code.info_start]))
                code.info_start += 1;
            while (code.info_end > code.info_start && is_space_or_tab(units[code.info_end - 1]))
                code.info_end -= 1;
            advance_offset(line, line.line_end - line.offset, false);
        } else if (!is_indented && (html_kind = scan_html_block_start(line, at, container_kind != MarkdownBlockKind::Paragraph)) != 0) {
            container = add_block(parse, container, MarkdownBlockKind::HtmlBlock, at);
            data.blocks[container].html_kind = html_kind;
        } else if (!is_indented && container_kind == MarkdownBlockKind::Paragraph && (length = scan_setext_underline(line, at)) != 0) {
            // A paragraph that held only link reference definitions doesn't become a heading, and the underline is
            // its text.
            if (read_paragraph_definitions(parse, container)) {
                data.blocks[container].kind = MarkdownBlockKind::Heading;
                data.blocks[container].heading_level = uint8_t(length);
                note_line_in_block(parse, container);
                advance_offset(line, line.line_end - line.offset, false);
            }
        } else if (!is_indented && !(container_kind == MarkdownBlockKind::Paragraph && !all_matched) && scan_thematic_break(line, at)) {
            container = add_block(parse, container, MarkdownBlockKind::ThematicBreak, at);
            note_line_in_block(parse, container);
            advance_offset(line, line.line_end - line.offset, false);
        } else if (!is_indented && (length = scan_footnote_definition(line, at)) != 0) {
            container = add_block(parse, container, MarkdownBlockKind::FootnoteDefinition, at);
            MarkdownFootnoteData &footnote = data.blocks[container].footnote;
            footnote.label_start = at + 2;
            footnote.label_end = at + length - 2;
            uint64_t hash = hash_footnote_label(data, units, footnote.label_start, footnote.label_end);
            if (data.footnote_indexes.find(hash) == data.footnote_indexes.end())
                data.footnote_indexes[hash] = container;
            advance_offset(line, at + length - line.offset, false);
        } else if ((!is_indented || container_kind == MarkdownBlockKind::List) && line.indent < CODE_INDENT &&
                   (length = scan_list_marker(line, at, container_kind == MarkdownBlockKind::Paragraph, list)) != 0) {
            // The item's text starts one to four spaces after its marker. Five or more, or none before the line's
            // end, and it starts one space after, the rest being indented code or a blank first line.
            uint32_t marker_indent = line.indent;
            advance_offset(line, at + length - line.offset, false);
            uint32_t saved_offset = line.offset, saved_column = line.column;
            bool saved_partial_tab = line.partially_consumed_tab;
            while (line.column - saved_column <= 5 && is_space_or_tab(peek(line, line.offset)))
                advance_offset(line, 1, true);
            uint32_t spaces = line.column - saved_column;
            uint32_t padding = length + spaces;
            if (spaces >= 5 || spaces < 1 || peek(line, line.offset) == u'\n') {
                padding = length + 1;
                line.offset = saved_offset;
                line.column = saved_column;
                line.partially_consumed_tab = saved_partial_tab;
                line.nonspace_found_at = UINT32_MAX;
                if (spaces > 0)
                    advance_offset(line, 1, true);
            }

            // A list holds items of one kind: the same bullet, or the same delimiter after the numbers.
            const MarkdownBlock &holder = data.blocks[container];
            if (holder.kind != MarkdownBlockKind::List || holder.list.is_ordered != list.is_ordered || holder.list.marker != list.marker) {
                container = add_block(parse, container, MarkdownBlockKind::List, at);
                data.blocks[container].list = list;
            }
            container = add_block(parse, container, MarkdownBlockKind::ListItem, at);
            data.blocks[container].item.content_column = marker_indent + padding;
            note_line_in_block(parse, container);
        } else if (is_indented && !maybe_lazy && !line.is_blank) {
            advance_offset(line, CODE_INDENT, true);
            container = add_block(parse, container, MarkdownBlockKind::CodeBlock, at);
        } else if (!is_indented && container_kind == MarkdownBlockKind::Paragraph) {
            // A paragraph's last line is a table's header when this line is a delimiter row with as many cells.
            uint32_t alignments_first = uint32_t(data.table_alignments.size());
            uint32_t columns = read_table_delimiter_row(data, line, at);
            const MarkdownBlock &paragraph = data.blocks[container];
            uint32_t header = paragraph.lines_first + paragraph.lines_count - 1;
            if (columns == 0 || split_table_row(units, data.lines[header].start, data.lines[header].end, data.cell_starts, data.cell_ends) != columns) {
                data.table_alignments.resize(alignments_first);
                break;
            }

            if (paragraph.lines_count == 1) {
                data.blocks[container].kind = MarkdownBlockKind::Table;
            } else {
                // The paragraph ends a line before, and the table starts on the header's line, the one before this.
                MarkdownBlock &shortened = data.blocks[container];
                shortened.lines_count -= 1;
                shortened.last_line -= 1;
                shortened.source_end = data.lines[header - 1].end;
                uint32_t parent = close_tip(parse);
                container = add_block(parse, parent, MarkdownBlockKind::Table, data.lines[header].start);
                data.blocks[container].lines_first = header;
                data.blocks[container].lines_count = 1;
                data.blocks[container].first_line = line.line_number - 1;
            }
            data.blocks[container].table.alignments_first = alignments_first;
            data.blocks[container].table.column_count = columns;
            note_line_in_block(parse, container);
            advance_offset(line, line.line_end - line.offset, false);
        } else {
            break;
        }

        if (takes_lines(data.blocks[container].kind))
            break;
        container_kind = data.blocks[container].kind;
        maybe_lazy = false;
    }

    // Which blocks end with a blank line, for telling tight lists from loose ones. Block quotes, headings, thematic
    // breaks and fenced code don't count, nor an item's blank first line.
    find_first_nonspace(line);
    MarkdownBlock &holder = data.blocks[container];
    MarkdownBlockKind kind = holder.kind;
    if (line.is_blank && holder.last_child != NO_MARKDOWN_BLOCK)
        data.blocks[holder.last_child].last_line_blank = true;
    holder.last_line_blank = line.is_blank && kind != MarkdownBlockKind::BlockQuote && kind != MarkdownBlockKind::Heading &&
                             kind != MarkdownBlockKind::ThematicBreak &&
                             !(kind == MarkdownBlockKind::CodeBlock && holder.code.fence_char != 0) &&
                             !(kind == MarkdownBlockKind::ListItem && holder.last_child == NO_MARKDOWN_BLOCK && holder.first_line == line.line_number);
    for (uint32_t each = holder.parent; each != NO_MARKDOWN_BLOCK; each = data.blocks[each].parent)
        data.blocks[each].last_line_blank = false;

    // A line that starts nothing new and isn't blank continues an open paragraph lazily, even past containers it didn't
    // continue.
    if (parse.tip != last_matched && container == last_matched && !line.is_blank && data.blocks[parse.tip].kind == MarkdownBlockKind::Paragraph) {
        add_line(parse, parse.tip);
        return;
    }

    // Otherwise the blocks the line didn't continue close, and the text goes to the container.
    if (container == last_matched) {
        while (parse.tip != last_matched)
            close_tip(parse);
    }
    switch (kind) {
        case MarkdownBlockKind::CodeBlock:
            // A fenced block's opening line holds its info string, not its text.
            if (data.blocks[container].code.fence_char == 0 || data.blocks[container].first_line != line.line_number)
                add_line(parse, container);
            else
                note_line_in_block(parse, container);
            break;

        case MarkdownBlockKind::HtmlBlock: {
            uint8_t html_kind = data.blocks[container].html_kind;
            add_line(parse, container);
            if (html_kind <= 5 && scan_html_block_end(line, line.first_nonspace, html_kind))
                close_tip(parse);
            break;
        }

        default:
            if (line.is_blank)
                break;
            if (!takes_lines(kind))
                container = add_block(parse, container, MarkdownBlockKind::Paragraph, line.first_nonspace);
            advance_offset(line, line.first_nonspace - line.offset, false);
            add_line(parse, container);
            if (kind == MarkdownBlockKind::Heading)
                remove_closing_hashes(units, data.lines.back());
            break;
    }
}

// A front matter fence: "---" or, closing, "...", with nothing after but spaces.
static bool is_front_matter_fence(const char16_t *units, uint32_t start, uint32_t end, bool is_closing)
{
    if (end - start < 3)
        return false;
    bool is_dashes = units[start] == u'-' && units[start + 1] == u'-' && units[start + 2] == u'-';
    bool is_dots = is_closing && units[start] == u'.' && units[start + 1] == u'.' && units[start + 2] == u'.';
    if (!is_dashes && !is_dots)
        return false;
    for (uint32_t index = start + 3; index < end; ++index) {
        if (!is_space_or_tab(units[index]))
            return false;
    }
    return true;
}

// Reads the units from start to length, whole lines, the first of them line_number, as a document's blocks into data,
// which it clears.
static void read_markdown_block_range(MarkdownData &data, const char16_t *units, uint32_t start, uint32_t length, uint32_t line_number,
                                      bool allows_front_matter)
{
    data.blocks.clear();
    data.lines.clear();
    data.table_alignments.clear();
    data.link_definitions.clear();
    data.link_definition_labels.clear();
    data.link_definition_indexes.clear();
    data.footnote_indexes.clear();
    data.label_text.clear();
    data.definition_text.clear();
    data.definition_starts.clear();
    data.footnote_count = 0;

    MarkdownBlock document = {};
    document.kind = MarkdownBlockKind::Document;
    document.is_open = true;
    document.parent = NO_MARKDOWN_BLOCK;
    document.next_sibling = NO_MARKDOWN_BLOCK;
    document.last_child = NO_MARKDOWN_BLOCK;
    document.source_start = start;
    document.source_end = length;
    data.blocks.push_back(document);

    MarkdownParse parse = {data, {}, 0};
    MarkdownLineState &line = parse.line;
    line.units = units;
    uint32_t line_start = start;

    // Front matter: everything from a first "---" line to the next "---" or "..." line, when there is one.
    if (allows_front_matter) {
        uint32_t first_end = line_start;
        while (first_end < length && units[first_end] != u'\n')
            first_end += 1;
        if (is_front_matter_fence(units, 0, first_end, false)) {
            uint32_t start = first_end + 1, number = 1;
            while (start < length) {
                uint32_t end = start;
                while (end < length && units[end] != u'\n')
                    end += 1;
                if (is_front_matter_fence(units, start, end, true)) {
                    line.line_start = 0;
                    line.line_end = first_end;
                    line.line_number = 0;
                    uint32_t front_matter = add_block(parse, 0, MarkdownBlockKind::FrontMatter, 0);
                    data.blocks[front_matter].lines_first = uint32_t(data.lines.size());
                    for (uint32_t each = first_end + 1; each < start;) {
                        uint32_t each_end = each;
                        while (each_end < length && units[each_end] != u'\n')
                            each_end += 1;
                        data.lines.push_back({each, each_end, 0});
                        data.blocks[front_matter].lines_count += 1;
                        each = each_end + 1;
                    }
                    data.blocks[front_matter].last_line = number;
                    data.blocks[front_matter].source_end = end;
                    close_tip(parse);
                    line_start = end < length ? end + 1 : length;
                    line_number = number + 1;
                    break;
                }
                start = end + 1;
                number += 1;
            }
        }
    }

    while (line_start < length) {
        uint32_t line_end = line_start;
        while (line_end < length && units[line_end] != u'\n')
            line_end += 1;
        line.line_start = line_start;
        line.line_end = line_end;
        line.line_number = line_number;
        line.offset = line_start;
        line.column = 0;
        line.partially_consumed_tab = false;
        line.nonspace_found_at = UINT32_MAX;
        parse_line(parse);
        line_start = line_end + 1;
        line_number += 1;
    }

    // The end closes every open block, the document last, which spans every line.
    line.line_start = length + 1;
    while (parse.tip != 0)
        close_tip(parse);
    finish_block(parse, 0);
    data.blocks[0].source_end = length;
    data.blocks[0].last_line = line_number > 0 ? line_number - 1 : 0;
}

// Footnotes are numbered in the order of their first reference, as GitHub numbers them. A reference is "[^label]" in a
// paragraph, heading or table, where a definition of the label exists.
static void number_footnotes(MarkdownData &data, const char16_t *units)
{
    data.footnote_count = 0;
    for (uint32_t index = 0; !data.footnote_indexes.empty() && index < data.blocks.size(); ++index) {
        if (data.blocks[index].kind == MarkdownBlockKind::FootnoteDefinition)
            data.blocks[index].footnote.number = 0;
    }
    for (uint32_t index = 0; !data.footnote_indexes.empty() && index < data.blocks.size(); ++index) {
        const MarkdownBlock &block = data.blocks[index];
        if (block.kind != MarkdownBlockKind::Paragraph && block.kind != MarkdownBlockKind::Heading && block.kind != MarkdownBlockKind::Table)
            continue;
        for (uint32_t each = block.lines_first; each < block.lines_first + block.lines_count; ++each) {
            const MarkdownLine &leaf_line = data.lines[each];
            for (uint32_t at = leaf_line.start; at + 3 < leaf_line.end; ++at) {
                if (units[at] != u'[' || units[at + 1] != u'^')
                    continue;
                uint32_t label_end = at + 2;
                while (label_end < leaf_line.end && units[label_end] != u']' && !is_space_or_tab(units[label_end]))
                    label_end += 1;
                if (label_end >= leaf_line.end || units[label_end] != u']' || label_end == at + 2)
                    continue;
                std::unordered_map<uint64_t, uint32_t>::iterator found = data.footnote_indexes.find(hash_footnote_label(data, units, at + 2, label_end));
                if (found != data.footnote_indexes.end() && data.blocks[found->second].footnote.number == 0) {
                    data.footnote_count += 1;
                    data.blocks[found->second].footnote.number = data.footnote_count;
                }
            }
        }
    }
}

void parse_markdown_blocks(MarkdownData &data, const char16_t *units, uint32_t length, bool allows_front_matter)
{
    read_markdown_block_range(data, units, 0, length, 0, allows_front_matter);
    number_footnotes(data, units);
}

// The start of the line holding an offset.
static uint32_t find_line_start(const char16_t *units, uint32_t at)
{
    while (at > 0 && units[at - 1] != u'\n')
        at -= 1;
    return at;
}

// Where the table alignments of the first table at or after a block start, or the end of them when there's none.
static uint32_t find_table_alignments(const MarkdownData &data, uint32_t from)
{
    for (uint32_t index = from; index < data.blocks.size(); ++index) {
        if (data.blocks[index].kind == MarkdownBlockKind::Table)
            return data.blocks[index].table.alignments_first;
    }
    return uint32_t(data.table_alignments.size());
}

static uint32_t shift(uint32_t value, int64_t by)
{
    return uint32_t(int64_t(value) + by);
}

bool reparse_markdown_blocks(MarkdownData &data, MarkdownData &scratch, const char16_t *units, uint32_t length, uint32_t start, uint32_t old_length,
                             uint32_t new_length)
{
    std::vector<MarkdownBlock> &blocks = data.blocks;
    uint32_t old_end = start + old_length, new_end = start + new_length;
    int64_t unit_shift = int64_t(new_length) - int64_t(old_length);

    // The part starts at the top-level block before the one holding the edit's start, whose first line the edit can't
    // have changed, nor how the lines before it read.
    uint32_t prior = NO_MARKDOWN_BLOCK, before = NO_MARKDOWN_BLOCK, holding = NO_MARKDOWN_BLOCK;
    for (uint32_t each = blocks.size() > 1 ? 1 : NO_MARKDOWN_BLOCK; each != NO_MARKDOWN_BLOCK && blocks[each].source_start <= start;
         each = blocks[each].next_sibling) {
        prior = before;
        before = holding;
        holding = each;
    }
    if (before == NO_MARKDOWN_BLOCK || blocks[before].kind == MarkdownBlockKind::FrontMatter)
        return false;

    // A document opening with a "---" line that has no front matter gets it from any "---" line added later, so it's
    // read whole.
    uint32_t first_line_end = 0;
    while (first_line_end < length && units[first_line_end] != u'\n')
        first_line_end += 1;
    if (blocks[1].kind != MarkdownBlockKind::FrontMatter && is_front_matter_fence(units, 0, first_line_end, false))
        return false;
    uint32_t read_start = find_line_start(units, blocks[before].source_start);
    uint32_t first_line = blocks[before].first_line;

    // The part ends at a later top-level block whose first line is wholly after the edit, when reading up to that line
    // starts a top-level block there of the same kind. Then it reads as it did, and so does everything after it.
    uint32_t candidate = blocks[holding].next_sibling;
    uint32_t candidate_line = 0;
    uint32_t last = NO_MARKDOWN_BLOCK;
    for (int tries = 0; candidate != NO_MARKDOWN_BLOCK && tries < 4; candidate = blocks[candidate].next_sibling) {
        // Only a block starting after the edit moves by it; one in the text it replaced is gone.
        if (blocks[candidate].source_start <= old_end)
            continue;
        uint32_t candidate_start = shift(blocks[candidate].source_start, unit_shift);
        candidate_line = find_line_start(units, candidate_start);
        if (candidate_line <= new_end)
            continue;
        tries += 1;

        uint32_t probe_end = candidate_start;
        while (probe_end < length && units[probe_end] != u'\n')
            probe_end += 1;
        read_markdown_block_range(scratch, units, read_start, probe_end, first_line, false);
        last = scratch.blocks.size() > 1 ? 1 : NO_MARKDOWN_BLOCK;
        while (last != NO_MARKDOWN_BLOCK && scratch.blocks[last].next_sibling != NO_MARKDOWN_BLOCK)
            last = scratch.blocks[last].next_sibling;
        if (last != NO_MARKDOWN_BLOCK && scratch.blocks[last].source_start == candidate_start && scratch.blocks[last].kind == blocks[candidate].kind)
            break;
        last = NO_MARKDOWN_BLOCK;
    }
    // With no later block, the part runs to the document's end.
    bool is_to_end = last == NO_MARKDOWN_BLOCK;
    if (is_to_end && candidate != NO_MARKDOWN_BLOCK)
        return false;
    if (is_to_end) {
        read_markdown_block_range(scratch, units, read_start, length, first_line, false);
        last = uint32_t(scratch.blocks.size());
        candidate = uint32_t(blocks.size());
    }

    // Definitions in the old part or the new reach across the document, so it's read whole.
    if (!scratch.link_definitions.empty() || !scratch.footnote_indexes.empty())
        return false;
    for (uint32_t each = before; each < candidate; ++each) {
        if (blocks[each].kind == MarkdownBlockKind::FootnoteDefinition)
            return false;
    }
    uint32_t old_candidate_start = is_to_end ? UINT32_MAX : blocks[candidate].source_start;
    for (uint32_t definition : data.definition_starts) {
        if (definition >= blocks[before].source_start && definition < old_candidate_start)
            return false;
    }

    // What the old part holds, and how far what follows it moves: blocks, lines, table alignments and line numbers.
    // Every block's lines start where the lines stood when it was made, so a part's lines run from its first block's
    // start to the next part's.
    uint32_t new_count = last - 1;
    uint32_t lines_begin = blocks[before].lines_first;
    uint32_t lines_end = is_to_end ? uint32_t(data.lines.size()) : blocks[candidate].lines_first;
    uint32_t new_lines_end = is_to_end ? uint32_t(scratch.lines.size()) : scratch.blocks[last].lines_first;
    uint32_t alignments_begin = find_table_alignments(data, before), alignments_end = find_table_alignments(data, candidate);
    uint32_t new_alignments_end = find_table_alignments(scratch, last);
    uint32_t candidate_first_line = first_line;
    for (uint32_t at = read_start; at < candidate_line; ++at)
        candidate_first_line += units[at] == u'\n' ? 1 : 0;
    int64_t index_shift = int64_t(new_count) - int64_t(candidate - before);
    int64_t line_shift = is_to_end ? 0 : int64_t(candidate_first_line) - int64_t(blocks[candidate].first_line);
    int64_t lines_shift = int64_t(new_lines_end) - int64_t(lines_end - lines_begin);
    int64_t alignments_shift = int64_t(new_alignments_end) - int64_t(alignments_end - alignments_begin);

    // The blocks after the part move.
    for (uint32_t each = candidate; each < blocks.size(); ++each) {
        MarkdownBlock &block = blocks[each];
        block.source_start = shift(block.source_start, unit_shift);
        block.source_end = shift(block.source_end, unit_shift);
        block.first_line = shift(block.first_line, line_shift);
        block.last_line = shift(block.last_line, line_shift);
        block.lines_first = shift(block.lines_first, lines_shift);
        if (block.parent != 0)
            block.parent = shift(block.parent, index_shift);
        if (block.next_sibling != NO_MARKDOWN_BLOCK)
            block.next_sibling = shift(block.next_sibling, index_shift);
        if (block.last_child != NO_MARKDOWN_BLOCK)
            block.last_child = shift(block.last_child, index_shift);
        if (block.kind == MarkdownBlockKind::Table)
            block.table.alignments_first = shift(block.table.alignments_first, alignments_shift);
        if (block.kind == MarkdownBlockKind::CodeBlock && block.code.fence_char) {
            block.code.info_start = shift(block.code.info_start, unit_shift);
            block.code.info_end = shift(block.code.info_end, unit_shift);
        }
        if (block.kind == MarkdownBlockKind::FootnoteDefinition) {
            block.footnote.label_start = shift(block.footnote.label_start, unit_shift);
            block.footnote.label_end = shift(block.footnote.label_end, unit_shift);
        }
    }
    for (uint32_t each = lines_end; each < data.lines.size(); ++each) {
        data.lines[each].start = shift(data.lines[each].start, unit_shift);
        data.lines[each].end = shift(data.lines[each].end, unit_shift);
    }
    for (uint32_t &definition : data.definition_starts) {
        if (definition >= old_candidate_start)
            definition = shift(definition, unit_shift);
    }
    for (std::pair<const uint64_t, uint32_t> &footnote : data.footnote_indexes) {
        if (footnote.second >= candidate)
            footnote.second = shift(footnote.second, index_shift);
    }
    // The document spans every line, as the part read to the end does, or as it did, moved by the edit.
    blocks[0].source_end = length;
    blocks[0].last_line = is_to_end ? scratch.blocks[0].last_line : shift(blocks[0].last_line, line_shift);
    if (!is_to_end)
        blocks[0].last_child = shift(blocks[0].last_child, index_shift);

    // The new part's blocks, linked from the scratch document's places to here: its last top-level block to the
    // block after the part.
    for (uint32_t each = 1; each < last; ++each) {
        MarkdownBlock &block = scratch.blocks[each];
        if (block.parent != 0)
            block.parent = block.parent - 1 + before;
        if (block.next_sibling == last)
            block.next_sibling = before + new_count;
        else if (block.next_sibling != NO_MARKDOWN_BLOCK)
            block.next_sibling = block.next_sibling - 1 + before;
        if (block.last_child != NO_MARKDOWN_BLOCK)
            block.last_child = block.last_child - 1 + before;
        block.lines_first += lines_begin;
        if (block.kind == MarkdownBlockKind::Table)
            block.table.alignments_first += alignments_begin;
    }
    blocks.erase(blocks.begin() + before, blocks.begin() + candidate);
    blocks.insert(blocks.begin() + before, scratch.blocks.begin() + 1, scratch.blocks.begin() + last);
    data.lines.erase(data.lines.begin() + lines_begin, data.lines.begin() + lines_end);
    data.lines.insert(data.lines.begin() + lines_begin, scratch.lines.begin(), scratch.lines.begin() + new_lines_end);
    data.table_alignments.erase(data.table_alignments.begin() + alignments_begin, data.table_alignments.begin() + alignments_end);
    data.table_alignments.insert(data.table_alignments.begin() + alignments_begin, scratch.table_alignments.begin(),
                                 scratch.table_alignments.begin() + new_alignments_end);

    // A part running to the end ends the document: its last top-level block is the document's last, or the block
    // before the part when the part is now empty.
    if (is_to_end && new_count > 0) {
        uint32_t last_top = before;
        while (blocks[last_top].next_sibling != NO_MARKDOWN_BLOCK)
            last_top = blocks[last_top].next_sibling;
        blocks[0].last_child = last_top;
    } else if (is_to_end) {
        if (prior != NO_MARKDOWN_BLOCK)
            blocks[prior].next_sibling = NO_MARKDOWN_BLOCK;
        blocks[0].last_child = prior;
    }
    number_footnotes(data, units);
    return true;
}

//
// Inlines.
//

// A piece that holds "[" or "![" for a bracket, and must stay its own piece until the bracket closes.
static const uint32_t BRACKET_PIECE = UINT32_MAX - 1;

// The state of one inline parse: the leaf's text joined in data.content, and the lines it came from, for mapping
// places back to the units.
struct MarkdownInlineParse {
    MarkdownData &data;
    MarkdownInlineData &out;
    const char16_t *text;
    uint32_t end;
    const MarkdownLine *lines;
    uint32_t delimiter_top;              // the delimiter stack's top, or NO_MARKDOWN_BLOCK

    // Searches that found nothing once, so they aren't run again: the end of an HTML comment, processing
    // instruction, CDATA section or declaration, and backtick runs by length.
    bool has_no_comment_end, has_no_instruction_end, has_no_cdata_end, has_no_declaration_end;
    bool has_scanned_backticks;
    uint32_t last_backtick_run[81];      // where the last run of each length starts, once scanned
};

// Where a place in the joined text came from in the units.
static uint32_t source_offset(const MarkdownInlineParse &parse, uint32_t at)
{
    const std::vector<uint32_t> &starts = parse.data.content_line_starts;
    uint32_t low = 0, high = uint32_t(starts.size());
    while (high - low > 1) {
        uint32_t middle = (low + high) / 2;
        if (starts[middle] <= at)
            low = middle;
        else
            high = middle;
    }
    const MarkdownLine &line = parse.lines[low];
    uint32_t into = at - starts[low];
    return line.start + (into > line.virtual_spaces ? into - line.virtual_spaces : 0);
}

static MarkdownInlinePiece make_piece(MarkdownInlineKind kind, uint32_t source)
{
    MarkdownInlinePiece piece = {};
    piece.event.kind = kind;
    piece.event.source_start = source;
    piece.delimiter = NO_MARKDOWN_BLOCK;
    piece.first_open = piece.first_close = piece.last_close = NO_MARKDOWN_BLOCK;
    return piece;
}

// Appends characters as text, joining them to the last piece when that's plain text ending where they start.
static void add_text(MarkdownInlineParse &parse, const char16_t *characters, uint32_t length, uint32_t at)
{
    if (length == 0)
        return;
    MarkdownInlineData &out = parse.out;
    if (!out.pieces.empty()) {
        MarkdownInlinePiece &last = out.pieces.back();
        if (last.event.kind == MarkdownInlineKind::Text && last.delimiter == NO_MARKDOWN_BLOCK &&
            last.event.text_start + last.event.text_length == out.text.size()) {
            out.text.insert(out.text.end(), characters, characters + length);
            last.event.text_length += length;
            return;
        }
    }

    MarkdownInlinePiece piece = make_piece(MarkdownInlineKind::Text, source_offset(parse, at));
    piece.event.text_start = uint32_t(out.text.size());
    piece.event.text_length = length;
    out.text.insert(out.text.end(), characters, characters + length);
    out.pieces.push_back(piece);
}

// A piece of its own: a delimiter run's or a bracket's characters, or code or raw HTML.
static uint32_t add_separate_piece(MarkdownInlineParse &parse, MarkdownInlineKind kind, const char16_t *characters, uint32_t length,
                                   uint32_t at, uint32_t delimiter)
{
    MarkdownInlineData &out = parse.out;
    MarkdownInlinePiece piece = make_piece(kind, source_offset(parse, at));
    piece.event.text_start = uint32_t(out.text.size());
    piece.event.text_length = length;
    piece.delimiter = delimiter;
    out.text.insert(out.text.end(), characters, characters + length);
    out.pieces.push_back(piece);
    return uint32_t(out.pieces.size() - 1);
}

// A line ending: a hard break after two or more spaces, a soft one otherwise. The spaces before it go either way.
static void add_line_break(MarkdownInlineParse &parse, uint32_t at, bool is_hard)
{
    MarkdownInlineData &out = parse.out;
    if (!out.pieces.empty()) {
        MarkdownInlinePiece &last = out.pieces.back();
        if (last.event.kind == MarkdownInlineKind::Text && last.delimiter == NO_MARKDOWN_BLOCK &&
            last.event.text_start + last.event.text_length == out.text.size()) {
            uint32_t spaces = 0;
            while (spaces < last.event.text_length && out.text[out.text.size() - 1 - spaces] == u' ')
                spaces += 1;
            is_hard = is_hard || spaces >= 2;
            last.event.text_length -= spaces;
            out.text.resize(out.text.size() - spaces);
            if (last.event.text_length == 0)
                out.pieces.pop_back();
        }
    }
    out.pieces.push_back(make_piece(is_hard ? MarkdownInlineKind::HardBreak : MarkdownInlineKind::SoftBreak, source_offset(parse, at)));
}

// A code span from at: a run of backticks, its text, and a run of as many. Adds its piece and returns where it ends,
// or 0 when no run closes it.
static uint32_t read_code_span(MarkdownInlineParse &parse, uint32_t at)
{
    const char16_t *text = parse.text;
    uint32_t end = parse.end;
    uint32_t length = 0;
    while (at + length < end && text[at + length] == u'`')
        length += 1;
    if (parse.has_scanned_backticks && (length > 80 || parse.last_backtick_run[length] <= at))
        return 0;

    // The next run of exactly as many backticks closes it. Every run passed is noted, so a later search can tell at
    // once when no run of its length is left.
    uint32_t index = at + length;
    uint32_t closing = 0;
    while (index < end) {
        if (text[index] != u'`') {
            index += 1;
            continue;
        }
        uint32_t run = index;
        while (index < end && text[index] == u'`')
            index += 1;
        uint32_t run_length = index - run;
        if (run_length <= 80)
            parse.last_backtick_run[run_length] = run;
        if (run_length == length) {
            closing = run;
            break;
        }
    }
    if (!closing) {
        parse.has_scanned_backticks = true;
        return 0;
    }

    // Line endings become spaces, and one space goes from each end when both have one, unless it's all spaces.
    MarkdownInlineData &out = parse.out;
    uint32_t start = at + length, stop = closing;
    bool is_all_spaces = true;
    for (uint32_t each = start; each < stop; ++each)
        is_all_spaces = is_all_spaces && (text[each] == u' ' || text[each] == u'\n');
    if (!is_all_spaces && stop - start >= 2 && (text[start] == u' ' || text[start] == u'\n') && (text[stop - 1] == u' ' || text[stop - 1] == u'\n')) {
        start += 1;
        stop -= 1;
    }
    MarkdownInlinePiece piece = make_piece(MarkdownInlineKind::Code, source_offset(parse, at));
    piece.event.text_start = uint32_t(out.text.size());
    for (uint32_t each = start; each < stop; ++each)
        out.text.push_back(text[each] == u'\n' ? u' ' : text[each]);
    piece.event.text_length = uint32_t(out.text.size()) - piece.event.text_start;
    out.pieces.push_back(piece);
    return closing + length;
}

// Raw inline HTML from at: an open or closing tag, a comment, a processing instruction, a declaration or a CDATA
// section. Returns where it ends, or 0.
static uint32_t scan_inline_html(MarkdownInlineParse &parse, uint32_t at)
{
    const char16_t *text = parse.text;
    uint32_t end = parse.end;
    uint32_t tag_end = scan_html_open_tag(text, at, end);
    if (!tag_end)
        tag_end = scan_html_closing_tag(text, at, end);
    if (tag_end)
        return tag_end;
    if (at + 1 >= end)
        return 0;

    std::u16string_view rest(text + at, end - at);
    if (rest.substr(0, 4) == u"<!--") {
        if (rest.substr(0, 5) == u"<!-->")
            return at + 5;
        if (rest.substr(0, 6) == u"<!--->")
            return at + 6;
        if (parse.has_no_comment_end)
            return 0;
        size_t found = rest.find(u"-->", 4);
        if (found == std::u16string_view::npos) {
            parse.has_no_comment_end = true;
            return 0;
        }
        return at + uint32_t(found) + 3;
    }
    if (rest.substr(0, 2) == u"<?") {
        if (parse.has_no_instruction_end)
            return 0;
        size_t found = rest.find(u"?>", 2);
        if (found == std::u16string_view::npos) {
            parse.has_no_instruction_end = true;
            return 0;
        }
        return at + uint32_t(found) + 2;
    }
    if (rest.substr(0, 9) == u"<![CDATA[") {
        if (parse.has_no_cdata_end)
            return 0;
        size_t found = rest.find(u"]]>", 9);
        if (found == std::u16string_view::npos) {
            parse.has_no_cdata_end = true;
            return 0;
        }
        return at + uint32_t(found) + 3;
    }
    if (rest.substr(0, 2) == u"<!" && rest.size() > 2 && is_ascii_letter(rest[2])) {
        if (parse.has_no_declaration_end)
            return 0;
        size_t found = rest.find(u'>', 2);
        if (found == std::u16string_view::npos) {
            parse.has_no_declaration_end = true;
            return 0;
        }
        return at + uint32_t(found) + 1;
    }
    return 0;
}

// An autolink from at: "<scheme:...>" or "<local@domain>". Sets is_email and returns where it ends, or 0.
static uint32_t scan_angle_autolink(const char16_t *text, uint32_t at, uint32_t end, bool &is_email)
{
    uint32_t index = at + 1;

    // A URI: a scheme of 2 to 32 characters, ':', and no spaces, '<' or '>'.
    uint32_t scheme = index;
    if (scheme < end && is_ascii_letter(text[scheme])) {
        while (index < end && (is_ascii_alphanumeric(text[index]) || text[index] == u'+' || text[index] == u'.' || text[index] == u'-'))
            index += 1;
        uint32_t scheme_length = index - scheme;
        if (scheme_length >= 2 && scheme_length <= 32 && index < end && text[index] == u':') {
            index += 1;
            while (index < end && text[index] > u' ' && text[index] != u'<' && text[index] != u'>')
                index += 1;
            if (index < end && text[index] == u'>') {
                is_email = false;
                return index + 1;
            }
        }
    }

    // An e-mail address.
    index = at + 1;
    std::u16string_view local_punctuation = u".!#$%&'*+/=?^_`{|}~-";
    uint32_t local = index;
    while (index < end && (is_ascii_alphanumeric(text[index]) || local_punctuation.find(text[index]) != std::u16string_view::npos))
        index += 1;
    if (index == local || index >= end || text[index] != u'@')
        return 0;
    index += 1;
    while (true) {
        uint32_t label = index;
        while (index < end && (is_ascii_alphanumeric(text[index]) || text[index] == u'-') && index - label < 63)
            index += 1;
        if (index == label || text[label] == u'-' || text[index - 1] == u'-')
            return 0;
        if (index < end && text[index] == u'.') {
            index += 1;
            continue;
        }
        break;
    }
    if (index < end && text[index] == u'>') {
        is_email = true;
        return index + 1;
    }
    return 0;
}

// GitHub's autolinks extension: a domain's characters, which aren't whitespace or punctuation.
static bool is_host_character(char16_t c)
{
    return !is_unicode_whitespace(c) && !is_unicode_punctuation(c);
}

// A domain from start: segments of host characters, '-' and '_' between dots, with no '_' in the last two. Without
// allows_short it needs a dot. Returns where it ends, or 0.
static uint32_t scan_autolink_domain(const char16_t *text, uint32_t start, uint32_t end, bool allows_short)
{
    uint32_t dots = 0, underscores_before = 0, underscores = 0;
    uint32_t index = start;
    for (; index < end; ++index) {
        char16_t c = text[index];
        if (c == u'_') {
            underscores += 1;
        } else if (c == u'.') {
            underscores_before = underscores;
            underscores = 0;
            dots += 1;
        } else if (!is_host_character(c) && c != u'-') {
            break;
        }
    }
    if (index == start || underscores_before > 0 || underscores > 0)
        return 0;
    return allows_short || dots > 0 ? index : 0;
}

// Trims an autolink's end: anything from a '<', then trailing ?!.,:*_~'" and a ';' ending an entity-like run, and ')'
// more than its '(' match.
static uint32_t trim_autolink_end(const char16_t *text, uint32_t start, uint32_t link_end)
{
    for (uint32_t index = start; index < link_end; ++index) {
        if (text[index] == u'<') {
            link_end = index;
            break;
        }
    }
    std::u16string_view trailing = u"?!.,:*_~'\"";
    while (link_end > start) {
        char16_t last = text[link_end - 1];
        if (trailing.find(last) != std::u16string_view::npos) {
            link_end -= 1;
        } else if (last == u';') {
            uint32_t letters = link_end - 1;
            while (letters > start && is_ascii_alphanumeric(text[letters - 1]))
                letters -= 1;
            if (letters < link_end - 1 && letters > start && text[letters - 1] == u'&')
                link_end = letters - 1;
            else
                link_end -= 1;
        } else if (last == u')') {
            uint32_t opening = 0, closing = 0;
            for (uint32_t index = start; index < link_end; ++index) {
                opening += text[index] == u'(' ? 1 : 0;
                closing += text[index] == u')' ? 1 : 0;
            }
            if (closing <= opening)
                break;
            link_end -= 1;
        } else {
            break;
        }
    }
    return link_end;
}

// Adds a link whose text is the joined text from start to end, and whose destination is prefix and the same text.
static void add_autolink(MarkdownInlineParse &parse, uint32_t start, uint32_t end, const char16_t *prefix)
{
    MarkdownInlineData &out = parse.out;
    MarkdownLinkTarget target = {};
    target.destination_start = uint32_t(out.link_text.size());
    for (const char16_t *c = prefix; *c; ++c)
        out.link_text.push_back(*c);
    out.link_text.insert(out.link_text.end(), parse.text + start, parse.text + end);
    target.destination_length = uint32_t(out.link_text.size()) - target.destination_start;
    target.title_start = uint32_t(out.link_text.size());

    MarkdownInlinePiece link = make_piece(MarkdownInlineKind::LinkStart, source_offset(parse, start));
    link.event.link = uint32_t(out.links.size());
    out.links.push_back(target);
    out.pieces.push_back(link);
    add_separate_piece(parse, MarkdownInlineKind::Text, parse.text + start, end - start, start, NO_MARKDOWN_BLOCK);
    out.pieces.push_back(make_piece(MarkdownInlineKind::LinkEnd, source_offset(parse, end)));
}

// GitHub's extended autolinks at at: "www." or "http://", "https://" or "ftp://", and a domain. Returns where the link
// ends, or 0.
static uint32_t scan_extended_url(MarkdownInlineParse &parse, uint32_t at, bool &is_www)
{
    const char16_t *text = parse.text;
    uint32_t end = parse.end;
    char16_t before = at > 0 ? text[at - 1] : u' ';
    std::u16string_view rest(text + at, end - at);

    uint32_t domain = 0;
    if (rest.substr(0, 4) == u"www.") {
        if (!(is_unicode_whitespace(before) || before == u'*' || before == u'_' || before == u'~' || before == u'('))
            return 0;
        is_www = true;
        domain = scan_autolink_domain(text, at, end, false);
    } else {
        uint32_t scheme_length = rest.substr(0, 7) == u"http://" ? 7 : rest.substr(0, 8) == u"https://" ? 8 : rest.substr(0, 6) == u"ftp://" ? 6 : 0;
        if (scheme_length == 0 || is_ascii_letter(before))
            return 0;
        is_www = false;
        domain = scan_autolink_domain(text, at + scheme_length, end, true);
    }
    if (domain == 0)
        return 0;

    uint32_t link_end = domain;
    while (link_end < end && !is_unicode_whitespace(text[link_end]))
        link_end += 1;
    link_end = trim_autolink_end(text, at, link_end);
    return link_end > at ? link_end : 0;
}

// GitHub's e-mail autolinks from start, a word's start: letters, digits and ".+-_", an '@', and a domain with a dot.
// Returns where the address ends, or 0.
static uint32_t scan_extended_email(const char16_t *text, uint32_t start, uint32_t end)
{
    std::u16string_view local_punctuation = u".+-_";
    uint32_t at = start;
    while (at < end && (is_ascii_alphanumeric(text[at]) || local_punctuation.find(text[at]) != std::u16string_view::npos))
        at += 1;
    if (at == start || at >= end || text[at] != u'@')
        return 0;

    uint32_t index = at, ats = 0, dots = 0;
    for (; index < end; ++index) {
        char16_t c = text[index];
        if (is_ascii_alphanumeric(c))
            continue;
        if (c == u'@')
            ats += 1;
        else if (c == u'.' && index + 1 < end && is_ascii_alphanumeric(text[index + 1]))
            dots += 1;
        else if (c != u'-' && c != u'_')
            break;
    }
    if (index - at < 2 || ats != 1 || dots == 0 || (!is_ascii_letter(text[index - 1]) && text[index - 1] != u'.'))
        return 0;
    uint32_t link_end = trim_autolink_end(text, at, index);
    return link_end > at + 1 ? link_end : 0;
}

// GitHub's emoji codes: ':', a name of letters, digits, '_', '+' and '-', and ':'. Sets the emoji and returns where the
// code ends, or 0.
static uint32_t scan_emoji_code(const char16_t *text, uint32_t at, uint32_t end, const char16_t *&emoji)
{
    char name[48];
    uint32_t length = 0;
    uint32_t index = at + 1;
    while (index < end && length < 47) {
        char16_t c = text[index];
        if (!(is_ascii_alphanumeric(c) || c == u'_' || c == u'+' || c == u'-'))
            break;
        name[length++] = char(c);
        index += 1;
    }
    if (length == 0 || index >= end || text[index] != u':')
        return 0;
    name[length] = 0;

    size_t low = 0, high = sizeof MARKDOWN_EMOJI_CODES / sizeof MARKDOWN_EMOJI_CODES[0];
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = std::strcmp(MARKDOWN_EMOJI_CODES[middle].name, name);
        if (order < 0) {
            low = middle + 1;
        } else if (order > 0) {
            high = middle;
        } else {
            emoji = MARKDOWN_EMOJI_CODES[middle].emoji;
            return index + 1;
        }
    }
    return 0;
}

// Whether a delimiter run can open and close emphasis, from the characters around it: left-flanking runs open, right-
// flanking ones close, and '_' doesn't open or close inside a word.
static void find_flanking(const MarkdownInlineParse &parse, uint32_t at, uint32_t length, char16_t character, bool &can_open, bool &can_close)
{
    uint32_t before = at > 0 ? code_point_before(parse.text, 0, at) : uint32_t(u'\n');
    uint32_t after_length;
    uint32_t after = at + length < parse.end ? code_point_at(parse.text, at + length, parse.end, after_length) : uint32_t(u'\n');
    bool before_space = is_unicode_whitespace(before), after_space = is_unicode_whitespace(after);
    bool before_punctuation = is_unicode_punctuation(before), after_punctuation = is_unicode_punctuation(after);
    bool left = !after_space && (!after_punctuation || before_space || before_punctuation);
    bool right = !before_space && (!before_punctuation || after_space || after_punctuation);
    if (character == u'_') {
        can_open = left && (!right || before_punctuation);
        can_close = right && (!left || after_punctuation);
    } else {
        can_open = left;
        can_close = right;
    }
}

// Takes a delimiter out of the stack.
static void remove_delimiter(MarkdownInlineParse &parse, uint32_t index)
{
    MarkdownDelimiter &delimiter = parse.out.delimiters[index];
    if (delimiter.previous != NO_MARKDOWN_BLOCK)
        parse.out.delimiters[delimiter.previous].next = delimiter.next;
    if (delimiter.next != NO_MARKDOWN_BLOCK)
        parse.out.delimiters[delimiter.next].previous = delimiter.previous;
    else
        parse.delimiter_top = delimiter.previous;
    delimiter.previous = delimiter.next = NO_MARKDOWN_BLOCK;
}

// Matches the closers on the delimiter stack from bottom up with their openers, into emphasis, strong emphasis and
// strikethrough, as CommonMark's "process emphasis" does, then takes every delimiter from bottom up off the stack.
// Delimiters are numbered in the order they were read, so bottom is a number, and the stack's order is theirs.
static void process_emphasis(MarkdownInlineParse &parse, uint32_t bottom)
{
    MarkdownInlineData &out = parse.out;

    // The lowest delimiter an opener can be for each kind of closer, raised whenever a search finds nothing: by the
    // closer's character, by whether it can also open, and by its length's remainder in 3.
    uint32_t openers_bottom[3][6];
    for (uint32_t character = 0; character < 3; ++character) {
        for (uint32_t bucket = 0; bucket < 6; ++bucket)
            openers_bottom[character][bucket] = bottom;
    }

    // The first delimiter at or above the bottom.
    uint32_t closer = parse.delimiter_top;
    while (closer != NO_MARKDOWN_BLOCK && out.delimiters[closer].previous != NO_MARKDOWN_BLOCK && out.delimiters[closer].previous >= bottom)
        closer = out.delimiters[closer].previous;
    if (closer != NO_MARKDOWN_BLOCK && closer < bottom)
        closer = NO_MARKDOWN_BLOCK;

    while (closer != NO_MARKDOWN_BLOCK) {
        MarkdownDelimiter &closing = out.delimiters[closer];
        if (!closing.can_close) {
            closer = closing.next;
            continue;
        }

        uint32_t character_index = closing.character == u'*' ? 0 : closing.character == u'_' ? 1 : 2;
        uint32_t bucket = (closing.can_open ? 3 : 0) + closing.length % 3;
        uint32_t opener = closing.previous;
        bool is_found = false;
        while (opener != NO_MARKDOWN_BLOCK && opener >= openers_bottom[character_index][bucket]) {
            const MarkdownDelimiter &opening = out.delimiters[opener];
            if (opening.can_open && opening.character == closing.character) {
                // When either run can both open and close, they can't match if their lengths add up to a multiple of
                // 3, unless both lengths are.
                bool is_odd_match = (closing.can_open || opening.can_close) && closing.length % 3 != 0 &&
                                    (opening.length + closing.length) % 3 == 0;
                if (!is_odd_match) {
                    is_found = true;
                    break;
                }
            }
            opener = opening.previous;
        }

        if (!is_found) {
            uint32_t next = closing.next;
            openers_bottom[character_index][bucket] = closing.previous == NO_MARKDOWN_BLOCK ? bottom : closing.previous + 1;
            if (!closing.can_open)
                remove_delimiter(parse, closer);
            closer = next;
            continue;
        }

        // Strikethrough needs runs of the same length, which are one or two '~'. Otherwise two characters from each
        // make strong emphasis when both have two, and one makes emphasis.
        MarkdownDelimiter &opening = out.delimiters[opener];
        uint16_t style;
        uint32_t used;
        if (closing.character == u'~') {
            if (opening.remaining != closing.remaining) {
                uint32_t next = closing.next;
                remove_delimiter(parse, closer);
                closer = next;
                continue;
            }
            style = MARKDOWN_STRIKETHROUGH;
            used = opening.remaining;
        } else {
            used = opening.remaining >= 2 && closing.remaining >= 2 ? 2 : 1;
            style = used == 2 ? MARKDOWN_STRONG : MARKDOWN_EMPHASIS;
        }
        opening.remaining -= used;
        closing.remaining -= used;
        closing.used_from_start += used;

        // The opener's matches open from the outside in, so its list keeps the last made first; the closer's close
        // in the order they were made.
        uint32_t match = uint32_t(out.matches.size());
        MarkdownInlinePiece &opening_piece = out.pieces[opening.piece];
        MarkdownInlinePiece &closing_piece = out.pieces[closing.piece];
        out.matches.push_back({style, opening_piece.first_open, NO_MARKDOWN_BLOCK});
        opening_piece.first_open = match;
        if (closing_piece.last_close == NO_MARKDOWN_BLOCK)
            closing_piece.first_close = match;
        else
            out.matches[closing_piece.last_close].next_close = match;
        closing_piece.last_close = match;

        // The delimiters between can't match anything now.
        uint32_t between = closing.previous;
        while (between != NO_MARKDOWN_BLOCK && between != opener) {
            uint32_t previous = out.delimiters[between].previous;
            remove_delimiter(parse, between);
            between = previous;
        }
        if (out.delimiters[opener].remaining == 0)
            remove_delimiter(parse, opener);
        if (out.delimiters[closer].remaining == 0) {
            uint32_t next = out.delimiters[closer].next;
            remove_delimiter(parse, closer);
            closer = next;
        }
    }

    while (parse.delimiter_top != NO_MARKDOWN_BLOCK && parse.delimiter_top >= bottom)
        remove_delimiter(parse, parse.delimiter_top);
}

// The link reference definition a label names, after normalizing it, or NO_MARKDOWN_BLOCK.
static uint32_t find_link_reference(MarkdownInlineParse &parse, uint32_t start, uint32_t end)
{
    MarkdownData &data = parse.data;
    size_t kept = data.label_text.size();
    append_normalized_label(data.label_text, parse.text, start, end);
    uint32_t found = find_link_definition(data, data.label_text.data() + kept, uint32_t(data.label_text.size() - kept));
    data.label_text.resize(kept);
    return found;
}

// A ']'. With the open bracket before it, a link or image when an inline destination follows, or a reference label
// that's defined, or the text itself names a definition; and for "[^label]" a footnote reference. Otherwise it's
// text. Returns where the parse goes on.
static uint32_t read_closing_bracket(MarkdownInlineParse &parse, uint32_t at)
{
    MarkdownData &data = parse.data;
    MarkdownInlineData &out = parse.out;
    const char16_t *text = parse.text;
    uint32_t end = parse.end;
    if (out.brackets.empty()) {
        add_text(parse, u"]", 1, at);
        return at + 1;
    }
    MarkdownBracket opener = out.brackets.back();
    if (!opener.is_active) {
        out.brackets.pop_back();
        add_text(parse, u"]", 1, at);
        return at + 1;
    }

    // An inline link: "(", a destination, maybe a title after whitespace, and ")".
    MarkdownLinkTarget target = {};
    uint32_t after = at + 1;
    uint32_t resume = 0;
    bool is_match = false;
    if (after < end && text[after] == u'(') {
        uint32_t destination_start = 0, destination_end = 0, title_start = 0, title_end = 0;
        uint32_t index = after + 1;
        while (index < end && is_unicode_whitespace(text[index]))
            index += 1;
        uint32_t after_destination = index;
        if (index < end && text[index] == u')')
            destination_start = destination_end = index;
        else
            after_destination = scan_link_destination(text, index, end, destination_start, destination_end);
        if (after_destination != NO_MARKDOWN_BLOCK) {
            index = after_destination;
            while (index < end && is_unicode_whitespace(text[index]))
                index += 1;
            uint32_t after_title = index > after_destination ? scan_link_title(text, index, end, title_start, title_end) : 0;
            if (after_title) {
                index = after_title;
                while (index < end && is_unicode_whitespace(text[index]))
                    index += 1;
            } else {
                title_start = title_end = 0;
            }
            if (index < end && text[index] == u')') {
                is_match = true;
                resume = index + 1;
                target.destination_start = uint32_t(out.link_text.size());
                append_unescaped(out.link_text, text, destination_start, destination_end);
                target.destination_length = uint32_t(out.link_text.size()) - target.destination_start;
                target.title_start = uint32_t(out.link_text.size());
                append_unescaped(out.link_text, text, title_start, title_end);
                target.title_length = uint32_t(out.link_text.size()) - target.title_start;
            }
        }
    }

    // A footnote reference: "[^label]" whose label has a definition something refers to.
    bool is_footnote = false;
    uint32_t footnote_number = 0;
    if (!is_match && !opener.is_image && at - opener.content_after > 1 && text[opener.content_after] == u'^') {
        std::unordered_map<uint64_t, uint32_t>::iterator found =
            data.footnote_indexes.find(hash_footnote_label(data, text, opener.content_after + 1, at));
        if (found != data.footnote_indexes.end() && data.blocks[found->second].footnote.number > 0) {
            is_footnote = true;
            footnote_number = data.blocks[found->second].footnote.number;
            resume = at + 1;
        }
    }

    // A reference: a full label "[label]", or a collapsed "[]" or nothing, which take the text as the label. A full
    // label that isn't defined makes no link.
    if (!is_match && !is_footnote) {
        uint32_t label_end = scan_link_label(text, after, end);
        bool is_collapsed = after + 1 < end && text[after] == u'[' && text[after + 1] == u']';
        uint32_t definition = NO_MARKDOWN_BLOCK;
        if (label_end) {
            definition = find_link_reference(parse, after + 1, label_end - 1);
            resume = label_end;
        } else if (!opener.has_bracket_after) {
            definition = find_link_reference(parse, opener.content_after, at);
            resume = is_collapsed ? after + 2 : after;
        }
        if (definition != NO_MARKDOWN_BLOCK) {
            const MarkdownLinkDefinition &found = data.link_definitions[definition];
            is_match = true;
            target.destination_start = uint32_t(out.link_text.size());
            out.link_text.insert(out.link_text.end(), data.definition_text.begin() + found.destination_start,
                                 data.definition_text.begin() + found.destination_start + found.destination_length);
            target.destination_length = found.destination_length;
            target.title_start = uint32_t(out.link_text.size());
            out.link_text.insert(out.link_text.end(), data.definition_text.begin() + found.title_start,
                                 data.definition_text.begin() + found.title_start + found.title_length);
            target.title_length = found.title_length;
        }
    }

    if (!is_match && !is_footnote) {
        out.brackets.pop_back();
        add_text(parse, u"]", 1, at);
        return at + 1;
    }

    // The label's pieces go, and the bracket's piece becomes the reference.
    if (is_footnote) {
        out.pieces.resize(opener.piece + 1);
        MarkdownInlinePiece &reference = out.pieces[opener.piece];
        reference.event.kind = MarkdownInlineKind::FootnoteReference;
        reference.event.text_length = 0;
        reference.event.link = footnote_number;
        reference.delimiter = NO_MARKDOWN_BLOCK;
        while (parse.delimiter_top != NO_MARKDOWN_BLOCK && parse.delimiter_top >= opener.delimiter_top)
            remove_delimiter(parse, parse.delimiter_top);
        out.brackets.pop_back();
        return resume;
    }

    // The bracket's piece starts the link or image, a piece after its text ends it, and the emphasis inside settles.
    MarkdownInlinePiece &start = out.pieces[opener.piece];
    start.event.kind = opener.is_image ? MarkdownInlineKind::ImageStart : MarkdownInlineKind::LinkStart;
    start.event.text_length = 0;
    start.event.link = uint32_t(out.links.size());
    start.delimiter = NO_MARKDOWN_BLOCK;
    out.links.push_back(target);
    out.pieces.push_back(make_piece(opener.is_image ? MarkdownInlineKind::ImageEnd : MarkdownInlineKind::LinkEnd, source_offset(parse, at)));
    process_emphasis(parse, opener.delimiter_top);
    out.brackets.pop_back();

    // Links can't hold links, so the open brackets before a link can't make one any more.
    if (!opener.is_image) {
        for (size_t index = out.brackets.size(); index > 0; --index) {
            MarkdownBracket &before = out.brackets[index - 1];
            if (before.is_image)
                continue;
            if (!before.is_active)
                break;
            before.is_active = false;
        }
    }
    return resume;
}

// Adds an inline, joining text to text just before it that ends where it starts.
static void add_written_inline(MarkdownInlineData &out, const MarkdownInline &event)
{
    if (event.kind == MarkdownInlineKind::Text && !out.inlines.empty()) {
        MarkdownInline &last = out.inlines.back();
        if (last.kind == MarkdownInlineKind::Text && last.text_start + last.text_length == event.text_start) {
            last.text_length += event.text_length;
            return;
        }
    }
    out.inlines.push_back(event);
}

// GitHub links e-mail addresses after emphasis settles, in the plain text left outside links: an address starts a
// word, a letter or digit after something that isn't one, '.', '+' or '-'. A text with one becomes the text before,
// the link, and the text after.
static void add_email_links(MarkdownInlineData &out)
{
    uint32_t link_depth = 0;
    for (size_t index = 0; index < out.inlines.size(); ++index) {
        MarkdownInline event = out.inlines[index];
        if (event.kind == MarkdownInlineKind::LinkStart || event.kind == MarkdownInlineKind::ImageStart)
            link_depth += 1;
        if (event.kind == MarkdownInlineKind::LinkEnd || event.kind == MarkdownInlineKind::ImageEnd)
            link_depth -= 1;
        if (event.kind != MarkdownInlineKind::Text || link_depth > 0)
            continue;

        const char16_t *text = out.text.data();
        uint32_t start = event.text_start, end = event.text_start + event.text_length;
        for (uint32_t at = start; at < end; ++at) {
            bool is_word_start = at == start || !(is_ascii_alphanumeric(text[at - 1]) || text[at - 1] == u'.' || text[at - 1] == u'+' || text[at - 1] == u'-');
            if (!is_ascii_alphanumeric(text[at]) || !is_word_start)
                continue;
            uint32_t link_end = scan_extended_email(text, at, end);
            if (!link_end)
                continue;

            MarkdownLinkTarget target = {};
            target.destination_start = uint32_t(out.link_text.size());
            for (const char16_t *c = u"mailto:"; *c; ++c)
                out.link_text.push_back(*c);
            out.link_text.insert(out.link_text.end(), out.text.begin() + at, out.text.begin() + link_end);
            target.destination_length = uint32_t(out.link_text.size()) - target.destination_start;
            target.title_start = uint32_t(out.link_text.size());

            MarkdownInline before = event, link_start = event, address = event, link_end_event = event, after = event;
            before.text_length = at - start;
            link_start.kind = MarkdownInlineKind::LinkStart;
            link_start.text_length = 0;
            link_start.link = uint32_t(out.links.size());
            link_start.source_start = event.source_start + (at - start);
            address.text_start = at;
            address.text_length = link_end - at;
            address.source_start = link_start.source_start;
            link_end_event.kind = MarkdownInlineKind::LinkEnd;
            link_end_event.text_length = 0;
            after.text_start = link_end;
            after.text_length = end - link_end;
            after.source_start = event.source_start + (link_end - start);
            out.links.push_back(target);

            // The text after is looked at next, for another address.
            MarkdownInline replacement[5] = {before, link_start, address, link_end_event, after};
            size_t first = before.text_length > 0 ? 0 : 1;
            size_t last = after.text_length > 0 ? 5 : 4;
            out.inlines.erase(out.inlines.begin() + ptrdiff_t(index));
            out.inlines.insert(out.inlines.begin() + ptrdiff_t(index), replacement + first, replacement + last);
            index += (last - first) - (after.text_length > 0 ? 2 : 1);
            break;
        }
    }
}

// Turns the pieces into the inlines, in order. A delimiter run's characters used as closers close their styles first,
// then its unused characters are text, then its characters used as openers open theirs, the outermost first.
static void write_inlines(MarkdownInlineData &out)
{
    out.inlines.clear();
    for (size_t index = 0; index < out.pieces.size(); ++index) {
        const MarkdownInlinePiece &piece = out.pieces[index];
        if (piece.delimiter == NO_MARKDOWN_BLOCK || piece.delimiter == BRACKET_PIECE) {
            if (piece.event.kind != MarkdownInlineKind::Text || piece.event.text_length > 0)
                add_written_inline(out, piece.event);
            continue;
        }

        const MarkdownDelimiter &delimiter = out.delimiters[piece.delimiter];
        MarkdownInline event = piece.event;
        for (uint32_t match = piece.first_close; match != NO_MARKDOWN_BLOCK; match = out.matches[match].next_close) {
            event.kind = MarkdownInlineKind::StyleEnd;
            event.style = out.matches[match].style;
            event.text_length = 0;
            out.inlines.push_back(event);
        }
        if (delimiter.remaining > 0) {
            event = piece.event;
            event.text_start += delimiter.used_from_start;
            event.text_length = delimiter.remaining;
            add_written_inline(out, event);
        }
        for (uint32_t match = piece.first_open; match != NO_MARKDOWN_BLOCK; match = out.matches[match].next_open) {
            event = piece.event;
            event.kind = MarkdownInlineKind::StyleStart;
            event.style = out.matches[match].style;
            event.text_length = 0;
            out.inlines.push_back(event);
        }
    }
}

// Opens a bracket, "[" or "![", whose link text starts at content_after.
static void add_bracket(MarkdownInlineParse &parse, uint32_t at, bool is_image)
{
    MarkdownInlineData &out = parse.out;
    if (!out.brackets.empty())
        out.brackets.back().has_bracket_after = true;
    uint32_t piece = add_separate_piece(parse, MarkdownInlineKind::Text, is_image ? u"![" : u"[", is_image ? 2 : 1, at, BRACKET_PIECE);
    MarkdownBracket bracket = {piece, at + (is_image ? 2 : 1), uint32_t(out.delimiters.size()), is_image, true, false};
    out.brackets.push_back(bracket);
}

// Reads the inlines of the text joined in data.content, whose lines came from lines.
static void parse_inlines(MarkdownData &data, MarkdownInlineData &out, const MarkdownLine *lines)
{
    out.inlines.clear();
    out.links.clear();
    out.text.clear();
    out.link_text.clear();
    out.pieces.clear();
    out.matches.clear();
    out.delimiters.clear();
    out.brackets.clear();

    // Spaces and tabs at the text's end aren't part of it.
    uint32_t end = uint32_t(data.content.size());
    while (end > 0 && is_space_or_tab(data.content[end - 1]))
        end -= 1;

    MarkdownInlineParse parse = {data, out, data.content.data(), end, lines, NO_MARKDOWN_BLOCK};
    const char16_t *text = parse.text;
    uint32_t at = 0;
    uint32_t run_start = 0;

    // Plain text accumulates from run_start until something that isn't plain, which adds the text before it first.
    while (at < end) {
        char16_t c = text[at];
        uint32_t next = 0;
        switch (c) {
            case u'\n':
                add_text(parse, text + run_start, at - run_start, run_start);
                add_line_break(parse, at, false);
                next = at + 1;
                while (next < end && is_space_or_tab(text[next]))
                    next += 1;
                break;

            case u'\\':
                if (at + 1 < end && text[at + 1] == u'\n') {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    add_line_break(parse, at, true);
                    next = at + 2;
                    while (next < end && is_space_or_tab(text[next]))
                        next += 1;
                } else if (at + 1 < end && is_ascii_punctuation(text[at + 1])) {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    add_text(parse, text + at + 1, 1, at);
                    next = at + 2;
                }
                break;

            case u'`': {
                add_text(parse, text + run_start, at - run_start, run_start);
                run_start = at;
                uint32_t code_end = read_code_span(parse, at);
                if (code_end) {
                    next = code_end;
                } else {
                    // Without a closing run, the whole run is text.
                    while (at < end && text[at] == u'`')
                        at += 1;
                    continue;
                }
                break;
            }

            case u'&': {
                size_t kept = out.link_text.size();
                uint32_t length = decode_entity(text, at, end, out.link_text);
                if (length) {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    add_text(parse, out.link_text.data() + kept, uint32_t(out.link_text.size() - kept), at);
                    out.link_text.resize(kept);
                    next = at + length;
                }
                break;
            }

            case u'<': {
                bool is_email = false;
                uint32_t link_end = scan_angle_autolink(text, at, end, is_email);
                if (link_end) {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    add_autolink(parse, at + 1, link_end - 1, is_email ? u"mailto:" : u"");
                    next = link_end;
                    break;
                }
                uint32_t html_end = scan_inline_html(parse, at);
                if (html_end) {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    add_separate_piece(parse, MarkdownInlineKind::Html, text + at, html_end - at, at, NO_MARKDOWN_BLOCK);
                    next = html_end;
                }
                break;
            }

            case u'!':
                if (at + 1 < end && text[at + 1] == u'[') {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    add_bracket(parse, at, true);
                    next = at + 2;
                }
                break;

            case u'[':
                add_text(parse, text + run_start, at - run_start, run_start);
                add_bracket(parse, at, false);
                next = at + 1;
                break;

            case u']':
                add_text(parse, text + run_start, at - run_start, run_start);
                next = read_closing_bracket(parse, at);
                break;

            case u'*':
            case u'_':
            case u'~': {
                uint32_t length = 0;
                while (at + length < end && text[at + length] == c)
                    length += 1;
                if (c == u'~' && length > 2) {
                    at += length;
                    continue;
                }
                bool can_open, can_close;
                find_flanking(parse, at, length, c, can_open, can_close);
                add_text(parse, text + run_start, at - run_start, run_start);
                uint32_t delimiter = can_open || can_close ? uint32_t(out.delimiters.size()) : NO_MARKDOWN_BLOCK;
                uint32_t piece = add_separate_piece(parse, MarkdownInlineKind::Text, text + at, length, at, delimiter);
                if (delimiter != NO_MARKDOWN_BLOCK) {
                    MarkdownDelimiter added = {piece, parse.delimiter_top, NO_MARKDOWN_BLOCK, length, length, 0, c, can_open, can_close};
                    if (parse.delimiter_top != NO_MARKDOWN_BLOCK)
                        out.delimiters[parse.delimiter_top].next = delimiter;
                    out.delimiters.push_back(added);
                    parse.delimiter_top = delimiter;
                }
                next = at + length;
                break;
            }

            case u'w':
            case u'h':
            case u'f': {
                bool is_www = false;
                uint32_t link_end = data.reads_extended_autolinks ? scan_extended_url(parse, at, is_www) : 0;
                if (link_end) {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    add_autolink(parse, at, link_end, is_www ? u"http://" : u"");
                    next = link_end;
                }
                break;
            }

            case u':': {
                const char16_t *emoji = nullptr;
                uint32_t code_end = scan_emoji_code(text, at, end, emoji);
                if (code_end) {
                    add_text(parse, text + run_start, at - run_start, run_start);
                    uint32_t length = 0;
                    while (emoji[length])
                        length += 1;
                    add_separate_piece(parse, MarkdownInlineKind::Text, emoji, length, at, NO_MARKDOWN_BLOCK);
                    next = code_end;
                }
                break;
            }

            default:
                break;
        }

        if (next) {
            at = next;
            run_start = next;
        } else {
            at += 1;
        }
    }
    add_text(parse, text + run_start, end - run_start, run_start);

    process_emphasis(parse, 0);
    write_inlines(out);
    if (data.reads_extended_autolinks)
        add_email_links(out);
}

void parse_markdown_inlines(MarkdownData &data, const char16_t *units, uint32_t block, MarkdownInlineData &out)
{
    const MarkdownBlock &leaf = data.blocks[block];
    join_leaf_lines(data, units, &data.lines[leaf.lines_first], leaf.lines_count);
    parse_inlines(data, out, &data.lines[leaf.lines_first]);
}

// A cell's "\\|" is a '|' before its inlines are read, even in code, as the pipe that didn't split the row.
void parse_markdown_cell_inlines(MarkdownData &data, const char16_t *units, uint32_t start, uint32_t end, MarkdownInlineData &out)
{
    MarkdownLine cell = {start, end, 0};
    join_leaf_lines(data, units, &cell, 1);
    size_t kept = 0;
    for (size_t index = 0; index < data.content.size(); ++index) {
        if (data.content[index] == u'\\' && index + 1 < data.content.size() && data.content[index + 1] == u'|')
            continue;
        data.content[kept++] = data.content[index];
    }
    data.content.resize(kept);
    parse_inlines(data, out, &cell);
}

uint32_t find_markdown_table_cells(MarkdownData &data, const char16_t *units, uint32_t block, uint32_t row)
{
    const MarkdownBlock &table = data.blocks[block];
    const MarkdownLine &line = data.lines[table.lines_first + row];
    uint32_t columns = table.table.column_count;
    split_table_row(units, line.start, line.end, data.cell_starts, data.cell_ends);
    data.cell_starts.resize(columns, line.end);
    data.cell_ends.resize(columns, line.end);
    return columns;
}

void append_markdown_unescaped(std::vector<char16_t> &out, const char16_t *text, uint32_t start, uint32_t end)
{
    append_unescaped(out, text, start, end);
}

void append_markdown_heading_anchor(std::vector<char16_t> &anchor, const char16_t *text, uint32_t length)
{
    uint32_t index = 0;
    while (index < length) {
        uint32_t code_point_length;
        uint32_t c = code_point_at(text, index, length, code_point_length);
        index += code_point_length;
        if (c == u' ')
            anchor.push_back(u'-');
        else if (c == u'-' || c == u'_' || !is_unicode_punctuation(c))
            push_code_point(anchor, c < 0x80 ? ascii_lowercase(char16_t(c)) : c);
    }
}
