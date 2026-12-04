#pragma once

// Markdown, read the way CommonMark 0.31.2 and GitHub read it, for the preview. Shared by both frontends; nothing here
// knows about Qt or AppKit.
//
// parse_markdown_blocks() reads a document's UTF-16 units once, line by line, into a flat array of blocks in document
// order: containers (block quotes, lists, list items, footnote definitions) and leaves (paragraphs, headings, code,
// HTML, tables, thematic breaks, front matter). A leaf keeps where each of its lines starts once its containers'
// markers are taken off, never a copy of its text. parse_markdown_inlines() reads one leaf's text at a time, when it's
// drawn, searched or copied, into buffers the caller owns and reuses: the text as shown, its styles, links and images.
//
// Every vector is cleared and filled again by the next parse, so a preview that keeps its MarkdownData allocates
// nothing once the vectors have grown to the largest document it has shown.

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

constexpr uint32_t NO_MARKDOWN_BLOCK = UINT32_MAX;

enum class MarkdownBlockKind : uint8_t {
    Document, BlockQuote, List, ListItem, FootnoteDefinition,
    Paragraph, Heading, ThematicBreak, CodeBlock, HtmlBlock, Table, FrontMatter,
};

// GitHub's alerts: a block quote whose first line is [!NOTE] and the like.
enum class MarkdownAlert : uint8_t { None, Note, Tip, Important, Warning, Caution };

enum class MarkdownTableAlignment : uint8_t { None, Left, Center, Right };

// One of a leaf's lines: where its content starts once its containers' markers are taken off, and where it ends,
// before the '\n'. A tab the markers took part of leaves virtual_spaces columns of it, which show as spaces.
struct MarkdownLine {
    uint32_t start, end;
    uint32_t virtual_spaces;
};

struct MarkdownListData {
    uint32_t start_number;       // an ordered list's first number
    uint32_t marker_column;      // while parsing: the column of the first item's marker
    char16_t marker;             // '-', '+' or '*' for bullets, '.' or ')' after an ordered list's numbers
    bool is_ordered;
    bool is_tight;               // no blank lines between its items or their blocks, so paragraphs show without spacing
};

struct MarkdownItemData {
    uint32_t content_column;     // while parsing: lines indented this far belong to the item
    uint8_t task;                // 0 for a plain item, 1 for an unchecked task, 2 for a checked one
};

struct MarkdownCodeData {
    uint32_t info_start, info_end;   // a fenced block's info string in the units, its language first
    char16_t fence_char;             // '`' or '~', or 0 for an indented block
    uint32_t fence_length;
    uint32_t fence_indent;
};

struct MarkdownTableData {
    uint32_t alignments_first;   // into MarkdownData::table_alignments
    uint32_t column_count;
};

struct MarkdownFootnoteData {
    uint32_t label_start, label_end;    // the label in the units, after "[^"
    uint32_t number;                    // in the order of first reference, or 0 when nothing refers to it
};

struct MarkdownBlock {
    MarkdownBlockKind kind;
    uint8_t heading_level;       // 1 to 6
    uint8_t html_kind;           // while parsing: the HTML block's start condition, 1 to 7
    MarkdownAlert alert;         // a block quote's
    bool is_open;                // while parsing
    bool last_line_blank;        // while parsing: for telling tight lists from loose ones

    uint32_t parent;
    uint32_t next_sibling;       // NO_MARKDOWN_BLOCK for the last child
    uint32_t last_child;         // NO_MARKDOWN_BLOCK for none
    uint32_t first_line, last_line;      // the document's lines it spans
    uint32_t source_start, source_end;   // and the units, from its start to its last line's end
    uint32_t lines_first, lines_count;   // a leaf's lines, in MarkdownData::lines

    union {
        MarkdownListData list;
        MarkdownItemData item;
        MarkdownCodeData code;
        MarkdownTableData table;
        MarkdownFootnoteData footnote;
    };
};

// A link reference definition, its destination and title decoded into MarkdownData::definition_text.
struct MarkdownLinkDefinition {
    uint32_t destination_start, destination_length;
    uint32_t title_start, title_length;
};

struct MarkdownData {
    std::vector<MarkdownBlock> blocks;      // blocks[0] is the document
    std::vector<MarkdownLine> lines;
    std::vector<MarkdownTableAlignment> table_alignments;

    // Link reference definitions and footnote definitions by the hash of their normalized label, the first of each
    // label winning. The labels themselves are kept normalized in label_text, so a hash collision can't link wrongly.
    std::vector<MarkdownLinkDefinition> link_definitions;
    std::vector<uint32_t> link_definition_labels;        // start and length in label_text, two per definition
    std::unordered_map<uint64_t, uint32_t> link_definition_indexes;
    std::unordered_map<uint64_t, uint32_t> footnote_indexes;    // to the footnote's block
    std::vector<char16_t> label_text;
    std::vector<char16_t> definition_text;
    std::vector<uint32_t> definition_starts;    // where each paragraph holding link reference definitions started
    uint32_t footnote_count;      // footnotes referred to, numbered from 1

    // GitHub's extended autolinks: "www.", "http://" and e-mail addresses in plain text. Only CommonMark's own tests
    // turn them off.
    bool reads_extended_autolinks = true;

    // Scratch: a leaf's lines joined with '\n', where each joined line starts in content, and a table row's cells.
    std::vector<char16_t> content;
    std::vector<uint32_t> content_line_starts;
    std::vector<uint32_t> cell_starts, cell_ends;
};

// Reads the units into data, replacing what it held. With allows_front_matter, a document that opens with a "---" line
// and has another "---" or "..." line later starts with front matter, which CommonMark itself doesn't have.
void parse_markdown_blocks(MarkdownData &data, const char16_t *units, uint32_t length, bool allows_front_matter);

// After an edit replaced old_length units at start with new_length, reads again only the part of the document it
// changed: from the top-level block before the edit up to a later top-level block whose first line still starts a
// top-level block of the same kind, so that everything after it reads as it did. That part is read into scratch and
// takes the old part's place, and the blocks after it move by the edit. Returns false, changing nothing, when the
// whole document must be read again: the edit is in the first block, or the part holds link reference or footnote
// definitions, before or after, which reach across the document, or the document opens with a "---" line that any
// later one would make front matter, or no later block ends it within a few tries. Front matter is taken as allowed,
// as the preview reads it.
bool reparse_markdown_blocks(MarkdownData &data, MarkdownData &scratch, const char16_t *units, uint32_t length, uint32_t start, uint32_t old_length,
                             uint32_t new_length);

// Inline styles, which nest.
enum : uint16_t {
    MARKDOWN_EMPHASIS = 1, MARKDOWN_STRONG = 2, MARKDOWN_STRIKETHROUGH = 4,
};

// What a leaf's inlines are, in order: text, code, breaks, raw HTML, and where styles, links and images begin and end.
enum class MarkdownInlineKind : uint8_t {
    Text, Code, SoftBreak, HardBreak, Html,
    StyleStart, StyleEnd,        // style says which
    LinkStart, LinkEnd,
    ImageStart, ImageEnd,        // what's between is the image's description, its alt text
    FootnoteReference,           // link is the footnote's number
};

struct MarkdownInline {
    MarkdownInlineKind kind;
    uint16_t style;                      // StyleStart and StyleEnd: which style
    uint32_t text_start, text_length;    // Text, Code and Html: the characters, in MarkdownInlineData::text
    uint32_t source_start;               // where it came from in the units, for mapping a place back
    uint32_t link;                       // LinkStart and ImageStart: into MarkdownInlineData::links
};

// A link's or image's destination and title, decoded into MarkdownInlineData::link_text.
struct MarkdownLinkTarget {
    uint32_t destination_start, destination_length;
    uint32_t title_start, title_length;
};

// The parse's scratch: inlines before emphasis is settled, with the emphasis each delimiter run opens and closes as
// two lists of style matches; the delimiter stack, as a list through the delimiters; and the open brackets.
struct MarkdownInlinePiece {
    MarkdownInline event;
    uint32_t delimiter;                          // the delimiter run it holds, or NO_MARKDOWN_BLOCK
    uint32_t first_open, first_close, last_close;    // style matches, or NO_MARKDOWN_BLOCK
};

struct MarkdownStyleMatch {
    uint16_t style;
    uint32_t next_open, next_close;
};

struct MarkdownDelimiter {
    uint32_t piece;
    uint32_t previous, next;     // NO_MARKDOWN_BLOCK at the stack's ends
    uint32_t length;             // the run's length as written
    uint32_t remaining;          // its characters not used for emphasis yet
    uint32_t used_from_start;    // characters used as closers, which come from the run's start
    char16_t character;
    bool can_open, can_close;
};

struct MarkdownBracket {
    uint32_t piece;              // the Text piece holding "[" or "!["
    uint32_t content_after;      // where the link text starts
    uint32_t delimiter_top;      // the delimiter stack's top when the bracket opened
    bool is_image, is_active, has_bracket_after;
};

struct MarkdownInlineData {
    std::vector<MarkdownInline> inlines;
    std::vector<MarkdownLinkTarget> links;
    std::vector<char16_t> text;
    std::vector<char16_t> link_text;

    std::vector<MarkdownInlinePiece> pieces;
    std::vector<MarkdownStyleMatch> matches;
    std::vector<MarkdownDelimiter> delimiters;
    std::vector<MarkdownBracket> brackets;
};

// Reads a leaf's inlines: a paragraph's or a heading's.
void parse_markdown_inlines(MarkdownData &data, const char16_t *units, uint32_t block, MarkdownInlineData &out);

// Reads the inlines of the units from start to end on one line, a table cell's.
void parse_markdown_cell_inlines(MarkdownData &data, const char16_t *units, uint32_t start, uint32_t end, MarkdownInlineData &out);

// A table row's cells, row 0 being the header, into data.cell_starts and data.cell_ends as offsets in the units. A body
// row has as many cells as the table has columns; ones it lacks are empty. Returns the column count.
uint32_t find_markdown_table_cells(MarkdownData &data, const char16_t *units, uint32_t block, uint32_t row);

// Appends text with backslash escapes and character references resolved, as an info string or a title shows.
void append_markdown_unescaped(std::vector<char16_t> &out, const char16_t *text, uint32_t start, uint32_t end);

// GitHub's anchor for a heading's text: lowercased, punctuation dropped but '-' and '_', and spaces as '-'.
void append_markdown_heading_anchor(std::vector<char16_t> &anchor, const char16_t *text, uint32_t length);
