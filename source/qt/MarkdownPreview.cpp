// The Markdown preview: a document's Markdown drawn the way GitHub and Visual Studio Code show it, from the blocks
// Markdown.cpp reads. Like the editor, it keeps only where each block goes once its height is measured at the
// preview's width, and lays out the blocks it draws as it draws them, into one QTextLayout it reuses. main_qt.cpp
// includes it after TextView.cpp and before Window.cpp.

#include "../Markdown.hpp"

#include <QDesktopServices>

#include "MarkdownImages.cpp"

// Visual Studio Code's Markdown preview style, from its markdown.css and its webviews' default style, in its CSS
// pixels: they're for 14 px text, and grow with the preview's font size as a browser's zoom grows them.
static const float MARKDOWN_SIDE_PADDING = 52;           // html's and body's 26 px each
static const float MARKDOWN_TOP_PADDING = 14;            // body's 1em
static const float MARKDOWN_LINE_HEIGHT = 22;
static const float MARKDOWN_CODE_LINE_HEIGHT = 1.357f;   // in ems of the code font, which is the body text's size
static const float MARKDOWN_PARAGRAPH_MARGIN = 16;       // below paragraphs and headings
static const float MARKDOWN_HEADING_MARGIN = 24;         // above headings but the first level's
static const float MARKDOWN_LIST_MARGIN = 9.8f;          // 0.7em below lists, tables, and paragraphs in loose lists' items
static const float MARKDOWN_CODE_MARGIN = 14;            // 1em below code blocks
static const float MARKDOWN_RULE_MARGIN = 7;             // 0.5em around thematic breaks
static const float MARKDOWN_LIST_INDENT = 40;
static const float MARKDOWN_QUOTE_BAR = 5;
static const float MARKDOWN_QUOTE_LEFT = 15;             // the bar and 10 px of padding
static const float MARKDOWN_QUOTE_RIGHT = 16;
static const float MARKDOWN_CODE_PADDING = 17;           // 16 px inside a 1 px border
static const float MARKDOWN_INLINE_CODE_PADDING = 3;     // beside inline code and keys, inside their box; 1 px above and below
static const float MARKDOWN_CELL_PADDING_X = 10;
static const float MARKDOWN_CELL_PADDING_Y = 5;
static const float MARKDOWN_HEADING_SIZES[6] = {2.0f, 1.5f, 1.25f, 1.0f, 0.875f, 0.85f};    // in ems
static const float MARKDOWN_HEADING_LINE_HEIGHT = 1.25f;
static const float MARKDOWN_LINE_BAR_OFFSET = 12;        // the bar left of a block under the mouse or holding the caret's line
static const float MARKDOWN_ITEM_LINE_BAR_OFFSET = 30;   // a list item's
static const float MARKDOWN_LINE_BAR_WIDTH = 3;
static const float MARKDOWN_COPY_BUTTON_SIZE = 28;       // a code block's copy button, 8 px in from its top right corner
static const float MARKDOWN_COPY_BUTTON_INSET = 8;
static const uint32_t MARKDOWN_MEASURE_MILLISECONDS = 4;    // how long each idle step measures leaves for
static const int MARKDOWN_COPIED_MILLISECONDS = 2000;       // how long a copy button shows its check mark

// Where a block goes: its top and bottom in the preview, and its left edge and width, a container spanning its
// children. A leaf's own height, without the gaps around it, is measured once it's laid out at the preview's width,
// and estimated until then. A list item keeps its number in the list.
struct MarkdownPlace {
    float top, bottom;
    float left, width;
    float height;
    uint32_t number;
    bool is_measured;
    bool is_hidden;              // inside a closed <details>, taking no room
    bool is_details_toggled;     // an HTML block's <details>, clicked open or closed from how its tag has it
};

// A link in the text being laid out: its characters, and its target among the inline links.
struct MarkdownTextLink {
    int start, length;
    uint32_t link;
};

// An image in the text being laid out: the character holding its place, its size, its entry among the images, or
// NO_IMAGE when it shows its alt text, and that text in image_alts.
struct MarkdownTextImage {
    int position;
    float width, height;
    uint32_t image;
    int alt_start, alt_length;
};

// Where an image was drawn in a preview's viewport, so its next frame or its pixels arriving draw only there.
struct MarkdownDrawnImage {
    uint32_t image;
    QRect rect;
};

// Inline code or a key in the text being laid out, drawn on a box with rounded corners, its padding included.
struct MarkdownTextBox {
    int start, length;
    bool is_keyboard;
};

// One open container while placing: where its next child goes, and the margin below the last one placed, its own
// collapsed with the margins of the last blocks inside it.
struct MarkdownPlacing {
    uint32_t block;
    float next_top;
    bool has_child;
    float margin_below;
};

// A place in the preview's text: a part of a leaf's text, and a character in it. A part is a heading's or paragraph's
// text, a table cell or a code line, laid out on its own. part holds the leaf's index in the drawn order in its high 32
// bits and the part's number in the leaf in its low ones, so places compare in reading order.
struct MarkdownTextPlace {
    uint64_t part;
    int character;
};

// What drawing a leaf's text parts does besides drawing them: nothing, find the character at a point, or copy the
// selected text.
enum class MarkdownTextPass : uint8_t { Draw, HitTest, Copy, Search };

// A search of the preview's text, part by part: what it looks for and from where, and what it finds. A match after
// from, or the last one before it searching backwards, wrapping round to the first or last; part UINT64_MAX for none.
struct MarkdownSearch {
    const QRegularExpression *expression;
    MarkdownTextPlace from, selection_start, selection_end;
    bool is_backwards;
    uint32_t count, selected_number;     // the matches, and which of them is the selection, from 1, or 0
    MarkdownTextPlace found_start, found_end;
    MarkdownTextPlace first_start, first_end, last_start, last_end;
};

// What a hit test finds at a point: the place in the text nearest it, whether the point is on the text itself, the word
// and the part holding that place, and the link the point is on, its part UINT64_MAX when there's none.
struct MarkdownHit {
    MarkdownTextPlace place;
    float part_top;                          // the top of the part taken, which a part in a later row replaces
    bool is_over_text;
    int word_start, word_end;
    int part_length;
    uint64_t link_part;
    int link_start, link_length;
};

// What a press of the left button selects, and a drag after it adds: characters, words after a double click, or whole
// parts after a triple click.
enum class MarkdownSelectionUnit : uint8_t { Character, Word, Part };

struct MarkdownPreview final : QAbstractScrollArea {
    MarkdownPreview();
    ~MarkdownPreview() override;

    TextDocument *document = nullptr;        // the document shown, or null, which lists this preview

    // The document's blocks, where they go, and the order they're drawn in: the document's flow, then the footnotes
    // GitHub gathers at the end, by number.
    MarkdownData data;
    std::vector<MarkdownPlace> places;
    std::vector<uint32_t> drawn_order;
    std::vector<uint32_t> footnotes;         // the footnote definitions referred to, by number
    size_t flow_end = 0;                     // where the footnotes start in the drawn order
    float content_height = 0;
    float measured_width = 0;                // the text width leaves are measured at
    bool needs_placing = false;
    bool is_placing_view = false;            // moving its own view as blocks are placed: no pixels move, nor the editor
    uint32_t caret_line = NO_POSITION;       // the editor caret's line, marked in the margin
    QBasicTimer measure_timer;               // measures the leaves not yet measured, a little at a time

    // The text selected, from where the left button was pressed to where the mouse is. Equal ends select nothing. The
    // unit's first word or part, which a double or triple click selected, stays selected while dragging.
    MarkdownTextPlace selection_anchor = {}, selection_end = {};
    bool is_selecting = false;               // the left button is held down, moving the selection's end
    MarkdownSelectionUnit selection_unit = MarkdownSelectionUnit::Character;
    MarkdownTextPlace unit_start = {}, unit_end = {};
    ulong double_click_time = 0;             // a press soon after a double click, near it, is a triple click
    QPointF double_click_point;
    QBasicTimer drag_scroll_timer;           // scrolls while a drag is above or below the view

    // The mouse, while it's over the viewport: the deepest block whose box holds it, which VS Code marks with a bar
    // beside it and beside the blocks around it, and what a hit test found under it. The link the left button went
    // down on is followed when the button comes up without a drag.
    QPointF mouse_point;
    bool is_mouse_over = false;
    uint32_t hovered_block = NO_MARKDOWN_BLOCK;
    MarkdownHit hover = {};
    QString pressed_link_target;
    uint32_t copied_code_block = NO_MARKDOWN_BLOCK;     // the code block whose copy button shows its check mark
    QBasicTimer copied_timer;
    bool flashes_copies = true;              // a copy flashes the selection, as the editor's do
    QElapsedTimer flash_clock;
    QBasicTimer flash_timer;

    // The text part being drawn, and what else the drawing does: a hit test finds what's at hit_point in hit, the last
    // part at or before it in reading order; copying adds the selected text to copied_text.
    uint64_t drawn_part = 0;
    MarkdownTextPass text_pass = MarkdownTextPass::Draw;
    QPointF hit_point;
    MarkdownHit hit = {};
    QString hit_link_target;
    MarkdownSearch search = {};
    const QRegularExpression *find_expression = nullptr;    // the find bar's, whose matches are highlighted, or null
    QString copied_text;
    uint64_t last_copied_part = 0;
    float last_copied_top = 0;

    // How it looks: from the theme, the appearance and the editor's font size.
    const Theme *theme = nullptr;
    TextAppearance appearance;
    float font_size = 14;                    // the body text's, in pixels
    QFont body_font, code_font;
    QColor paper_color, text_color, muted_color, border_color, code_background_color, link_color;
    QColor code_border_color, inline_code_color, quote_bar_color, header_border_color;
    QTextCharFormat selected_format;         // the theme's selection colors
    QTextCharFormat matched_format;          // a find match's, the selection's color halfway to the paper, as the editor's
    float no_break_space_width = 0;          // the body font's, which images and padding widen
    float display_width = 0;                 // the width of the text being built, which images shrink to fit
    std::vector<MarkdownDrawnImage> drawn_images;

    // Scratch for the leaf being laid out.
    MarkdownInlineData inline_data;
    QTextLayout layout;
    QString display_text;
    QList<QTextLayout::FormatRange> display_formats;
    std::vector<MarkdownTextLink> display_links;
    std::vector<MarkdownTextImage> display_images;
    std::vector<MarkdownTextBox> display_boxes;
    QString image_alts;
    std::vector<Token> tokens;
    std::vector<float> column_widths;
    std::vector<char16_t> attribute_value, media_value;

    // Scratch: the blocks and places before an edit, to match the new ones against, and the containers open while
    // placing.
    std::vector<MarkdownBlock> old_blocks;
    std::vector<MarkdownPlace> old_places;
    MarkdownData edited_part;                // the part of the document an edit changed, read again on its own
    std::vector<MarkdownPlacing> placing_stack;
    uint32_t placing_details_depth = 0;      // the <details> open in the source while placing
    uint32_t placing_hidden_depth = 0;       // the depth of the closed one hiding what's placed, or 0
    bool is_details_open = false;            // the HTML block being laid out opens an open <details>

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void timerEvent(QTimerEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool viewportEvent(QEvent *event) override;
};

// Every preview, which the images' workers' results reach.
static std::vector<MarkdownPreview *> markdown_previews;

MarkdownPreview::MarkdownPreview()
{
    markdown_previews.push_back(this);
    setFrameStyle(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);    // every pixel is drawn, so a scroll can move them
    viewport()->setMouseTracking(true);
    verticalScrollBar()->setSingleStep(40);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
}

static float em(const MarkdownPreview &preview, float ems)
{
    return preview.font_size * ems;
}

// VS Code's CSS pixels at the preview's font size.
static float css_pixels(const MarkdownPreview &preview, float pixels)
{
    return pixels * preview.font_size / 14;
}

static float body_line_height(const MarkdownPreview &preview)
{
    return std::round(css_pixels(preview, MARKDOWN_LINE_HEIGHT));
}

static float code_line_height(const MarkdownPreview &preview)
{
    return std::round(preview.font_size * MARKDOWN_CODE_LINE_HEIGHT);
}

// The width of the document's text, between the side padding.
static float markdown_text_width(const MarkdownPreview &preview)
{
    return qMax(1.0f, float(preview.viewport()->width()) - 2 * css_pixels(preview, MARKDOWN_SIDE_PADDING));
}

static QFont heading_font(const MarkdownPreview &preview, uint32_t level)
{
    QFont font = preview.body_font;
    font.setPixelSize(int(std::round(preview.font_size * MARKDOWN_HEADING_SIZES[level - 1])));
    font.setWeight(QFont::DemiBold);
    return font;
}

//
// How it looks.
//

// GitHub's alert colors: note, tip, important, warning and caution, on dark and on light paper.
static QColor alert_color(const MarkdownPreview &preview, MarkdownAlert alert)
{
    static const Col32 DARK[5] = {rgba(0x44, 0x93, 0xF8, 1), rgba(0x3F, 0xB9, 0x50, 1), rgba(0xAB, 0x7D, 0xF8, 1), rgba(0xD2, 0x99, 0x22, 1), rgba(0xF8, 0x51, 0x49, 1)};
    static const Col32 LIGHT[5] = {rgba(0x09, 0x69, 0xDA, 1), rgba(0x1A, 0x7F, 0x37, 1), rgba(0x82, 0x50, 0xDF, 1), rgba(0x9A, 0x67, 0x00, 1), rgba(0xD1, 0x24, 0x2F, 1)};
    return appearance_color(*preview.theme, preview.appearance, (preview.theme->dark ? DARK : LIGHT)[int(alert) - 1]);
}

// The preview takes the editor's theme, appearance and font size. Its text is the interface's font at 7/6 of the
// editor's size, 14 px at the default 12, and its code the editor's font at the same size, the family named or the
// editor's default when the name is empty. Both ask for vertical hinting, which draws them with DirectWrite, as the
// editor's text is, color emoji included. The colors are VS Code's Dark Modern ones, as blends of the theme's paper
// and text: code blocks' background and border, inline code's background, quotes' bar, and tables' header rule.
static void apply_markdown_style(MarkdownPreview &preview, const Theme &theme, const TextAppearance &appearance, int editor_font_size,
                                 const QString &code_family)
{
    float size = std::round(editor_font_size * 7.0f / 6.0f);
    QFont code = editor_code_font(code_family);
    code.setPixelSize(int(size));
    bool is_resized = size != preview.font_size || code != preview.code_font;
    preview.theme = &theme;
    preview.appearance = appearance;
    preview.font_size = size;

    preview.body_font = QApplication::font();
    preview.body_font.setPixelSize(int(size));
    preview.body_font.setHintingPreference(QFont::PreferVerticalHinting);
    preview.code_font = code;

    Col32 paper = theme.paper, ink = theme.ink[size_t(Ink::Text)];
    preview.paper_color = appearance_color(theme, appearance, paper);
    preview.text_color = appearance_color(theme, appearance, ink);
    preview.muted_color = appearance_color(theme, appearance, BlendColor(paper, ink, 62));
    preview.border_color = appearance_color(theme, appearance, BlendColor(paper, ink, 18));
    preview.code_background_color = appearance_color(theme, appearance, BlendColor(paper, ink, 7));
    preview.code_border_color = appearance_color(theme, appearance, BlendColor(paper, ink, 10));
    preview.inline_code_color = appearance_color(theme, appearance, BlendColor(paper, ink, 17));
    preview.quote_bar_color = appearance_color(theme, appearance, BlendColor(paper, ink, 38));
    preview.header_border_color = appearance_color(theme, appearance, BlendColor(paper, ink, 69));
    preview.link_color = alert_color(preview, MarkdownAlert::Note);    // GitHub's link blue
    preview.selected_format = QTextCharFormat();
    preview.matched_format = QTextCharFormat();
    preview.matched_format.setBackground(appearance_color(theme, appearance, BlendColor(theme.paper, theme.selection, 50)));
    preview.selected_format.setBackground(appearance_color(theme, appearance, theme.selection));
    if (ColorAlpha(theme.selectionText))
        preview.selected_format.setForeground(appearance_color(theme, appearance, theme.selectionText));
    preview.no_break_space_width = float(QFontMetricsF(preview.body_font).horizontalAdvance(QChar(0x00A0)));

    if (is_resized) {
        for (MarkdownPlace &place : preview.places)
            place.is_measured = false;
        preview.measured_width = 0;
    }
    preview.needs_placing = true;
    preview.viewport()->update();
}

static const char *const MARKDOWN_ALERT_TITLES[5] = {"Note", "Tip", "Important", "Warning", "Caution"};

//
// Text to lay out: a leaf's inlines as one string with formats, links and images.
//

// The styles of the text being added, which combine.
enum : uint32_t {
    DISPLAY_BOLD = 1, DISPLAY_ITALIC = 2, DISPLAY_STRIKE = 4, DISPLAY_CODE = 8, DISPLAY_LINK = 16, DISPLAY_SUPERSCRIPT = 32,
    DISPLAY_SUBSCRIPT = 64, DISPLAY_KEYBOARD = 128,
};

// What building the display text keeps track of: how deep each style goes, the open links, and the image whose alt
// text is being read.
struct MarkdownDisplayState {
    uint32_t depths[8];          // how many of each style are open, by bit
    uint32_t link_stack[16];
    uint32_t link_depth;
    bool is_in_image;
    uint32_t image_depth;
    uint32_t image_link;
    int alt_start;
    bool is_in_picture;          // between <picture> and </picture>
    bool has_picture_source;     // a <source> there matched the theme
    uint32_t picture_link;
};

static uint32_t display_style(const MarkdownDisplayState &state)
{
    uint32_t style = 0;
    for (uint32_t bit = 0; bit < 8; ++bit) {
        if (state.depths[bit] > 0)
            style |= 1u << bit;
    }
    return style;
}

static uint32_t style_bit_index(uint32_t style)
{
    uint32_t index = 0;
    while ((style >> index) != 1)
        index += 1;
    return index;
}

// A no-break space widened to a width: the room for an image, or for the padding of a code box.
static void add_display_spacer(MarkdownPreview &preview, float width)
{
    int position = int(preview.display_text.size());
    preview.display_text.append(QChar(0x00A0));
    QTextCharFormat format;
    format.setFontLetterSpacingType(QFont::AbsoluteSpacing);
    format.setFontLetterSpacing(width - preview.no_break_space_width);
    preview.display_formats.append({position, 1, format});
}

// Appends text with the state's styles, as a format range that runs on from the last when the style is the same.
// Inline code and keys get padding on both sides, inside the box drawn behind them.
static void add_display_text(MarkdownPreview &preview, const MarkdownDisplayState &state, const QChar *characters, int length, uint32_t extra_style)
{
    if (length <= 0)
        return;
    uint32_t style = display_style(state) | extra_style | (state.link_depth > 0 ? DISPLAY_LINK : 0);
    bool is_boxed = (style & (DISPLAY_CODE | DISPLAY_KEYBOARD)) != 0;
    float box_padding = css_pixels(preview, MARKDOWN_INLINE_CODE_PADDING);
    if (is_boxed)
        add_display_spacer(preview, box_padding);
    int start = int(preview.display_text.size());
    preview.display_text.append(characters, length);

    QTextCharFormat format;
    if (style & DISPLAY_BOLD)
        format.setFontWeight(QFont::Bold);
    if (style & DISPLAY_ITALIC)
        format.setFontItalic(true);
    if (style & DISPLAY_STRIKE)
        format.setFontStrikeOut(true);
    if (is_boxed)
        format.setFont(preview.code_font, QTextCharFormat::FontPropertiesSpecifiedOnly);
    if (style & DISPLAY_LINK)
        format.setForeground(preview.link_color);
    if (style & DISPLAY_SUPERSCRIPT)
        format.setVerticalAlignment(QTextCharFormat::AlignSuperScript);
    if (style & DISPLAY_SUBSCRIPT)
        format.setVerticalAlignment(QTextCharFormat::AlignSubScript);

    QTextLayout::FormatRange *last = preview.display_formats.isEmpty() ? nullptr : &preview.display_formats.last();
    if (last && last->start + last->length == start && last->format == format)
        last->length += length;
    else
        preview.display_formats.append({start, length, format});

    // The link, run on from the last when it's the same one.
    if (state.link_depth > 0) {
        uint32_t link = state.link_stack[state.link_depth - 1];
        MarkdownTextLink *last_link = preview.display_links.empty() ? nullptr : &preview.display_links.back();
        if (last_link && last_link->link == link && last_link->start + last_link->length == start)
            last_link->length += length;
        else
            preview.display_links.push_back({start, length, link});
    }

    if (is_boxed) {
        add_display_spacer(preview, box_padding);
        preview.display_boxes.push_back({start - 1, length + 2, (style & DISPLAY_KEYBOARD) != 0});
    }
}

// A link target of the preview's own, as for an HTML <a> or <img>, kept with the inline links.
static uint32_t add_display_link(MarkdownPreview &preview, const char16_t *destination, uint32_t length)
{
    MarkdownInlineData &inlines = preview.inline_data;
    MarkdownLinkTarget target = {};
    target.destination_start = uint32_t(inlines.link_text.size());
    inlines.link_text.insert(inlines.link_text.end(), destination, destination + length);
    target.destination_length = length;
    target.title_start = uint32_t(inlines.link_text.size());
    inlines.links.push_back(target);
    return uint32_t(inlines.links.size() - 1);
}

// An image's place: a spacer as wide as the image, in the link around it when there is one. The image is its link's
// destination: a URL, a github.com "blob" URL being its raw file as on GitHub, or a file relative to the document's
// folder. Its size is the one the HTML gives, in CSS pixels, or its own, an attribute giving one side scaling the
// other, shrunk to the text's width with its shape kept. Until its size is known, and when it can't be read, it's its
// alt text in a box.
static void add_display_image(MarkdownPreview &preview, const MarkdownDisplayState &state, uint32_t link, int alt_start, int alt_length, float width,
                              float height)
{
    const MarkdownLinkTarget &target = preview.inline_data.links[link];
    QString destination = QString::fromUtf16(preview.inline_data.link_text.data() + target.destination_start, qsizetype(target.destination_length));
    uint32_t index = NO_IMAGE;
    if (destination.startsWith(QStringLiteral("http://")) || destination.startsWith(QStringLiteral("https://"))) {
        if (destination.startsWith(QStringLiteral("https://github.com/")))
            destination.replace(QStringLiteral("/blob/"), QStringLiteral("/raw/"));
        index = find_markdown_image(destination);
    } else if (!destination.isEmpty() && !destination.startsWith(QStringLiteral("data:")) && preview.document && !preview.document->file_path.isEmpty()) {
        qsizetype end = 0;
        while (end < destination.size() && destination[end] != u'?' && destination[end] != u'#')
            end += 1;
        QString path = QUrl::fromPercentEncoding(destination.left(end).toUtf8());
        index = find_markdown_image(QFileInfo(preview.document->file_path).absoluteDir().absoluteFilePath(path));
    }

    const MarkdownImage *image = index != NO_IMAGE ? &image_data.images[index] : nullptr;
    if (image && image->state != MarkdownImageState::Failed && image->natural_width > 0 && image->natural_height > 0) {
        float natural_width = css_pixels(preview, float(image->natural_width)), natural_height = css_pixels(preview, float(image->natural_height));
        if (width > 0 && height <= 0) {
            height = width * natural_height / natural_width;
        } else if (height > 0 && width <= 0) {
            width = height * natural_width / natural_height;
        } else if (width <= 0) {
            width = natural_width;
            height = natural_height;
        }
    }
    if (width > preview.display_width && height > 0) {
        height *= preview.display_width / width;
        width = preview.display_width;
    }

    // The alt text in a box, while the size isn't known or the image can't be read.
    if (width <= 0 || height <= 0 || (image && image->state == MarkdownImageState::Failed)) {
        index = NO_IMAGE;
        QFontMetricsF metrics(preview.body_font);
        QString alt = preview.image_alts.mid(alt_start, alt_length);
        width = float(metrics.horizontalAdvance(alt.isEmpty() ? QStringLiteral("image") : alt)) + em(preview, 1.0f);
        height = float(metrics.height()) + em(preview, 0.5f);
    }

    int position = int(preview.display_text.size());
    preview.display_images.push_back({position, width, height, index, alt_start, alt_length});
    add_display_spacer(preview, width);
    if (state.link_depth > 0)
        preview.display_links.push_back({position, 1, state.link_stack[state.link_depth - 1]});
}

// An HTML width or height: pixels, or a percentage of the text's width. 0 when there's none.
static float html_length(const MarkdownPreview &preview, const std::vector<char16_t> &value)
{
    QString text = QString::fromUtf16(value.data(), qsizetype(value.size())).trimmed();
    bool is_percent = text.endsWith(u'%');
    float number = (is_percent ? text.chopped(1) : text).toFloat();
    return is_percent ? preview.display_width * number / 100 : css_pixels(preview, number);
}

// An HTML attribute's value in a tag's text, decoded, into out. Says whether the tag has it.
static bool find_html_attribute(const char16_t *tag, uint32_t length, const char *name, std::vector<char16_t> &out)
{
    out.clear();
    uint32_t name_length = uint32_t(std::strlen(name));
    for (uint32_t at = 1; at + name_length < length; ++at) {
        char16_t before = tag[at - 1];
        if (!(before == u' ' || before == u'\t' || before == u'\n'))
            continue;
        bool is_name = true;
        for (uint32_t each = 0; each < name_length && is_name; ++each)
            is_name = (tag[at + each] | 0x20) == char16_t(name[each]);
        if (!is_name)
            continue;
        uint32_t index = at + name_length;
        while (index < length && (tag[index] == u' ' || tag[index] == u'\t' || tag[index] == u'\n'))
            index += 1;
        if (index >= length || tag[index] != u'=')
            continue;
        index += 1;
        while (index < length && (tag[index] == u' ' || tag[index] == u'\t' || tag[index] == u'\n'))
            index += 1;
        char16_t quote = index < length ? tag[index] : 0;
        uint32_t start = index, end;
        if (quote == u'"' || quote == u'\'') {
            start = index + 1;
            end = start;
            while (end < length && tag[end] != quote)
                end += 1;
        } else {
            end = start;
            while (end < length && tag[end] != u' ' && tag[end] != u'>' && tag[end] != u'/' && tag[end] != u'\t' && tag[end] != u'\n')
                end += 1;
        }
        append_markdown_unescaped(out, tag, start, end);
        return true;
    }
    return false;
}

// Whether a tag's text names a tag, ignoring case, and whether it closes.
static bool is_html_tag(const char16_t *tag, uint32_t length, const char *name, bool &is_closing)
{
    uint32_t at = 1;
    is_closing = at < length && tag[at] == u'/';
    if (is_closing)
        at += 1;
    uint32_t name_length = uint32_t(std::strlen(name));
    for (uint32_t each = 0; each < name_length; ++each) {
        if (at + each >= length || (tag[at + each] | 0x20) != char16_t(name[each]))
            return false;
    }
    char16_t after = at + name_length < length ? tag[at + name_length] : u'>';
    return after == u'>' || after == u' ' || after == u'/' || after == u'\t' || after == u'\n';
}

// The HTML GitHub's READMEs use, drawn: line breaks, bold, italic, strikethrough, code, keys, sub- and superscript,
// links and images, with <picture> choosing the source for a dark or light theme. Other tags are left out and their
// text shows.
static void add_display_html(MarkdownPreview &preview, MarkdownDisplayState &state, const char16_t *tag, uint32_t length)
{
    if (length < 3 || tag[1] == u'!' || tag[1] == u'?')
        return;

    struct StyleTag {
        const char *name;
        uint32_t style;
    };
    static const StyleTag STYLE_TAGS[] = {
        {"b", DISPLAY_BOLD}, {"strong", DISPLAY_BOLD}, {"i", DISPLAY_ITALIC}, {"em", DISPLAY_ITALIC}, {"s", DISPLAY_STRIKE},
        {"del", DISPLAY_STRIKE}, {"strike", DISPLAY_STRIKE}, {"code", DISPLAY_CODE}, {"kbd", DISPLAY_KEYBOARD},
        {"sup", DISPLAY_SUPERSCRIPT}, {"sub", DISPLAY_SUBSCRIPT},
    };
    bool is_closing;
    for (const StyleTag &style_tag : STYLE_TAGS) {
        if (is_html_tag(tag, length, style_tag.name, is_closing)) {
            uint32_t &depth = state.depths[style_bit_index(style_tag.style)];
            if (is_closing && depth > 0)
                depth -= 1;
            else if (!is_closing)
                depth += 1;
            return;
        }
    }

    std::vector<char16_t> &attribute = preview.attribute_value;
    if (is_html_tag(tag, length, "br", is_closing)) {
        QChar separator(QChar::LineSeparator);
        add_display_text(preview, state, &separator, 1, 0);
    } else if (is_html_tag(tag, length, "a", is_closing)) {
        if (is_closing && state.link_depth > 0)
            state.link_depth -= 1;
        else if (!is_closing && state.link_depth < 16 && find_html_attribute(tag, length, "href", attribute))
            state.link_stack[state.link_depth++] = add_display_link(preview, attribute.data(), uint32_t(attribute.size()));
    } else if (is_html_tag(tag, length, "summary", is_closing)) {
        // A <details> shows its summary after a triangle, pointing right when it's closed and down when it's open.
        QChar triangle[2] = {QChar(preview.is_details_open ? 0x25BE : 0x25B8), QChar(u' ')};
        if (!is_closing)
            add_display_text(preview, state, triangle, 2, 0);
    } else if (is_html_tag(tag, length, "picture", is_closing)) {
        state.is_in_picture = !is_closing;
        state.has_picture_source = false;
    } else if (is_html_tag(tag, length, "source", is_closing)) {
        // <source media="(prefers-color-scheme: dark)" srcset="...">: the first that suits the theme.
        std::vector<char16_t> &media = preview.media_value;
        if (state.is_in_picture && !state.has_picture_source && find_html_attribute(tag, length, "srcset", attribute)) {
            find_html_attribute(tag, length, "media", media);
            std::u16string_view query(media.data(), media.size());
            bool is_for_dark = query.find(u"dark") != std::u16string_view::npos;
            bool is_for_light = query.find(u"light") != std::u16string_view::npos;
            if ((!is_for_dark && !is_for_light) || (is_for_dark && preview.theme->dark) || (is_for_light && !preview.theme->dark)) {
                state.has_picture_source = true;
                state.picture_link = add_display_link(preview, attribute.data(), uint32_t(attribute.size()));
            }
        }
    } else if (is_html_tag(tag, length, "img", is_closing) && find_html_attribute(tag, length, "src", attribute)) {
        uint32_t link = state.has_picture_source ? state.picture_link : add_display_link(preview, attribute.data(), uint32_t(attribute.size()));
        int alt_start = int(preview.image_alts.size());
        if (find_html_attribute(tag, length, "alt", attribute))
            preview.image_alts.append(QStringView(attribute.data(), qsizetype(attribute.size())));
        float width = find_html_attribute(tag, length, "width", attribute) ? html_length(preview, attribute) : 0;
        float height = find_html_attribute(tag, length, "height", attribute) ? html_length(preview, attribute) : 0;
        add_display_image(preview, state, link, alt_start, int(preview.image_alts.size()) - alt_start, width, height);
    }
}

// Builds the display text, formats, links and images from the inlines just parsed into preview.inline_data.
static void build_display_text(MarkdownPreview &preview, uint32_t base_style, float width)
{
    preview.display_width = width;
    preview.display_text.clear();
    preview.display_formats.clear();
    preview.display_links.clear();
    preview.display_images.clear();
    preview.display_boxes.clear();
    preview.image_alts.clear();

    MarkdownDisplayState state = {};
    for (uint32_t bit = 0; bit < 8; ++bit)
        state.depths[bit] = (base_style >> bit) & 1;

    MarkdownInlineData &inlines = preview.inline_data;
    for (size_t index = 0; index < inlines.inlines.size(); ++index) {
        const MarkdownInline &event = inlines.inlines[index];
        const QChar *text = reinterpret_cast<const QChar *>(inlines.text.data() + event.text_start);

        // An image's description is its alt text, which isn't shown.
        if (state.is_in_image) {
            if (event.kind == MarkdownInlineKind::Text || event.kind == MarkdownInlineKind::Code)
                preview.image_alts.append(text, qsizetype(event.text_length));
            if (event.kind == MarkdownInlineKind::ImageStart)
                state.image_depth += 1;
            if (event.kind == MarkdownInlineKind::ImageEnd && --state.image_depth == 0) {
                state.is_in_image = false;
                add_display_image(preview, state, state.image_link, state.alt_start, int(preview.image_alts.size()) - state.alt_start, 0, 0);
            }
            continue;
        }

        switch (event.kind) {
            case MarkdownInlineKind::Text:
                add_display_text(preview, state, text, int(event.text_length), 0);
                break;
            case MarkdownInlineKind::Code:
                add_display_text(preview, state, text, int(event.text_length), DISPLAY_CODE);
                break;
            // A line break is a space, except where a line starts anyway.
            case MarkdownInlineKind::SoftBreak: {
                if (preview.display_text.isEmpty() || preview.display_text.back() == QChar::LineSeparator)
                    break;
                QChar space(u' ');
                add_display_text(preview, state, &space, 1, 0);
                break;
            }
            case MarkdownInlineKind::HardBreak: {
                QChar separator(QChar::LineSeparator);
                add_display_text(preview, state, &separator, 1, 0);
                break;
            }
            case MarkdownInlineKind::Html:
                add_display_html(preview, state, inlines.text.data() + event.text_start, event.text_length);
                break;
            case MarkdownInlineKind::StyleStart:
            case MarkdownInlineKind::StyleEnd: {
                uint32_t style = event.style == MARKDOWN_STRONG ? DISPLAY_BOLD : event.style == MARKDOWN_EMPHASIS ? DISPLAY_ITALIC : DISPLAY_STRIKE;
                uint32_t &depth = state.depths[style_bit_index(style)];
                if (event.kind == MarkdownInlineKind::StyleStart)
                    depth += 1;
                else if (depth > 0)
                    depth -= 1;
                break;
            }
            case MarkdownInlineKind::LinkStart:
                if (state.link_depth < 16)
                    state.link_stack[state.link_depth++] = event.link;
                break;
            case MarkdownInlineKind::LinkEnd:
                if (state.link_depth > 0)
                    state.link_depth -= 1;
                break;
            case MarkdownInlineKind::ImageStart:
                state.is_in_image = true;
                state.image_depth = 1;
                state.image_link = event.link;
                state.alt_start = int(preview.image_alts.size());
                break;
            case MarkdownInlineKind::ImageEnd:
                break;
            case MarkdownInlineKind::FootnoteReference: {
                QString number = QString::number(event.link);
                QString target = QStringLiteral("#fn-") + number;
                if (state.link_depth < 16) {
                    state.link_stack[state.link_depth++] = add_display_link(preview, reinterpret_cast<const char16_t *>(target.utf16()), uint32_t(target.size()));
                    add_display_text(preview, state, number.constData(), int(number.size()), DISPLAY_SUPERSCRIPT);
                    state.link_depth -= 1;
                }
                break;
            }
        }
    }
}

//
// Laying out and drawing leaves.
//

static bool is_text_place_before(MarkdownTextPlace first, MarkdownTextPlace second)
{
    return first.part < second.part || (first.part == second.part && first.character < second.character);
}

// What a double click selects a run of: a word's letters, digits and underscores (1), or spaces (2). Any other
// character (0) is selected alone.
static int word_character_class(QChar character)
{
    if (character.isLetterOrNumber() || character.isMark() || character == u'_')
        return 1;
    return character.isSpace() ? 2 : 0;
}

// With the images' handling, below.
static void run_markdown_animations();

// Draws an image in a box of the viewport: its pixels once a worker has decoded them at the box's size, scaled from
// another size meanwhile, or a tinted box until it has any. Asks for pixels at the box's size, and starts an
// animation's frames. Notes where it's drawn, so a new frame draws only there.
static void draw_markdown_image(MarkdownPreview &preview, QPainter &painter, uint32_t index, QRectF box)
{
    MarkdownImage &image = image_data.images[index];
    qreal ratio = preview.devicePixelRatioF();
    QSize size(qMax(1, qRound(box.width() * ratio)), qMax(1, qRound(box.height() * ratio)));
    image.last_drawn_time = image_data.clock.elapsed();
    preview.drawn_images.push_back({index, box.toAlignedRect()});

    if (image.pixels.isNull()) {
        painter.fillRect(box, preview.code_background_color);
    } else {
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform, image.pixels.size() != size);
        painter.drawImage(box, image.pixels);
        painter.restore();
    }

    // Pixels at another size are decoded again, an animation from its first frame.
    if (image.pixels.size() != size && !image.is_decoding) {
        delete image.animation;
        image.animation = nullptr;
        decode_markdown_image(index, size);
    } else if (image.animation && !image_data.events->animation_timer.isActive()) {
        run_markdown_animations();
    }
}

// A text part of the leaf being drawn, laid out in preview.layout, drawn at origin with its selected characters and the
// hovered link underlined. A hit test takes it when it starts at or before the point, in a row below the part taken
// last or left of the point; copying adds its selected text, after a tab when it's in the same row as the part before,
// a line break when it's in the same leaf, and a blank line when it isn't.
static void draw_text_part(MarkdownPreview &preview, QPainter &painter, QPointF origin)
{
    QTextLayout &layout = preview.layout;
    uint64_t part = preview.drawn_part;
    preview.drawn_part += 1;
    const QString text = layout.text();
    int length = int(text.size());

    // The selected characters: all of them in a part between the selection's ends, from or to the end's character in
    // a part holding one.
    MarkdownTextPlace start = preview.selection_anchor, end = preview.selection_end;
    if (is_text_place_before(end, start)) {
        start = preview.selection_end;
        end = preview.selection_anchor;
    }
    bool is_selected = part >= start.part && part <= end.part;
    int from = part == start.part ? qMin(start.character, length) : 0;
    int to = part == end.part ? qMin(end.character, length) : length;

    // The find bar's matches, under the selection and a copy's flash, which fades out over it as in the editor.
    QList<QTextLayout::FormatRange> selections;
    int offset = 0;
    while (preview.find_expression && preview.text_pass == MarkdownTextPass::Draw && offset < length) {
        QRegularExpressionMatch match = preview.find_expression->match(text, offset);
        if (!match.hasMatch())
            break;
        int match_start = int(match.capturedStart()), match_end = int(match.capturedEnd());
        if (match_end > match_start)
            selections.append({match_start, match_end - match_start, preview.matched_format});
        offset = qMax(match_end, match_start + 1);
    }
    if (is_selected && to > from) {
        selections.append({from, to - from, preview.selected_format});
        if (preview.flash_timer.isActive()) {
            qreal remaining = qMax(qreal(0), 1 - preview.flash_clock.elapsed() / qreal(FLASH_MILLISECONDS));
            QColor color = appearance_color(*preview.theme, preview.appearance, preview.theme->accents.vimFlash);
            color.setAlphaF(float(remaining * remaining * 0.84));
            QTextCharFormat flash;
            flash.setBackground(color);
            selections.append({from, to - from, flash});
        }
    }
    if (selections.isEmpty())
        layout.draw(&painter, origin);
    else
        layout.draw(&painter, origin, selections);

    // The hovered link's underline, in pieces where it wraps, a pixel and a half below the baseline.
    const MarkdownHit &hover = preview.hover;
    if (preview.text_pass == MarkdownTextPass::Draw && part == hover.link_part) {
        QTextLine first = layout.lineForTextPosition(hover.link_start);
        QTextLine last = layout.lineForTextPosition(hover.link_start + hover.link_length - 1);
        for (int number = first.lineNumber(); first.isValid() && last.isValid() && number <= last.lineNumber(); ++number) {
            QTextLine line = layout.lineAt(number);
            float left = float(number == first.lineNumber() ? line.cursorToX(hover.link_start) : line.x());
            float right = float(number == last.lineNumber() ? line.cursorToX(hover.link_start + hover.link_length) : line.x() + line.naturalTextWidth());
            float y = float(origin.y() + line.y() + line.ascent()) + 1.5f;
            painter.fillRect(QRectF(origin.x() + left, std::floor(y), right - left, 1), preview.link_color);
        }
    }

    // A hit test: the line at the point, the place between characters nearest it, the run of word characters around
    // the character it's on, and the link that character is in when the point is on the line's text.
    if (preview.text_pass == MarkdownTextPass::HitTest) {
        QPointF point = preview.hit_point - origin;
        MarkdownHit &hit = preview.hit;
        bool is_new_row = float(origin.y()) > hit.part_top;
        if (point.y() >= 0 && (is_new_row || point.x() >= 0)) {
            int line_number = 0;
            for (int number = 1; number < layout.lineCount(); ++number) {
                if (layout.lineAt(number).y() <= point.y())
                    line_number = number;
            }
            QTextLine line = layout.lineAt(line_number);
            hit.place = {part, line.isValid() ? line.xToCursor(point.x()) : 0};
            hit.part_top = float(origin.y());
            hit.part_length = length;
            hit.is_over_text = line.isValid() && point.x() >= line.x() && point.x() < line.x() + line.naturalTextWidth() &&
                               point.y() >= line.y() && point.y() < line.y() + line.height();

            int under = line.isValid() ? line.xToCursor(point.x(), QTextLine::CursorOnCharacter) : 0;
            under = qBound(0, under, qMax(0, length - 1));
            hit.word_start = hit.word_end = under;
            if (length > 0) {
                int word_class = word_character_class(text[under]);
                hit.word_end = under + 1;
                while (word_class && hit.word_start > 0 && word_character_class(text[hit.word_start - 1]) == word_class)
                    hit.word_start -= 1;
                while (word_class && hit.word_end < length && word_character_class(text[hit.word_end]) == word_class)
                    hit.word_end += 1;
            }

            hit.link_part = UINT64_MAX;
            for (const MarkdownTextLink &link : preview.display_links) {
                if (!hit.is_over_text || under < link.start || under >= link.start + link.length)
                    continue;
                hit.link_part = part;
                hit.link_start = link.start;
                hit.link_length = link.length;
                const MarkdownLinkTarget &target = preview.inline_data.links[link.link];
                const char16_t *destination = preview.inline_data.link_text.data() + target.destination_start;
                preview.hit_link_target.setUnicode(reinterpret_cast<const QChar *>(destination), qsizetype(target.destination_length));
            }
        }
    }

    // The copy leaves out what isn't text: the no-break spaces that hold images' places and pad inline code.
    if (preview.text_pass == MarkdownTextPass::Copy && is_selected) {
        QString &copied = preview.copied_text;
        if (preview.last_copied_part != UINT64_MAX) {
            bool is_same_leaf = part >> 32 == preview.last_copied_part >> 32;
            if (is_same_leaf && float(origin.y()) == preview.last_copied_top)
                copied.append(u'\t');
            else
                copied.append(is_same_leaf ? QStringLiteral("\n") : QStringLiteral("\n\n"));
        }
        const QString text = layout.text();
        for (int index = from; index < to; ++index) {
            QChar character = text[index];
            if (character == QChar::LineSeparator)
                copied.append(u'\n');
            else if (character != QChar(0x00A0))
                copied.append(character);
        }
        preview.last_copied_part = part;
        preview.last_copied_top = float(origin.y());
    }
}

// A search pass's look at a text part: its matches counted, and the one wanted kept. Empty matches are passed over.
static void search_text_part(MarkdownPreview &preview, const QString &text)
{
    MarkdownSearch &search = preview.search;
    uint64_t part = preview.drawn_part;
    preview.drawn_part += 1;
    int offset = 0;
    while (offset < int(text.size())) {
        QRegularExpressionMatch match = search.expression->match(text, offset);
        if (!match.hasMatch())
            break;
        int start = int(match.capturedStart()), end = int(match.capturedEnd());
        offset = qMax(end, start + 1);
        if (end == start)
            continue;

        MarkdownTextPlace match_start = {part, start}, match_end = {part, end};
        search.count += 1;
        if (search.count == 1) {
            search.first_start = match_start;
            search.first_end = match_end;
        }
        search.last_start = match_start;
        search.last_end = match_end;
        if (match_start.part == search.selection_start.part && start == search.selection_start.character && match_end.part == search.selection_end.part &&
            end == search.selection_end.character)
            search.selected_number = search.count;
        bool is_before_from = is_text_place_before(match_start, search.from);
        if (search.is_backwards ? is_before_from : !is_before_from && search.found_start.part == UINT64_MAX) {
            search.found_start = match_start;
            search.found_end = match_end;
        }
    }
}

// Lays the display text out in width, wrapping, each line at least line_height tall with the text in its middle, and
// an image on a line sitting on its baseline and making the line taller when it must. Draws it at origin when there's
// a painter. Returns its height. A search pass only searches it.
static float lay_out_display_text(MarkdownPreview &preview, const QFont &font, float line_height, float width, Qt::Alignment alignment,
                                  QPainter *painter, QPointF origin)
{
    if (preview.text_pass == MarkdownTextPass::Search) {
        search_text_part(preview, preview.display_text);
        return 0;
    }

    QTextLayout &layout = preview.layout;
    layout.setText(preview.display_text);
    layout.setFont(font);
    layout.setFormats(preview.display_formats);
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setAlignment(alignment);
    layout.setTextOption(option);

    float y = 0;
    layout.beginLayout();
    while (true) {
        QTextLine line = layout.createLine();
        if (!line.isValid())
            break;
        line.setLineWidth(qMax(1.0f, width));
        float ascent = float(line.ascent()), descent = float(line.descent());
        float half_leading = qMax(0.0f, (line_height - ascent - descent) / 2);
        float image_height = 0;
        for (const MarkdownTextImage &image : preview.display_images) {
            if (image.position >= line.textStart() && image.position < line.textStart() + line.textLength())
                image_height = qMax(image_height, image.height);
        }
        float baseline = y + qMax(half_leading + ascent, image_height);
        line.setPosition(QPointF(0, baseline - ascent));
        y = baseline + descent + half_leading;
    }
    layout.endLayout();

    if (!painter)
        return y;

    // Inline code and keys: a box behind each, in pieces where the text wraps, as tall as the code font and a pixel
    // more above and below. A key's box has a border.
    if (!preview.display_boxes.empty()) {
        QFontMetricsF code_metrics(preview.code_font);
        float padding = css_pixels(preview, 1);
        float box_ascent = float(code_metrics.ascent()) + padding;
        float box_height = float(code_metrics.ascent() + code_metrics.descent()) + 2 * padding;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setBrush(preview.inline_code_color);
        for (const MarkdownTextBox &box : preview.display_boxes) {
            QTextLine first = layout.lineForTextPosition(box.start);
            QTextLine last = layout.lineForTextPosition(box.start + box.length - 1);
            if (!first.isValid() || !last.isValid())
                continue;
            painter->setPen(box.is_keyboard ? QPen(preview.border_color, 1) : QPen(Qt::NoPen));
            for (int number = first.lineNumber(); number <= last.lineNumber(); ++number) {
                QTextLine line = layout.lineAt(number);
                float left = float(number == first.lineNumber() ? line.cursorToX(box.start) : line.x());
                float right = float(number == last.lineNumber() ? line.cursorToX(box.start + box.length) : line.x() + line.naturalTextWidth());
                float baseline = float(line.y() + line.ascent());
                QRectF rectangle(origin.x() + left, origin.y() + baseline - box_ascent, right - left, box_height);
                painter->drawRoundedRect(rectangle.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
            }
        }
        painter->restore();
    }

    draw_text_part(preview, *painter, origin);

    // Images, or their alt text in a box.
    for (const MarkdownTextImage &image : preview.display_images) {
        QTextLine line = layout.lineForTextPosition(image.position);
        if (!line.isValid())
            continue;
        float x = float(line.cursorToX(image.position));
        float bottom = float(line.y() + line.ascent());
        QRectF box(origin.x() + x, origin.y() + bottom - image.height, image.width, image.height);
        if (image.image != NO_IMAGE) {
            if (preview.text_pass == MarkdownTextPass::Draw)
                draw_markdown_image(preview, *painter, image.image, box);
            continue;
        }
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(preview.border_color, 1));
        painter->setBrush(preview.code_background_color);
        painter->drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
        painter->setPen(preview.muted_color);
        painter->setFont(preview.body_font);
        QString alt = preview.image_alts.mid(image.alt_start, image.alt_length);
        painter->drawText(box, Qt::AlignCenter, alt.isEmpty() ? QStringLiteral("image") : alt);
        painter->restore();
    }
    return y;
}

// A heading's or paragraph's inlines, laid out and maybe drawn. Returns its height.
static float lay_out_text_leaf(MarkdownPreview &preview, uint32_t block, float width, QPainter *painter, QPointF origin)
{
    const MarkdownBlock &leaf = preview.data.blocks[block];
    const char16_t *units = preview.document->text.units.data();
    parse_markdown_inlines(preview.data, units, block, preview.inline_data);
    if (leaf.kind == MarkdownBlockKind::Heading) {
        build_display_text(preview, 0, width);
        QFont font = heading_font(preview, leaf.heading_level);
        float line_height = std::round(float(font.pixelSize()) * MARKDOWN_HEADING_LINE_HEIGHT);
        float height = lay_out_display_text(preview, font, line_height, width, Qt::AlignLeft, painter, origin);

        // h1 and h2 have a rule under them, below 0.3em of their own size.
        if (leaf.heading_level <= 2) {
            height += 0.3f * float(font.pixelSize());
            if (painter)
                painter->fillRect(QRectF(origin.x(), origin.y() + height, width, 1), preview.border_color);
            height += 1;
        }
        return height;
    }

    build_display_text(preview, 0, width);

    // A footnote's last paragraph ends with a link back to where it's referred to, as on GitHub.
    const MarkdownBlock &parent = preview.data.blocks[leaf.parent];
    if (parent.kind == MarkdownBlockKind::FootnoteDefinition && parent.last_child == block) {
        QString target = QStringLiteral("#fnref-") + QString::number(parent.footnote.number);
        MarkdownDisplayState state = {};
        state.link_stack[0] = add_display_link(preview, reinterpret_cast<const char16_t *>(target.utf16()), uint32_t(target.size()));
        state.link_depth = 1;
        static const QChar BACK_ARROW[3] = {QChar(u' '), QChar(0x21A9), QChar(0xFE0E)};
        add_display_text(preview, state, BACK_ARROW, 3, 0);
    }
    return lay_out_display_text(preview, preview.body_font, body_line_height(preview), width, Qt::AlignLeft, painter, origin);
}

// Whether a <details> or </details> tag starts at a '<' in the units, which end at end.
static bool is_details_tag(const char16_t *units, uint32_t at, uint32_t end, bool &is_closing)
{
    is_closing = at + 1 < end && units[at + 1] == u'/';
    uint32_t name = at + (is_closing ? 2 : 1);
    if (name + 7 >= end)
        return false;
    static const char DETAILS[] = "details";
    for (uint32_t each = 0; each < 7; ++each) {
        if ((units[name + each] | 0x20) != char16_t(DETAILS[each]))
            return false;
    }
    char16_t after = units[name + 7];
    return after == u'>' || after == u' ' || after == u'\t' || after == u'\n' || after == u'\r' || after == u'/';
}

// Whether an HTML block opens a <details>, and whether its first one shows its contents: its open attribute, unless
// it's been clicked the other way.
static bool find_details_opening(const MarkdownPreview &preview, uint32_t index, bool &is_open)
{
    const MarkdownBlock &block = preview.data.blocks[index];
    const char16_t *units = preview.document->text.units.data();
    is_open = false;
    for (uint32_t at = block.source_start; at < block.source_end && block.kind == MarkdownBlockKind::HtmlBlock; ++at) {
        bool is_closing;
        if (units[at] != u'<' || !is_details_tag(units, at, block.source_end, is_closing) || is_closing)
            continue;
        uint32_t tag_end = at;
        while (tag_end < block.source_end && units[tag_end] != u'>')
            tag_end += 1;
        bool has_open = std::u16string_view(units + at, tag_end - at).find(u" open") != std::u16string_view::npos;
        is_open = has_open != preview.places[index].is_details_toggled;
        return true;
    }
    return false;
}

// An HTML block, its tags drawn as add_display_html draws them. A block that opens with align="center" or "right" is
// aligned so.
static float lay_out_html_leaf(MarkdownPreview &preview, uint32_t block, float width, QPainter *painter, QPointF origin)
{
    const char16_t *units = preview.document->text.units.data();
    const MarkdownBlock &leaf = preview.data.blocks[block];
    const MarkdownLine &first = preview.data.lines[leaf.lines_first];
    std::u16string_view opening(units + first.start, first.end - first.start);
    Qt::Alignment alignment = Qt::AlignLeft;
    if (opening.find(u"align=\"center\"") != std::u16string_view::npos || opening.find(u"align=center") != std::u16string_view::npos)
        alignment = Qt::AlignHCenter;
    else if (opening.find(u"align=\"right\"") != std::u16string_view::npos)
        alignment = Qt::AlignRight;

    parse_markdown_inlines(preview.data, units, block, preview.inline_data);
    bool opens_details = find_details_opening(preview, block, preview.is_details_open);
    build_display_text(preview, 0, width);

    // A <details> without a <summary> shows GitHub's "Details", which opens it.
    if (opens_details && preview.display_text.trimmed().isEmpty()) {
        MarkdownDisplayState state = {};
        QString details = QString(QChar(preview.is_details_open ? 0x25BE : 0x25B8)) + QStringLiteral(" Details");
        add_display_text(preview, state, details.constData(), int(details.size()), 0);
    }
    if (preview.display_text.trimmed().isEmpty() && preview.display_images.empty())
        return 0;
    return lay_out_display_text(preview, preview.body_font, body_line_height(preview), width, alignment, painter, origin);
}

// The colors a code block's language gives its lines, from the editor's lexer, as format ranges for one line.
static void add_code_line_formats(MarkdownPreview &preview, std::u16string_view line, Language language, LexState &state,
                                  QList<QTextLayout::FormatRange> &formats)
{
    formats.clear();
    if (language == Language::Plain)
        return;
    tokenize_line(line, language, state, preview.tokens);
    for (const Token &token : preview.tokens) {
        if (token.ink == Ink::Text || token.length == 0)
            continue;
        QTextCharFormat format;
        format.setForeground(appearance_color(*preview.theme, preview.appearance, preview.theme->ink[size_t(token.ink)]));
        if (token.ink == Ink::Comment && preview.theme->italicComments)
            format.setFontItalic(true);
        formats.append({int(token.start), int(token.length), format});
    }
}

// A code line's width in columns, a tab reaching the next multiple of 4, and whether it's all ASCII, which a monospaced
// font draws a column wide.
static uint32_t count_code_columns(const MarkdownLine &line, const char16_t *units, bool &is_ascii)
{
    uint32_t columns = line.virtual_spaces;
    is_ascii = true;
    for (uint32_t index = line.start; index < line.end; ++index) {
        columns = units[index] == u'\t' ? (columns / 4 + 1) * 4 : columns + 1;
        is_ascii = is_ascii && units[index] < 0x80;
    }
    return columns;
}

// A code line's text: the spaces a tab left over before it, and its units.
static QString make_code_line_text(const MarkdownLine &line, const char16_t *units)
{
    QString text(qsizetype(line.virtual_spaces), QChar(u' '));
    text.append(QStringView(units + line.start, qsizetype(line.end - line.start)));
    return text;
}

// Lays a code line out in preview.layout, wrapping at the width, each row line_height tall with the text text_top down
// in it. Returns its rows.
static float lay_out_code_line(MarkdownPreview &preview, const QString &text, const QList<QTextLayout::FormatRange> &formats,
                               const QTextOption &option, float width, float line_height, float text_top)
{
    QTextLayout &layout = preview.layout;
    layout.setText(text);
    layout.setFont(preview.code_font);
    layout.setFormats(formats);
    layout.setTextOption(option);
    layout.beginLayout();
    while (true) {
        QTextLine line = layout.createLine();
        if (!line.isValid())
            break;
        line.setLineWidth(width);
        line.setPosition(QPointF(0, float(line.lineNumber()) * line_height + text_top));
    }
    layout.endLayout();
    return float(qMax(1, layout.lineCount()));
}

// A code block's copy button in the viewport, in its top right corner.
static QRectF code_copy_button_rect(const MarkdownPreview &preview, uint32_t block)
{
    const MarkdownPlace &place = preview.places[block];
    float size = css_pixels(preview, MARKDOWN_COPY_BUTTON_SIZE), inset = css_pixels(preview, MARKDOWN_COPY_BUTTON_INSET);
    float top = place.top - float(preview.verticalScrollBar()->value());
    return QRectF(place.left + place.width - inset - size, top + inset, size, size);
}

// A code block's copy button, while the mouse is over the block or for a while after it copied: two pages, or a check
// mark once it has copied, on a box that lightens under the mouse.
static void draw_code_copy_button(MarkdownPreview &preview, QPainter &painter, uint32_t block)
{
    QRectF button = code_copy_button_rect(preview, block);
    bool is_copied = preview.copied_code_block == block;
    bool is_hovered = preview.is_mouse_over && button.contains(preview.mouse_point);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(preview.code_border_color, 1));
    painter.setBrush(is_hovered ? preview.inline_code_color : preview.code_background_color);
    painter.drawRoundedRect(button.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);

    // The icon in a 16 unit square in the middle.
    float unit = button.width() / 28;
    QPointF corner = button.topLeft() + QPointF(6 * unit, 6 * unit);
    if (is_copied) {
        painter.setPen(QPen(alert_color(preview, MarkdownAlert::Tip), 1.5 * unit, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        QPointF tick[3] = {corner + QPointF(3 * unit, 8.5 * unit), corner + QPointF(6.5 * unit, 12 * unit), corner + QPointF(13 * unit, 4.5 * unit)};
        painter.drawPolyline(tick, 3);
    } else {
        painter.setPen(QPen(preview.text_color, 1.1 * unit));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(corner + QPointF(5 * unit, 2 * unit), QSizeF(9 * unit, 9 * unit)), 1.5 * unit, 1.5 * unit);
        painter.setBrush(is_hovered ? preview.inline_code_color : preview.code_background_color);
        painter.drawRoundedRect(QRectF(corner + QPointF(2 * unit, 5 * unit), QSizeF(9 * unit, 9 * unit)), 1.5 * unit, 1.5 * unit);
    }
    painter.restore();
}

// A code block: its lines in the code font, colored by its language, wrapping at the block's width, inside a padded box
// with a border, as tall as the block's measured height when it's drawn. Only the lines drawn are laid out, and the
// lines too long for a row, to find their rows: a hit test's line at the point, every line for a copy, the lines in
// view for drawing.
static float lay_out_code_leaf(MarkdownPreview &preview, uint32_t block, float width, QPainter *painter, QPointF origin, float view_top, float view_bottom)
{
    const MarkdownBlock &leaf = preview.data.blocks[block];
    const char16_t *units = preview.document->text.units.data();
    float padding = css_pixels(preview, MARKDOWN_CODE_PADDING);
    float line_height = code_line_height(preview);
    float text_width = qMax(1.0f, width - 2 * padding);
    QFontMetricsF metrics(preview.code_font);
    float space_width = float(metrics.horizontalAdvance(u' '));
    uint32_t row_columns = qMax(1u, uint32_t(text_width / space_width));
    float text_top = (line_height - float(metrics.ascent() + metrics.descent())) / 2;
    preview.display_links.clear();

    if (painter) {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(preview.code_border_color, 1));
        painter->setBrush(preview.code_background_color);
        painter->drawRoundedRect(QRectF(origin.x(), origin.y(), width, preview.places[block].height).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        painter->restore();
        painter->setPen(preview.text_color);
    }

    // The language is the info string's first word. Its colors need the lexer's state from every line before.
    Language language = Language::Plain;
    if (leaf.code.fence_char && leaf.code.info_end > leaf.code.info_start) {
        uint32_t word_end = leaf.code.info_start;
        while (word_end < leaf.code.info_end && units[word_end] != u' ' && units[word_end] != u'\t')
            word_end += 1;
        language = language_for_fence(std::u16string_view(units + leaf.code.info_start, word_end - leaf.code.info_start));
        if (language == Language::Count)
            language = Language::Plain;
    }
    bool is_colored = painter && preview.text_pass == MarkdownTextPass::Draw && language != Language::Plain;

    // Each line is a text part, numbered by the line even when the lines above it aren't drawn.
    uint64_t first_part = preview.drawn_part;
    LexState state = {};
    QList<QTextLayout::FormatRange> formats;
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setTabStopDistance(4 * space_width);
    float y = padding;
    for (uint32_t index = 0; index < leaf.lines_count; ++index) {
        const MarkdownLine &line = preview.data.lines[leaf.lines_first + index];
        if (preview.text_pass == MarkdownTextPass::Search) {
            preview.drawn_part = first_part + index;
            search_text_part(preview, make_code_line_text(line, units));
            continue;
        }
        bool is_ascii;
        bool is_one_row = count_code_columns(line, units, is_ascii) <= row_columns && is_ascii;
        QString text;
        if (is_colored || !is_one_row)
            text = make_code_line_text(line, units);
        if (is_colored)
            add_code_line_formats(preview, std::u16string_view(reinterpret_cast<const char16_t *>(text.utf16()), size_t(text.size())), language, state, formats);

        // A line too long for a row is laid out for its rows.
        float rows = 1;
        if (!is_one_row)
            rows = lay_out_code_line(preview, text, formats, option, text_width, line_height, text_top);

        // Whether it's drawn: in view, under a hit test's point or the last line, or copied.
        float top = origin.y() + y, bottom = top + rows * line_height;
        bool is_drawn = top <= view_bottom && bottom >= view_top;
        if (preview.text_pass == MarkdownTextPass::HitTest)
            is_drawn = top <= preview.hit_point.y() && (bottom > preview.hit_point.y() || index + 1 == leaf.lines_count);
        if (!painter || !is_drawn) {
            y += rows * line_height;
            continue;
        }

        if (is_one_row) {
            if (text.isNull())
                text = make_code_line_text(line, units);
            lay_out_code_line(preview, text, formats, option, text_width, line_height, text_top);
        }
        preview.drawn_part = first_part + index;
        draw_text_part(preview, *painter, QPointF(origin.x() + padding, top));
        y += rows * line_height;
    }

    if (painter && preview.text_pass == MarkdownTextPass::Draw && (preview.hovered_block == block || preview.copied_code_block == block))
        draw_code_copy_button(preview, *painter, block);
    return y + padding;
}

// A table: column widths from the cells' natural widths, shrunk to fit when they're too wide, so long cells wrap;
// rows as tall as their tallest cell; the header bold, with a strong rule under it, and a faint one between body rows.
static float lay_out_table_leaf(MarkdownPreview &preview, uint32_t block, float width, QPainter *painter, QPointF origin)
{
    MarkdownData &data = preview.data;
    const MarkdownBlock &table = data.blocks[block];
    const char16_t *units = preview.document->text.units.data();
    uint32_t columns = table.table.column_count;
    float padding_x = css_pixels(preview, MARKDOWN_CELL_PADDING_X), padding_y = css_pixels(preview, MARKDOWN_CELL_PADDING_Y);
    float line_height = body_line_height(preview);

    // Natural widths: each cell laid out on one line. A search needs none.
    std::vector<float> &widths = preview.column_widths;
    widths.assign(columns, 0);
    for (uint32_t row = 0; row < table.lines_count && preview.text_pass != MarkdownTextPass::Search; ++row) {
        find_markdown_table_cells(data, units, block, row);
        for (uint32_t cell = 0; cell < columns; ++cell) {
            uint32_t start = data.cell_starts[cell], end = data.cell_ends[cell];
            parse_markdown_cell_inlines(data, units, start, end, preview.inline_data);
            build_display_text(preview, row == 0 ? DISPLAY_BOLD : 0, width);
            QTextLayout &layout = preview.layout;
            layout.setText(preview.display_text);
            layout.setFont(preview.body_font);
            layout.setFormats(preview.display_formats);
            layout.beginLayout();
            QTextLine line = layout.createLine();
            float natural = 0;
            if (line.isValid()) {
                line.setNumColumns(INT_MAX);
                natural = float(line.naturalTextWidth());
            }
            layout.endLayout();
            for (const MarkdownTextImage &image : preview.display_images)
                natural = qMax(natural, image.width);
            widths[cell] = qMax(widths[cell], natural + 2 * padding_x);
        }
    }

    // Too wide: every column gives up width in proportion, down to a little more than its padding.
    float total = 0;
    for (float column : widths)
        total += column;
    if (total > width && total > 0) {
        float scale = width / total;
        for (float &column : widths)
            column = qMax(2 * padding_x + em(preview, 2), column * scale);
    }
    float table_width = 0;
    for (float column : widths)
        table_width += column;

    // Rows, laid out at the widths, and drawn.
    static const Qt::Alignment ALIGNMENTS[4] = {Qt::AlignLeft, Qt::AlignLeft, Qt::AlignHCenter, Qt::AlignRight};
    float y = 0;
    for (uint32_t row = 0; row < table.lines_count; ++row) {
        find_markdown_table_cells(data, units, block, row);
        const std::vector<uint32_t> &starts = data.cell_starts, &ends = data.cell_ends;

        // The row's height, from its cells.
        float row_height = line_height;
        for (uint32_t cell = 0; cell < columns; ++cell) {
            parse_markdown_cell_inlines(data, units, starts[cell], ends[cell], preview.inline_data);
            build_display_text(preview, row == 0 ? DISPLAY_BOLD : 0, widths[cell] - 2 * padding_x);
            row_height = qMax(row_height, lay_out_display_text(preview, preview.body_font, line_height, widths[cell] - 2 * padding_x, Qt::AlignLeft, nullptr, QPointF()));
        }
        row_height += 2 * padding_y;

        // The rule above the row: the header's under it, and a faint one between body rows.
        if (row > 0) {
            if (painter)
                painter->fillRect(QRectF(origin.x(), origin.y() + y, table_width, 1), row == 1 ? preview.header_border_color : preview.border_color);
            y += 1;
        }

        if (painter) {
            float x = 0;
            for (uint32_t cell = 0; cell < columns; ++cell) {
                parse_markdown_cell_inlines(data, units, starts[cell], ends[cell], preview.inline_data);
                build_display_text(preview, row == 0 ? DISPLAY_BOLD : 0, widths[cell] - 2 * padding_x);
                Qt::Alignment alignment = ALIGNMENTS[int(data.table_alignments[table.table.alignments_first + cell])];
                painter->setPen(preview.text_color);
                lay_out_display_text(preview, preview.body_font, line_height, widths[cell] - 2 * padding_x, alignment, painter,
                                     QPointF(origin.x() + x + padding_x, origin.y() + y + padding_y));
                x += widths[cell];
            }
        }
        y += row_height;
    }
    return y;
}

// A leaf's height at a width, laid out, and drawn at origin when there's a painter.
static float lay_out_leaf(MarkdownPreview &preview, uint32_t block, float width, QPainter *painter, QPointF origin, float view_top, float view_bottom)
{
    switch (preview.data.blocks[block].kind) {
        case MarkdownBlockKind::Paragraph:
        case MarkdownBlockKind::Heading:
            return preview.data.blocks[block].lines_count > 0 ? lay_out_text_leaf(preview, block, width, painter, origin) : 0;
        case MarkdownBlockKind::CodeBlock:
            return lay_out_code_leaf(preview, block, width, painter, origin, view_top, view_bottom);
        case MarkdownBlockKind::HtmlBlock:
            return lay_out_html_leaf(preview, block, width, painter, origin);
        case MarkdownBlockKind::Table:
            return lay_out_table_leaf(preview, block, width, painter, origin);
        // A thematic break is 2 pixels tall, its bottom one drawn.
        case MarkdownBlockKind::ThematicBreak:
            if (painter)
                painter->fillRect(QRectF(origin.x(), origin.y() + 1, width, 1), preview.border_color);
            return 2;
        default:
            return 0;
    }
}

static bool is_leaf(MarkdownBlockKind kind)
{
    return kind == MarkdownBlockKind::Paragraph || kind == MarkdownBlockKind::Heading || kind == MarkdownBlockKind::ThematicBreak ||
           kind == MarkdownBlockKind::CodeBlock || kind == MarkdownBlockKind::HtmlBlock || kind == MarkdownBlockKind::Table ||
           kind == MarkdownBlockKind::FrontMatter;
}

// A leaf's height before it's measured: its lines, each as many rows as its characters would take at about half an
// em each, or a code line's columns at the code font's. Thematic breaks are exact.
static float estimate_leaf_height(MarkdownPreview &preview, uint32_t block, float width)
{
    const MarkdownBlock &leaf = preview.data.blocks[block];
    switch (leaf.kind) {
        case MarkdownBlockKind::ThematicBreak:
            return 2;
        case MarkdownBlockKind::CodeBlock: {
            float padding = css_pixels(preview, MARKDOWN_CODE_PADDING);
            float space_width = float(QFontMetricsF(preview.code_font).horizontalAdvance(u' '));
            float row_columns = qMax(1.0f, std::floor(qMax(1.0f, width - 2 * padding) / space_width));
            const char16_t *units = preview.document->text.units.data();
            float rows = 0;
            for (uint32_t index = leaf.lines_first; index < leaf.lines_first + leaf.lines_count; ++index) {
                bool is_ascii;
                rows += qMax(1.0f, std::ceil(float(count_code_columns(preview.data.lines[index], units, is_ascii)) / row_columns));
            }
            return rows * code_line_height(preview) + 2 * padding;
        }
        case MarkdownBlockKind::FrontMatter:
            return 0;
        case MarkdownBlockKind::Heading:
            return std::round(em(preview, MARKDOWN_HEADING_SIZES[leaf.heading_level - 1] * MARKDOWN_HEADING_LINE_HEIGHT)) +
                   (leaf.heading_level <= 2 ? em(preview, 0.3f * MARKDOWN_HEADING_SIZES[leaf.heading_level - 1]) + 1 : 0);
        case MarkdownBlockKind::Table:
            return float(leaf.lines_count) * (body_line_height(preview) + 2 * css_pixels(preview, MARKDOWN_CELL_PADDING_Y) + 1);
        default: {
            float per_row = qMax(1.0f, width / em(preview, 0.5f));
            float rows = 0;
            for (uint32_t index = leaf.lines_first; index < leaf.lines_first + leaf.lines_count; ++index) {
                const MarkdownLine &line = preview.data.lines[index];
                rows += std::ceil(qMax(1.0f, float(line.end - line.start)) / per_row);
            }
            return rows * body_line_height(preview);
        }
    }
}

//
// Placing blocks.
//

// The margin VS Code's style puts above a block: 24 px above headings but the first level's, 7 px above thematic
// breaks, and none above the rest.
static float margin_above(const MarkdownPreview &preview, uint32_t index)
{
    const MarkdownBlock &block = preview.data.blocks[index];
    if (block.kind == MarkdownBlockKind::Heading)
        return block.heading_level == 1 ? 0 : css_pixels(preview, MARKDOWN_HEADING_MARGIN);
    return block.kind == MarkdownBlockKind::ThematicBreak ? css_pixels(preview, MARKDOWN_RULE_MARGIN) : 0;
}

// The margin it puts below a block: 16 px below paragraphs, headings and HTML, 0.7em below lists, tables and the
// paragraphs of a loose list's items, 1em below code, 7 px below thematic breaks. A tight list's items hold no
// paragraphs, only text, and a list there that starts the item has no margin. Other containers have none of their own.
static float margin_below(const MarkdownPreview &preview, uint32_t index)
{
    const std::vector<MarkdownBlock> &blocks = preview.data.blocks;
    const MarkdownBlock &block = blocks[index];
    const MarkdownBlock &parent = blocks[block.parent];
    bool is_in_item = parent.kind == MarkdownBlockKind::ListItem || parent.kind == MarkdownBlockKind::FootnoteDefinition;
    bool is_in_tight_item = parent.kind == MarkdownBlockKind::ListItem && blocks[parent.parent].list.is_tight;
    switch (block.kind) {
        case MarkdownBlockKind::Paragraph:
            return is_in_tight_item ? 0 : css_pixels(preview, is_in_item ? MARKDOWN_LIST_MARGIN : MARKDOWN_PARAGRAPH_MARGIN);
        case MarkdownBlockKind::Heading:
        case MarkdownBlockKind::HtmlBlock:
            return css_pixels(preview, MARKDOWN_PARAGRAPH_MARGIN);
        case MarkdownBlockKind::List:
            return is_in_tight_item ? 0 : css_pixels(preview, MARKDOWN_LIST_MARGIN);
        case MarkdownBlockKind::Table:
            return css_pixels(preview, MARKDOWN_LIST_MARGIN);
        case MarkdownBlockKind::CodeBlock:
            return css_pixels(preview, MARKDOWN_CODE_MARGIN);
        case MarkdownBlockKind::ThematicBreak:
            return css_pixels(preview, MARKDOWN_RULE_MARGIN);
        default:
            return 0;
    }
}

// A block's margin above, collapsed with the margins of the first blocks inside it, which pass through containers with
// nothing above their first child. An alert's title is something.
static float collapsed_margin_above(const MarkdownPreview &preview, uint32_t index)
{
    const std::vector<MarkdownBlock> &blocks = preview.data.blocks;
    float margin = margin_above(preview, index);
    while (!is_leaf(blocks[index].kind) && blocks[index].last_child != NO_MARKDOWN_BLOCK && blocks[index].alert == MarkdownAlert::None) {
        index += 1;
        margin = qMax(margin, margin_above(preview, index));
    }
    return margin;
}

// How far a container's children are indented from its left, and how much it gives up on its right.
static void find_container_insets(const MarkdownPreview &preview, const MarkdownBlock &container, float &left, float &right, float &top)
{
    left = right = top = 0;
    switch (container.kind) {
        case MarkdownBlockKind::BlockQuote:
            left = css_pixels(preview, MARKDOWN_QUOTE_LEFT);
            right = css_pixels(preview, MARKDOWN_QUOTE_RIGHT);
            if (container.alert != MarkdownAlert::None)
                top = body_line_height(preview) + em(preview, 0.5f);
            break;
        case MarkdownBlockKind::List:
            left = css_pixels(preview, MARKDOWN_LIST_INDENT);
            break;
        default:
            break;
    }
}

// Moves the placing's <details> nesting past an HTML block's tags: a closed <details> hides what follows it until its
// </details>.
static void place_details_tags(MarkdownPreview &preview, uint32_t index)
{
    const MarkdownBlock &block = preview.data.blocks[index];
    const char16_t *units = preview.document->text.units.data();
    for (uint32_t at = block.source_start; at < block.source_end; ++at) {
        bool is_closing;
        if (units[at] != u'<' || !is_details_tag(units, at, block.source_end, is_closing))
            continue;
        if (is_closing) {
            if (preview.placing_hidden_depth == preview.placing_details_depth)
                preview.placing_hidden_depth = 0;
            preview.placing_details_depth -= preview.placing_details_depth > 0 ? 1 : 0;
        } else {
            preview.placing_details_depth += 1;
            bool is_open;
            find_details_opening(preview, index, is_open);
            if (preview.placing_hidden_depth == 0 && !is_open)
                preview.placing_hidden_depth = preview.placing_details_depth;
        }
    }
}

// Closes the container on top of the stack, as tall as its children, or a line when it has none, or nothing when it's
// hidden.
static void close_placing(MarkdownPreview &preview, std::vector<MarkdownPlacing> &stack)
{
    MarkdownPlacing closed = stack.back();
    stack.pop_back();
    MarkdownPlace &closed_place = preview.places[closed.block];
    if (closed_place.is_hidden)
        return;
    closed_place.bottom = closed.has_child ? closed.next_top : closed_place.top + body_line_height(preview);
    MarkdownPlacing &holder = stack.back();
    holder.next_top = closed_place.bottom;
    holder.has_child = true;
    holder.margin_below = qMax(margin_below(preview, closed.block), closed.margin_below);
}

// Places the blocks from first in the drawn order to end, under an open container on stack. Containers close when a
// block that isn't theirs comes.
static float place_run(MarkdownPreview &preview, std::vector<MarkdownPlacing> &stack, size_t first, size_t end)
{
    MarkdownData &data = preview.data;
    for (size_t order = first; order < end; ++order) {
        uint32_t index = preview.drawn_order[order];
        const MarkdownBlock &block = data.blocks[index];
        MarkdownPlace &place = preview.places[index];

        while (stack.size() > 1 && stack.back().block != block.parent)
            close_placing(preview, stack);

        MarkdownPlacing &holder = stack.back();
        const MarkdownBlock &container = data.blocks[holder.block];
        const MarkdownPlace &container_place = preview.places[holder.block];
        float inset_left, inset_right, inset_top;
        find_container_insets(preview, container, inset_left, inset_right, inset_top);
        place.left = container_place.left + inset_left;
        place.width = qMax(1.0f, container_place.width - inset_left - inset_right);

        // Front matter, HTML that shows nothing (a comment, a </details>) and what a closed <details> holds take no
        // room and add no margin. A hidden container's children are hidden too.
        place.is_hidden = preview.placing_hidden_depth != 0;
        bool is_empty_html = block.kind == MarkdownBlockKind::HtmlBlock && place.is_measured && place.height == 0;
        if (block.kind == MarkdownBlockKind::HtmlBlock)
            place_details_tags(preview, index);
        if (place.is_hidden || is_empty_html || block.kind == MarkdownBlockKind::FrontMatter) {
            place.top = place.bottom = holder.next_top;
            if (!is_leaf(block.kind))
                stack.push_back({index, place.top, false, 0});
            continue;
        }

        // The gap above: the larger of the margins meeting there. A container's first child's margin passes out
        // through the container, but the document's padding stops it.
        float gap = inset_top;
        if (holder.has_child)
            gap = qMax(holder.margin_below, collapsed_margin_above(preview, index));
        else if (holder.block == 0)
            gap = collapsed_margin_above(preview, index);
        place.top = holder.next_top + gap;

        if (is_leaf(block.kind)) {
            place.bottom = place.top + place.height;
            holder.next_top = place.bottom;
            holder.has_child = true;
            holder.margin_below = margin_below(preview, index);
        } else {
            stack.push_back({index, place.top, false, 0});
        }
    }

    while (stack.size() > 1)
        close_placing(preview, stack);
    return stack.back().next_top;
}

// Places every block: the document's flow, then the footnotes, each like an item of one ordered list, below a rule.
static void place_blocks(MarkdownPreview &preview)
{
    MarkdownData &data = preview.data;
    preview.needs_placing = false;
    if (data.blocks.empty())
        return;

    float width = markdown_text_width(preview);
    float top_padding = css_pixels(preview, MARKDOWN_TOP_PADDING);
    MarkdownPlace &document = preview.places[0];
    document.top = top_padding;
    document.left = css_pixels(preview, MARKDOWN_SIDE_PADDING);
    document.width = width;

    // Items count their siblings before them.
    for (size_t order = 0; order < preview.drawn_order.size(); ++order) {
        uint32_t index = preview.drawn_order[order];
        const MarkdownBlock &block = data.blocks[index];
        if (block.kind == MarkdownBlockKind::ListItem) {
            const MarkdownBlock &list = data.blocks[block.parent];
            uint32_t number = list.list.is_ordered ? list.list.start_number : 0;
            for (uint32_t sibling = block.parent + 1; sibling != index; sibling = data.blocks[sibling].next_sibling)
                number += 1;
            preview.places[index].number = number;
        }
    }

    // The flow ends where the first footnote definition starts in the drawn order.
    std::vector<MarkdownPlacing> &stack = preview.placing_stack;
    stack.clear();
    preview.placing_details_depth = 0;
    preview.placing_hidden_depth = 0;
    stack.push_back({0, top_padding, false, 0});
    size_t flow_end = preview.drawn_order.size();
    for (size_t order = 0; order < preview.drawn_order.size(); ++order) {
        if (data.blocks[preview.drawn_order[order]].kind == MarkdownBlockKind::FootnoteDefinition) {
            flow_end = order;
            break;
        }
    }
    preview.flow_end = flow_end;
    float bottom = place_run(preview, stack, 1, flow_end);

    // The footnotes, below a rule with a heading's margin above and below it.
    if (flow_end < preview.drawn_order.size()) {
        stack.back().next_top = bottom + css_pixels(preview, MARKDOWN_HEADING_MARGIN) * 2;
        stack.back().has_child = false;
        size_t order = flow_end;
        while (order < preview.drawn_order.size()) {
            uint32_t definition = preview.drawn_order[order];
            size_t end = order + 1;
            while (end < preview.drawn_order.size() && data.blocks[preview.drawn_order[end]].kind != MarkdownBlockKind::FootnoteDefinition)
                end += 1;

            // A definition is placed as the document's child, whatever held it.
            MarkdownPlace &place = preview.places[definition];
            place.left = document.left + css_pixels(preview, MARKDOWN_LIST_INDENT);
            place.width = qMax(1.0f, width - css_pixels(preview, MARKDOWN_LIST_INDENT));
            place.top = stack.back().next_top + (stack.back().has_child ? stack.back().margin_below : 0);
            place.number = data.blocks[definition].footnote.number;
            stack.push_back({definition, place.top, false, 0});
            bottom = place_run(preview, stack, order + 1, end);
            place.bottom = qMax(place.top + body_line_height(preview), bottom);
            stack.back().next_top = place.bottom;
            stack.back().has_child = true;
            order = end;
        }
        bottom = stack.back().next_top;
    }

    // The last block's margin is below the document's end.
    document.bottom = bottom;
    preview.content_height = bottom + stack.back().margin_below;
    bool was_placing = preview.is_placing_view;
    preview.is_placing_view = true;
    QScrollBar *bar = preview.verticalScrollBar();
    bar->setPageStep(preview.viewport()->height());
    bar->setRange(0, qMax(0, int(std::ceil(preview.content_height)) - preview.viewport()->height()));
    preview.is_placing_view = was_placing;
}

// The drawn order: the document's blocks in order, without footnote definitions referred to, which follow by number
// with their blocks. A definition nothing refers to isn't drawn.
static void make_drawn_order(MarkdownPreview &preview)
{
    MarkdownData &data = preview.data;
    preview.drawn_order.clear();
    preview.footnotes.assign(data.footnote_count, NO_MARKDOWN_BLOCK);
    uint32_t index = 0;
    while (index < data.blocks.size()) {
        const MarkdownBlock &block = data.blocks[index];
        if (block.kind != MarkdownBlockKind::FootnoteDefinition) {
            preview.drawn_order.push_back(index);
            index += 1;
            continue;
        }

        // The definition and its descendants, which come right after it.
        if (block.footnote.number > 0 && block.footnote.number <= data.footnote_count && preview.footnotes[block.footnote.number - 1] == NO_MARKDOWN_BLOCK)
            preview.footnotes[block.footnote.number - 1] = index;
        uint32_t end = index + 1;
        while (end < data.blocks.size()) {
            uint32_t ancestor = data.blocks[end].parent;
            while (ancestor != NO_MARKDOWN_BLOCK && ancestor != index)
                ancestor = data.blocks[ancestor].parent;
            if (ancestor != index)
                break;
            end += 1;
        }
        index = end;
    }
    for (uint32_t definition : preview.footnotes) {
        if (definition == NO_MARKDOWN_BLOCK)
            continue;
        preview.drawn_order.push_back(definition);
        for (uint32_t each = definition + 1; each < data.blocks.size(); ++each) {
            uint32_t ancestor = data.blocks[each].parent;
            while (ancestor != NO_MARKDOWN_BLOCK && ancestor != definition)
                ancestor = data.blocks[ancestor].parent;
            if (ancestor != definition)
                break;
            preview.drawn_order.push_back(each);
        }
    }
}

// The selection, the hover and the copy button's check mark name blocks and parts by index, which change when the
// document is read again or edited.
static void forget_markdown_places(MarkdownPreview &preview)
{
    preview.selection_anchor = preview.selection_end = {};
    preview.unit_start = preview.unit_end = {};
    preview.is_selecting = false;
    preview.hovered_block = NO_MARKDOWN_BLOCK;
    preview.hover = {};
    preview.hover.link_part = UINT64_MAX;
    preview.copied_code_block = NO_MARKDOWN_BLOCK;
}

// Reads the document's blocks again, every leaf's height estimated until it's measured.
static void read_markdown_document(MarkdownPreview &preview)
{
    MarkdownData &data = preview.data;
    forget_markdown_places(preview);
    if (!preview.document) {
        data.blocks.clear();
        preview.places.clear();
        preview.drawn_order.clear();
        preview.viewport()->update();
        return;
    }

    const std::vector<char16_t> &units = preview.document->text.units;
    parse_markdown_blocks(data, units.data(), uint32_t(units.size()), true);
    make_drawn_order(preview);
    preview.places.assign(data.blocks.size(), MarkdownPlace{});
    float width = markdown_text_width(preview);
    for (uint32_t index = 0; index < data.blocks.size(); ++index) {
        if (is_leaf(data.blocks[index].kind))
            preview.places[index].height = estimate_leaf_height(preview, index, width);
    }
    preview.needs_placing = true;
    preview.measure_timer.start(0, &preview);
    preview.viewport()->update();
}

// Shows a document, or nothing, from its top. The document shown lists the preview, so its edits come here.
static void show_markdown_document(MarkdownPreview &preview, TextDocument *document)
{
    if (preview.document) {
        std::vector<MarkdownPreview *> &previews = preview.document->previews;
        for (size_t index = 0; index < previews.size(); ++index) {
            if (previews[index] == &preview) {
                previews.erase(previews.begin() + ptrdiff_t(index));
                break;
            }
        }
    }
    if (document)
        document->previews.push_back(&preview);

    preview.document = document;
    preview.caret_line = NO_POSITION;
    preview.is_placing_view = true;
    preview.verticalScrollBar()->setValue(0);
    preview.is_placing_view = false;
    read_markdown_document(preview);
}

MarkdownPreview::~MarkdownPreview()
{
    show_markdown_document(*this, nullptr);
    for (size_t index = 0; index < markdown_previews.size(); ++index) {
        if (markdown_previews[index] == this) {
            markdown_previews.erase(markdown_previews.begin() + ptrdiff_t(index));
            break;
        }
    }
}

// The index in the drawn order of the last block starting at or above y.
static size_t find_drawn_block_at(const MarkdownPreview &preview, float y)
{
    size_t low = 0, high = preview.drawn_order.size();
    while (high - low > 1) {
        size_t middle = (low + high) / 2;
        if (preview.places[preview.drawn_order[middle]].top <= y)
            low = middle;
        else
            high = middle;
    }
    return low;
}

// A leaf's containers, from its parent up, four bits a kind. They set its width, so a leaf in other containers is
// measured again.
static uint64_t container_kinds(const std::vector<MarkdownBlock> &blocks, uint32_t index)
{
    uint64_t kinds = 0;
    for (uint32_t each = blocks[index].parent; each != NO_MARKDOWN_BLOCK; each = blocks[each].parent)
        kinds = (kinds << 4) | uint64_t(blocks[each].kind);
    return kinds;
}

// The next leaf at or after index, or the count when there's none.
static uint32_t next_leaf(const std::vector<MarkdownBlock> &blocks, uint32_t index)
{
    while (index < blocks.size() && !is_leaf(blocks[index].kind))
        index += 1;
    return index;
}

// The last leaf before index, or NO_MARKDOWN_BLOCK.
static uint32_t previous_leaf(const std::vector<MarkdownBlock> &blocks, uint32_t index)
{
    while (index > 0) {
        index -= 1;
        if (is_leaf(blocks[index].kind))
            return index;
    }
    return NO_MARKDOWN_BLOCK;
}

// The index in the drawn order of the last block of the flow starting at or before a source offset.
static size_t find_drawn_block_at_source(const MarkdownPreview &preview, uint32_t offset)
{
    size_t low = 0, high = preview.flow_end;
    while (high - low > 1) {
        size_t middle = (low + high) / 2;
        if (preview.data.blocks[preview.drawn_order[middle]].source_start <= offset)
            low = middle;
        else
            high = middle;
    }
    return low;
}

// An edit to the document shown. Its blocks are read again, and every leaf the edit didn't touch keeps the height it
// was measured at: leaves match from the front while they end before the edit, and from the back while they start
// after it, shifted by the edit, with the same kind and containers. Only the new leaves are measured. The block at the
// top of the view stays where it was on screen, and only what changed is drawn again.
static void update_markdown_preview(MarkdownPreview &preview, TextChange change)
{
    MarkdownData &data = preview.data;
    if (data.blocks.empty()) {
        read_markdown_document(preview);
        return;
    }

    forget_markdown_places(preview);

    // Where the view is, as a place in the source: the start of the block at its top, moved by the edit, and how far
    // into that block the view is.
    float scroll = float(preview.verticalScrollBar()->value());
    size_t top_order = find_drawn_block_at(preview, scroll);
    uint32_t top_block = preview.drawn_order[top_order];
    float top_offset = scroll - preview.places[top_block].top;
    uint32_t edit_end = change.start + change.old_length;
    uint32_t anchor = data.blocks[top_block].source_start;
    if (anchor >= edit_end)
        anchor = anchor - change.old_length + change.new_length;
    else if (anchor > change.start)
        anchor = change.start;
    bool is_anchored = top_order < preview.flow_end;

    // The part of the document the edit changed is read again, or the whole document when that part can't be read on
    // its own. The old blocks and their places are kept to match against. A link definition or footnote coming or
    // going can change any leaf's text, so then nothing matches.
    size_t old_definitions = data.link_definitions.size();
    uint32_t old_footnotes = data.footnote_count;
    preview.old_blocks.assign(data.blocks.begin(), data.blocks.end());
    std::swap(preview.old_places, preview.places);
    const std::vector<char16_t> &units = preview.document->text.units;
    if (!reparse_markdown_blocks(data, preview.edited_part, units.data(), uint32_t(units.size()), change.start, change.old_length, change.new_length))
        parse_markdown_blocks(data, units.data(), uint32_t(units.size()), true);
    make_drawn_order(preview);
    preview.places.assign(data.blocks.size(), MarkdownPlace{});
    const std::vector<MarkdownBlock> &old_blocks = preview.old_blocks, &new_blocks = data.blocks;
    const std::vector<MarkdownPlace> &old_places = preview.old_places;
    bool can_match = data.link_definitions.size() == old_definitions && data.footnote_count == old_footnotes;

    // From the front: the same range, ending before the edit.
    uint32_t old_front = next_leaf(old_blocks, 0), new_front = next_leaf(new_blocks, 0);
    uint32_t last_front = NO_MARKDOWN_BLOCK;    // the last new leaf matched from the front
    while (can_match && old_front < old_blocks.size() && new_front < new_blocks.size()) {
        const MarkdownBlock &before = old_blocks[old_front], &after = new_blocks[new_front];
        if (before.source_end > change.start || before.kind != after.kind || before.heading_level != after.heading_level ||
            before.source_start != after.source_start || before.source_end != after.source_end ||
            container_kinds(old_blocks, old_front) != container_kinds(new_blocks, new_front))
            break;
        preview.places[new_front].height = old_places[old_front].height;
        preview.places[new_front].is_measured = old_places[old_front].is_measured;
        preview.places[new_front].is_details_toggled = old_places[old_front].is_details_toggled;
        last_front = new_front;
        old_front = next_leaf(old_blocks, old_front + 1);
        new_front = next_leaf(new_blocks, new_front + 1);
    }

    // From the back: starting after the edit, shifted by it, and not reaching the leaves matched from the front.
    uint32_t old_back = previous_leaf(old_blocks, uint32_t(old_blocks.size()));
    uint32_t new_back = previous_leaf(new_blocks, uint32_t(new_blocks.size()));
    uint32_t first_back = NO_MARKDOWN_BLOCK;    // the first new leaf matched from the back
    uint32_t first_back_old = NO_MARKDOWN_BLOCK;
    while (can_match && old_back != NO_MARKDOWN_BLOCK && new_back != NO_MARKDOWN_BLOCK && old_back >= old_front && new_back >= new_front) {
        const MarkdownBlock &before = old_blocks[old_back], &after = new_blocks[new_back];
        if (before.source_start < edit_end || before.kind != after.kind || before.heading_level != after.heading_level ||
            after.source_start != before.source_start - change.old_length + change.new_length ||
            after.source_end != before.source_end - change.old_length + change.new_length ||
            container_kinds(old_blocks, old_back) != container_kinds(new_blocks, new_back))
            break;
        preview.places[new_back].height = old_places[old_back].height;
        preview.places[new_back].is_measured = old_places[old_back].is_measured;
        preview.places[new_back].is_details_toggled = old_places[old_back].is_details_toggled;
        first_back = new_back;
        first_back_old = old_back;
        old_back = previous_leaf(old_blocks, old_back);
        new_back = previous_leaf(new_blocks, new_back);
    }

    // The leaves between are new: estimated, placed, then measured at once when there are few, and placed again.
    uint32_t middle_end = first_back == NO_MARKDOWN_BLOCK ? uint32_t(new_blocks.size()) : first_back;
    float width = markdown_text_width(preview);
    uint32_t new_leaf_count = 0;
    for (uint32_t index = new_front; index < middle_end; ++index) {
        if (is_leaf(new_blocks[index].kind)) {
            preview.places[index].height = estimate_leaf_height(preview, index, width);
            new_leaf_count += 1;
        }
    }
    if (!can_match) {
        for (uint32_t index = 0; index < new_blocks.size(); ++index) {
            if (is_leaf(new_blocks[index].kind))
                preview.places[index].height = estimate_leaf_height(preview, index, width);
        }
    }
    bool was_placing = preview.is_placing_view;
    preview.is_placing_view = true;
    place_blocks(preview);
    bool is_measured = can_match && new_leaf_count <= 16;
    if (is_measured) {
        bool is_changed = false;
        for (uint32_t index = new_front; index < middle_end; ++index) {
            // A leaf that isn't drawn, as in a footnote nothing refers to, has no width.
            MarkdownPlace &place = preview.places[index];
            if (!is_leaf(new_blocks[index].kind) || place.width == 0)
                continue;
            float height = lay_out_leaf(preview, index, place.width, nullptr, QPointF(), 0, 0);
            is_changed = is_changed || height != place.height;
            place.height = height;
            place.is_measured = true;
        }
        if (is_changed)
            place_blocks(preview);
    }
    preview.measure_timer.start(0, &preview);

    // The view keeps the block at its top where it was.
    if (is_anchored) {
        uint32_t anchor_block = preview.drawn_order[find_drawn_block_at_source(preview, anchor)];
        preview.verticalScrollBar()->setValue(int(std::round(preview.places[anchor_block].top + top_offset)));
    }
    preview.is_placing_view = was_placing;

    // What to draw again: everything when anything above the edit moved, or the new leaves weren't measured. If not,
    // from the last unchanged leaf above the edit to the first one below it, or to the bottom when that one moved.
    float new_scroll = float(preview.verticalScrollBar()->value());
    bool is_moved_above = !is_measured || new_scroll != scroll;
    uint32_t old_index = next_leaf(old_blocks, 0), new_index = next_leaf(new_blocks, 0);
    while (!is_moved_above && last_front != NO_MARKDOWN_BLOCK && new_index <= last_front) {
        is_moved_above = old_places[old_index].top != preview.places[new_index].top;
        old_index = next_leaf(old_blocks, old_index + 1);
        new_index = next_leaf(new_blocks, new_index + 1);
    }
    if (is_moved_above) {
        preview.viewport()->update();
        return;
    }
    float dirty_top = last_front == NO_MARKDOWN_BLOCK ? 0 : preview.places[last_front].bottom;
    float dirty_bottom = new_scroll + float(preview.viewport()->height());
    if (first_back != NO_MARKDOWN_BLOCK && preview.places[first_back].top == old_places[first_back_old].top)
        dirty_bottom = qMin(dirty_bottom, preview.places[first_back].top);
    int top = int(std::floor(dirty_top - new_scroll)), bottom = int(std::ceil(dirty_bottom - new_scroll));
    if (bottom > top)
        preview.viewport()->update(QRect(0, top, preview.viewport()->width(), bottom - top));
}

//
// The editor beside the preview: scrolling to the same text, and the caret's line.
//

// The index in the drawn order of the block of the flow holding a source line: the last to start at or before it,
// which is the deepest when a container and its first child start on the same line.
static size_t find_drawn_block_at_line(const MarkdownPreview &preview, uint32_t line)
{
    size_t low = 0, high = preview.flow_end;
    while (high - low > 1) {
        size_t middle = (low + high) / 2;
        if (preview.data.blocks[preview.drawn_order[middle]].first_line <= line)
            low = middle;
        else
            high = middle;
    }
    return low;
}

// The y in the preview where a source line is: as far down its block as the line is through the block's lines, or
// the block's bottom for a line after it.
static float markdown_y_for_line(const MarkdownPreview &preview, uint32_t line)
{
    if (preview.flow_end == 0)
        return 0;
    uint32_t index = preview.drawn_order[find_drawn_block_at_line(preview, line)];
    const MarkdownBlock &block = preview.data.blocks[index];
    const MarkdownPlace &place = preview.places[index];
    if (line > block.last_line)
        return place.bottom;
    float fraction = float(line - block.first_line) / float(block.last_line - block.first_line + 1);
    return place.top + fraction * (place.bottom - place.top);
}

// The source line at a y in the preview: the other way.
static uint32_t markdown_line_at_y(const MarkdownPreview &preview, float y)
{
    if (preview.flow_end == 0)
        return 0;
    size_t order = qMin(find_drawn_block_at(preview, y), preview.flow_end - 1);
    const MarkdownBlock &block = preview.data.blocks[preview.drawn_order[order]];
    const MarkdownPlace &place = preview.places[preview.drawn_order[order]];
    if (y >= place.bottom)
        return block.last_line + 1;
    float height = place.bottom - place.top;
    uint32_t lines = block.last_line - block.first_line + 1;
    uint32_t line = height > 0 ? block.first_line + uint32_t(qMax(0.0f, y - place.top) / height * float(lines)) : block.first_line;
    return qMin(line, block.last_line);
}

// Whether VS Code marks a block with a bar when it holds the caret's line or the mouse: paragraphs but a tight list's
// text, headings, code, tables, thematic breaks, quotes and list items. Not lists, HTML, or the document.
static bool is_line_element(const MarkdownPreview &preview, uint32_t index)
{
    const std::vector<MarkdownBlock> &blocks = preview.data.blocks;
    const MarkdownBlock &block = blocks[index];
    switch (block.kind) {
        case MarkdownBlockKind::Paragraph: {
            const MarkdownBlock &parent = blocks[block.parent];
            return parent.kind != MarkdownBlockKind::ListItem || !blocks[parent.parent].list.is_tight;
        }
        case MarkdownBlockKind::Heading:
        case MarkdownBlockKind::CodeBlock:
        case MarkdownBlockKind::Table:
        case MarkdownBlockKind::ThematicBreak:
        case MarkdownBlockKind::BlockQuote:
        case MarkdownBlockKind::ListItem:
            return true;
        default:
            return false;
    }
}

// A block's bar in the viewport: 3 pixels wide, 12 left of the block, 30 of a list item, and as tall as it. A code
// block's is beside its lines, inside its padding.
static QRect line_bar_rect(const MarkdownPreview &preview, uint32_t index)
{
    if (index == NO_MARKDOWN_BLOCK)
        return QRect();
    const MarkdownPlace &place = preview.places[index];
    MarkdownBlockKind kind = preview.data.blocks[index].kind;
    float scroll = float(preview.verticalScrollBar()->value());
    float left = place.left - css_pixels(preview, kind == MarkdownBlockKind::ListItem ? MARKDOWN_ITEM_LINE_BAR_OFFSET : MARKDOWN_LINE_BAR_OFFSET);
    float top = place.top - scroll, bottom = place.bottom - scroll;
    if (kind == MarkdownBlockKind::CodeBlock) {
        float padding = css_pixels(preview, MARKDOWN_CODE_PADDING);
        left += padding;
        top += padding;
        bottom -= padding;
    }
    int width = qMax(1, int(std::round(css_pixels(preview, MARKDOWN_LINE_BAR_WIDTH))));
    return QRect(int(std::round(left)), int(std::floor(top)), width, int(std::ceil(bottom) - std::floor(top)));
}

// The block VS Code marks for the editor caret's line: the first marked block starting on the line, or when none does,
// the last one starting above it. NO_MARKDOWN_BLOCK when there's none.
static uint32_t find_caret_block(const MarkdownPreview &preview)
{
    uint32_t line = preview.caret_line;
    if (line == NO_POSITION || preview.flow_end == 0)
        return NO_MARKDOWN_BLOCK;
    size_t last = find_drawn_block_at_line(preview, line);
    size_t first = last;
    while (first > 0 && preview.data.blocks[preview.drawn_order[first - 1]].first_line == line)
        first -= 1;

    for (size_t order = first; order <= last && preview.data.blocks[preview.drawn_order[order]].first_line == line; ++order) {
        if (is_line_element(preview, preview.drawn_order[order]))
            return preview.drawn_order[order];
    }
    for (size_t order = last + 1; order > 0; --order) {
        uint32_t index = preview.drawn_order[order - 1];
        if (preview.data.blocks[index].first_line < line && is_line_element(preview, index))
            return index;
    }
    return NO_MARKDOWN_BLOCK;
}

// Marks the editor caret's line, drawing again only where the bar was and where it goes.
static void set_markdown_caret_line(MarkdownPreview &preview, uint32_t line)
{
    if (line == preview.caret_line)
        return;
    QRect before = line_bar_rect(preview, find_caret_block(preview));
    preview.caret_line = line;
    QRect after = line_bar_rect(preview, find_caret_block(preview));
    if (before != after) {
        preview.viewport()->update(before);
        preview.viewport()->update(after);
    }
}

// Measures the leaves in view that aren't, then places the blocks again, keeping the first block in view where it was
// on screen. Says whether any height changed.
static bool measure_leaves(MarkdownPreview &preview, size_t first, size_t end, uint32_t time_limit)
{
    MarkdownData &data = preview.data;
    QElapsedTimer clock;
    clock.start();
    bool is_changed = false;
    for (size_t order = first; order < end; ++order) {
        uint32_t index = preview.drawn_order[order];
        MarkdownPlace &place = preview.places[index];
        if (!is_leaf(data.blocks[index].kind) || place.is_measured || place.is_hidden)
            continue;
        float height = lay_out_leaf(preview, index, place.width, nullptr, QPointF(), 0, 0);
        is_changed = is_changed || height != place.height;
        place.height = height;
        place.is_measured = true;
        if (time_limit && uint32_t(clock.elapsed()) >= time_limit)
            break;
    }
    return is_changed;
}

// Places the blocks again, keeping the block at the top of the view where it was on screen, so heights changing above
// it don't move what's being read.
static void place_blocks_keeping_view(MarkdownPreview &preview)
{
    float scroll = float(preview.verticalScrollBar()->value());
    uint32_t anchor = preview.drawn_order.empty() ? 0 : preview.drawn_order[find_drawn_block_at(preview, scroll)];
    float offset = scroll - preview.places[anchor].top;
    bool was_placing = preview.is_placing_view;
    preview.is_placing_view = true;
    place_blocks(preview);
    if (scroll > 0)
        preview.verticalScrollBar()->setValue(int(std::round(preview.places[anchor].top + offset)));
    preview.is_placing_view = was_placing;
}

// With the mouse's handling, below.
static MarkdownHit find_text_hit_at(MarkdownPreview &preview, QPointF point);
static void update_markdown_hover(MarkdownPreview &preview);
static void extend_markdown_selection(MarkdownPreview &preview, const MarkdownHit &hit);

void MarkdownPreview::timerEvent(QTimerEvent *event)
{
    // A copy's flash fades over a few frames.
    if (event->timerId() == flash_timer.timerId()) {
        if (flash_clock.elapsed() >= FLASH_MILLISECONDS)
            flash_timer.stop();
        viewport()->update();
        return;
    }

    // A copy button's check mark goes after a while.
    if (event->timerId() == copied_timer.timerId()) {
        copied_timer.stop();
        copied_code_block = NO_MARKDOWN_BLOCK;
        viewport()->update();
        return;
    }

    // A drag above or below the view scrolls by how far past the edge the mouse is, and the selection follows.
    if (event->timerId() == drag_scroll_timer.timerId()) {
        float height = float(viewport()->height());
        float past = mouse_point.y() < 0 ? float(mouse_point.y()) : float(mouse_point.y()) >= height ? float(mouse_point.y()) - height + 1 : 0;
        if (!is_selecting || past == 0 || !document || drawn_order.empty()) {
            drag_scroll_timer.stop();
            return;
        }
        verticalScrollBar()->setValue(verticalScrollBar()->value() + int(past));
        extend_markdown_selection(*this, find_text_hit_at(*this, mouse_point));
        return;
    }

    if (event->timerId() != measure_timer.timerId()) {
        QAbstractScrollArea::timerEvent(event);
        return;
    }

    // A few milliseconds of measuring at a time, from the top, until every leaf is.
    if (!document || needs_placing) {
        if (needs_placing)
            place_blocks(*this);
        return;
    }
    size_t end = drawn_order.size();
    bool is_changed = measure_leaves(*this, 0, end, MARKDOWN_MEASURE_MILLISECONDS);
    bool is_done = true;
    for (size_t order = 0; order < end && is_done; ++order) {
        uint32_t index = drawn_order[order];
        is_done = !is_leaf(data.blocks[index].kind) || places[index].is_measured;
    }
    if (is_changed) {
        place_blocks_keeping_view(*this);
        viewport()->update();
    }
    if (is_done)
        measure_timer.stop();
}

void MarkdownPreview::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    float width = markdown_text_width(*this);
    if (width != measured_width) {
        measured_width = width;
        for (MarkdownPlace &place : places)
            place.is_measured = false;
        if (document)
            measure_timer.start(0, this);
    }
    needs_placing = true;
}

// Measures the leaves in view that aren't, and places the blocks again when that changed a height, keeping the block at
// the top of the view where it was. A few rounds, since placing can bring other leaves into view. Says whether any
// block moved.
static bool measure_view(MarkdownPreview &preview)
{
    if (preview.drawn_order.empty())
        return false;
    bool was_placing = preview.is_placing_view;
    preview.is_placing_view = true;
    bool is_moved = false;
    float view_height = float(preview.viewport()->height());
    for (int round = 0; round < 4; ++round) {
        float scroll = float(preview.verticalScrollBar()->value());
        size_t first = find_drawn_block_at(preview, scroll);
        size_t end = find_drawn_block_at(preview, scroll + view_height) + 1;
        if (!measure_leaves(preview, first, end, 0))
            break;
        place_blocks_keeping_view(preview);
        is_moved = true;
    }
    preview.is_placing_view = was_placing;
    return is_moved;
}

// The pixels already drawn move, and only the strip that comes into view is drawn. When measuring what comes into view
// moved any block, everything is drawn again.
void MarkdownPreview::scrollContentsBy(int, int dy)
{
    if (is_placing_view || needs_placing || measure_view(*this)) {
        viewport()->update();
    } else {
        viewport()->scroll(0, dy);
        size_t kept = 0;
        for (MarkdownDrawnImage drawn : drawn_images) {
            drawn.rect.translate(0, dy);
            if (drawn.rect.intersects(viewport()->rect()))
                drawn_images[kept++] = drawn;
        }
        drawn_images.resize(kept);
    }

    // What's under the mouse moved.
    if (is_mouse_over && !is_selecting)
        update_markdown_hover(*this);
}

//
// Drawing.
//

// An alert's icon, drawn from lines in a square of side size at x, y, as GitHub's look: an i in a circle for a note, a
// light bulb for a tip, and an exclamation mark in a speech bubble, a triangle or an octagon for the others.
static void draw_alert_icon(QPainter &painter, MarkdownAlert alert, float x, float y, float size, const QColor &color)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(x, y);
    painter.scale(size / 16, size / 16);
    painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    // The outline, in a 16 by 16 square.
    switch (alert) {
        case MarkdownAlert::Note:
            painter.drawEllipse(QPointF(8, 8), 6.5, 6.5);
            break;
        case MarkdownAlert::Tip: {
            painter.drawArc(QRectF(3.5, 1.5, 9, 9), -40 * 16, 260 * 16);
            QLineF lines[4] = {{4.55, 8.9, 5.75, 11.25}, {11.45, 8.9, 10.25, 11.25}, {5.75, 11.25, 10.25, 11.25}, {6.25, 13.75, 9.75, 13.75}};
            painter.drawLines(lines, 4);
            break;
        }
        case MarkdownAlert::Important: {
            QPointF bubble[7] = {{1.75, 1.75}, {14.25, 1.75}, {14.25, 11.25}, {7.5, 11.25}, {4.5, 14.25}, {4.5, 11.25}, {1.75, 11.25}};
            painter.drawPolygon(bubble, 7);
            break;
        }
        case MarkdownAlert::Warning: {
            QPointF triangle[3] = {{8, 1.5}, {14.75, 14}, {1.25, 14}};
            painter.drawPolygon(triangle, 3);
            break;
        }
        case MarkdownAlert::Caution: {
            QPointF octagon[8] = {{5.25, 1.5}, {10.75, 1.5}, {14.5, 5.25}, {14.5, 10.75}, {10.75, 14.5}, {5.25, 14.5}, {1.5, 10.75}, {1.5, 5.25}};
            painter.drawPolygon(octagon, 8);
            break;
        }
        default:
            break;
    }

    // The stroke and dot inside: an i for a note, an exclamation mark for the rest but the tip.
    struct AlertMark {
        float line_top, line_bottom, dot;
    };
    static const AlertMark MARKS[5] = {{7.25, 11.25, 4.75}, {0, 0, 0}, {4.25, 7, 9.0}, {5.75, 9, 11.5}, {4.75, 8.25, 10.75}};
    const AlertMark &mark = MARKS[int(alert) - 1];
    if (mark.dot > 0) {
        painter.drawLine(QPointF(8, mark.line_top), QPointF(8, mark.line_bottom));
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(QPointF(8, mark.dot), 0.95, 0.95);
    }
    painter.restore();
}

// A container's marks: a block quote's bar and an alert's icon and title, a list item's bullet, number or check box,
// and a footnote's number.
static void draw_container(MarkdownPreview &preview, QPainter &painter, uint32_t index, float scroll)
{
    const MarkdownBlock &block = preview.data.blocks[index];
    const MarkdownPlace &place = preview.places[index];
    float top = place.top - scroll, bottom = place.bottom - scroll;
    QFontMetricsF metrics(preview.body_font);
    float baseline = top + (body_line_height(preview) - float(metrics.ascent() + metrics.descent())) / 2 + float(metrics.ascent());

    switch (block.kind) {
        // A quote is tinted, with a bar down its left side. An alert keeps GitHub's look: a bar in its color, an icon and
        // a title.
        case MarkdownBlockKind::BlockQuote: {
            QColor bar = block.alert != MarkdownAlert::None ? alert_color(preview, block.alert) : preview.quote_bar_color;
            if (block.alert == MarkdownAlert::None) {
                painter.save();
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(Qt::NoPen);
                painter.setBrush(preview.code_background_color);
                painter.drawRoundedRect(QRectF(place.left, top, place.width, bottom - top), 2, 2);
                painter.restore();
            }
            painter.fillRect(QRectF(place.left, top, css_pixels(preview, MARKDOWN_QUOTE_BAR), bottom - top), bar);
            if (block.alert != MarkdownAlert::None) {
                float x = place.left + css_pixels(preview, MARKDOWN_QUOTE_LEFT), size = em(preview, 1.0f);
                draw_alert_icon(painter, block.alert, x, top + (body_line_height(preview) - size) / 2, size, bar);
                QFont title = preview.body_font;
                title.setWeight(QFont::DemiBold);
                painter.setFont(title);
                painter.setPen(bar);
                painter.drawText(QPointF(x + size + em(preview, 0.5f), baseline), QString::fromLatin1(MARKDOWN_ALERT_TITLES[int(block.alert) - 1]));
            }
            break;
        }

        case MarkdownBlockKind::ListItem: {
            const MarkdownBlock &list = preview.data.blocks[block.parent];
            float marker_right = place.left - em(preview, 0.4f);
            painter.setFont(preview.body_font);
            painter.setPen(preview.text_color);
            if (block.item.task) {
                // A check box, filled and ticked when done.
                float size = em(preview, 0.9f);
                QRectF box(place.left - em(preview, 1.4f), baseline - size + em(preview, 0.1f), size, size);
                painter.save();
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(QPen(block.item.task == 2 ? preview.link_color : preview.muted_color, 1.2));
                painter.setBrush(block.item.task == 2 ? preview.link_color : Qt::transparent);
                painter.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
                if (block.item.task == 2) {
                    painter.setPen(QPen(preview.paper_color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    QPointF tick[3] = {box.topLeft() + QPointF(size * 0.25, size * 0.52), box.topLeft() + QPointF(size * 0.43, size * 0.7),
                                       box.topLeft() + QPointF(size * 0.76, size * 0.32)};
                    painter.drawPolyline(tick, 3);
                }
                painter.restore();
            } else if (list.list.is_ordered) {
                QString number = QString::number(preview.places[index].number) + QChar(list.list.marker);
                painter.drawText(QPointF(marker_right - float(metrics.horizontalAdvance(number)), baseline), number);
            } else {
                // Bullets by depth: a disc, a circle, then a square.
                uint32_t depth = 0;
                for (uint32_t each = block.parent; each != NO_MARKDOWN_BLOCK; each = preview.data.blocks[each].parent)
                    depth += preview.data.blocks[each].kind == MarkdownBlockKind::List ? 1 : 0;
                static const QChar BULLETS[3] = {QChar(0x2022), QChar(0x25E6), QChar(0x25AA)};
                QString bullet(BULLETS[(depth - 1) % 3]);
                painter.drawText(QPointF(marker_right - float(metrics.horizontalAdvance(bullet)), baseline), bullet);
            }
            break;
        }

        // A footnote's number, and above the first, the rule that starts the footnotes.
        case MarkdownBlockKind::FootnoteDefinition: {
            QString number = QString::number(block.footnote.number) + QChar(u'.');
            painter.setFont(preview.body_font);
            painter.setPen(preview.muted_color);
            painter.drawText(QPointF(place.left - em(preview, 0.4f) - float(metrics.horizontalAdvance(number)), baseline), number);
            if (block.footnote.number == 1)
                painter.fillRect(QRectF(preview.places[0].left, top - css_pixels(preview, MARKDOWN_HEADING_MARGIN), preview.places[0].width, 1),
                                 preview.border_color);
            break;
        }

        default:
            break;
    }
}

void MarkdownPreview::paintEvent(QPaintEvent *event)
{
    size_t kept = 0;
    for (const MarkdownDrawnImage &drawn : drawn_images) {
        if (!drawn.rect.intersects(event->rect()))
            drawn_images[kept++] = drawn;
    }
    drawn_images.resize(kept);

    QPainter painter(viewport());
    painter.fillRect(event->rect(), paper_color);
    if (!document || data.blocks.empty() || !theme) {
        painter.setPen(muted_color);
        painter.setFont(body_font);
        painter.drawText(viewport()->rect(), Qt::AlignCenter, QStringLiteral("No Markdown file"));
        return;
    }

    // The blocks in view are measured before they're drawn. When that moves any, and only part of the view is being
    // drawn, the rest is drawn next.
    bool is_moved = needs_placing;
    if (needs_placing)
        place_blocks(*this);
    is_moved = measure_view(*this) || is_moved;
    if (is_moved && event->rect() != viewport()->rect())
        viewport()->update();

    // Only the leaves that meet the part being drawn.
    float scroll = float(verticalScrollBar()->value());
    float draw_top = float(event->rect().top()), draw_bottom = float(event->rect().bottom() + 1);
    float view_top = scroll + draw_top, view_bottom = scroll + draw_bottom;
    size_t first = find_drawn_block_at(*this, view_top);

    // The containers around the first block in view, which started above it.
    for (uint32_t each = data.blocks[drawn_order[first]].parent; each != NO_MARKDOWN_BLOCK && each != 0; each = data.blocks[each].parent)
        draw_container(*this, painter, each, scroll);

    for (size_t order = first; order < drawn_order.size(); ++order) {
        uint32_t index = drawn_order[order];
        const MarkdownPlace &place = places[index];
        if (place.top > view_bottom)
            break;
        if (place.bottom < view_top || index == 0 || place.is_hidden)
            continue;
        if (!is_leaf(data.blocks[index].kind)) {
            draw_container(*this, painter, index, scroll);
            continue;
        }
        painter.setPen(text_color);
        drawn_part = uint64_t(order) << 32;
        lay_out_leaf(*this, index, place.width, &painter, QPointF(place.left, place.top - scroll), draw_top, draw_bottom);
    }

    // VS Code's bars: brighter beside the block under the mouse and every block around it, and fainter beside the block
    // holding the caret's line.
    QColor caret_bar_color = theme->dark ? QColor(255, 255, 255, 102) : QColor(0, 0, 0, 38);
    QColor hover_bar_color = theme->dark ? QColor(255, 255, 255, 153) : QColor(0, 0, 0, 102);
    uint32_t caret_block = find_caret_block(*this);
    bool is_caret_block_hovered = false;
    for (uint32_t each = hovered_block; each != NO_MARKDOWN_BLOCK && each != 0; each = data.blocks[each].parent) {
        if (is_line_element(*this, each))
            painter.fillRect(line_bar_rect(*this, each), hover_bar_color);
        is_caret_block_hovered = is_caret_block_hovered || each == caret_block;
    }
    if (!is_caret_block_hovered)
        painter.fillRect(line_bar_rect(*this, caret_block), caret_bar_color);
}

//
// The mouse: hovering, selecting, copying, and following links.
//

// What's at a point in the viewport, in the leaf at its height or the leaf after it when it's between leaves. It runs
// the leaf's drawing code into a 1-pixel image, so it finds the text exactly where it's drawn.
static MarkdownHit find_text_hit_at(MarkdownPreview &preview, QPointF point)
{
    float scroll = float(preview.verticalScrollBar()->value());
    size_t order = find_drawn_block_at(preview, float(point.y()) + scroll);
    while (order + 1 < preview.drawn_order.size() &&
           (!is_leaf(preview.data.blocks[preview.drawn_order[order]].kind) || preview.places[preview.drawn_order[order]].is_hidden))
        order += 1;
    uint32_t index = preview.drawn_order[order];
    const MarkdownPlace &place = preview.places[index];

    QImage pixel(1, 1, QImage::Format_RGB32);
    QPainter painter(&pixel);
    preview.text_pass = MarkdownTextPass::HitTest;
    preview.hit_point = point;
    preview.hit = {};
    preview.hit.place = {uint64_t(order) << 32, 0};
    preview.hit.part_top = -INFINITY;
    preview.hit.link_part = UINT64_MAX;
    preview.drawn_part = uint64_t(order) << 32;
    lay_out_leaf(preview, index, place.width, &painter, QPointF(place.left, place.top - scroll), float(point.y()), float(point.y()));
    preview.text_pass = MarkdownTextPass::Draw;
    return preview.hit;
}

// The deepest block whose box holds a point in the viewport, or NO_MARKDOWN_BLOCK.
static uint32_t find_block_at(const MarkdownPreview &preview, QPointF point)
{
    if (preview.drawn_order.empty())
        return NO_MARKDOWN_BLOCK;
    float x = float(point.x()), y = float(point.y()) + float(preview.verticalScrollBar()->value());
    uint32_t index = preview.drawn_order[find_drawn_block_at(preview, y)];
    while (index != 0 && index != NO_MARKDOWN_BLOCK) {
        const MarkdownPlace &place = preview.places[index];
        if (x >= place.left && x < place.left + place.width && y >= place.top && y < place.bottom)
            return index;
        index = preview.data.blocks[index].parent;
    }
    return NO_MARKDOWN_BLOCK;
}

// What's under the mouse: the block VS Code marks with bars, the code block showing its copy button, and the link
// underlined. The mouse is a hand on a link or a copy button, an I-beam on text, and an arrow elsewhere.
static void update_markdown_hover(MarkdownPreview &preview)
{
    uint32_t block = NO_MARKDOWN_BLOCK;
    MarkdownHit hit = {};
    hit.link_part = UINT64_MAX;
    if (preview.is_mouse_over && preview.document && !preview.drawn_order.empty()) {
        block = find_block_at(preview, preview.mouse_point);
        hit = find_text_hit_at(preview, preview.mouse_point);
    }
    bool is_on_copy_button = block != NO_MARKDOWN_BLOCK && preview.data.blocks[block].kind == MarkdownBlockKind::CodeBlock &&
                             code_copy_button_rect(preview, block).contains(preview.mouse_point);

    bool is_changed = block != preview.hovered_block || hit.link_part != preview.hover.link_part || hit.link_start != preview.hover.link_start;
    preview.hovered_block = block;
    preview.hover = hit;
    if (is_changed)
        preview.viewport()->update();
    else if (block != NO_MARKDOWN_BLOCK && preview.data.blocks[block].kind == MarkdownBlockKind::CodeBlock)
        preview.viewport()->update(code_copy_button_rect(preview, block).toAlignedRect());

    Qt::CursorShape shape = Qt::ArrowCursor;
    if (hit.link_part != UINT64_MAX || is_on_copy_button)
        shape = Qt::PointingHandCursor;
    else if (hit.is_over_text)
        shape = Qt::IBeamCursor;
    if (preview.viewport()->cursor().shape() != shape)
        preview.viewport()->setCursor(shape);
}

// The character, word or part at a hit, by the selection's unit.
static void find_unit_at_hit(const MarkdownPreview &preview, const MarkdownHit &hit, MarkdownTextPlace &start, MarkdownTextPlace &end)
{
    start = end = hit.place;
    if (preview.selection_unit == MarkdownSelectionUnit::Word) {
        start.character = hit.word_start;
        end.character = hit.word_end;
    } else if (preview.selection_unit == MarkdownSelectionUnit::Part) {
        start.character = 0;
        end.character = hit.part_length;
    }
}

// Selects from the first unit the selection started with to the one at a hit, the first staying selected whichever
// way the mouse goes.
static void extend_markdown_selection(MarkdownPreview &preview, const MarkdownHit &hit)
{
    MarkdownTextPlace start, end;
    find_unit_at_hit(preview, hit, start, end);
    if (is_text_place_before(start, preview.unit_start)) {
        preview.selection_anchor = preview.unit_end;
        preview.selection_end = start;
    } else {
        preview.selection_anchor = preview.unit_start;
        preview.selection_end = end;
    }
    preview.viewport()->update();
}

// The left button going down, once, twice or three times, selects the character, word or part at a point and starts a
// drag. With Shift, the selection keeps its anchor and ends there. Returns the hit.
static MarkdownHit start_markdown_selection(MarkdownPreview &preview, QPointF point, MarkdownSelectionUnit unit, bool is_extending)
{
    MarkdownHit hit = find_text_hit_at(preview, point);
    preview.selection_unit = unit;
    preview.is_selecting = true;
    if (is_extending)
        preview.unit_start = preview.unit_end = preview.selection_anchor;
    else
        find_unit_at_hit(preview, hit, preview.unit_start, preview.unit_end);
    extend_markdown_selection(preview, hit);
    return hit;
}

// Puts the selected text on the clipboard, gathered by drawing the selected leaves into a 1-pixel image.
static void copy_markdown_selection(MarkdownPreview &preview)
{
    MarkdownTextPlace anchor = preview.selection_anchor, end = preview.selection_end;
    if (preview.drawn_order.empty() || (anchor.part == end.part && anchor.character == end.character))
        return;

    QImage pixel(1, 1, QImage::Format_RGB32);
    QPainter painter(&pixel);
    preview.text_pass = MarkdownTextPass::Copy;
    preview.last_copied_part = UINT64_MAX;
    size_t first = size_t(qMin(anchor.part, end.part) >> 32);
    size_t last = qMin(size_t(qMax(anchor.part, end.part) >> 32), preview.drawn_order.size() - 1);
    for (size_t order = first; order <= last; ++order) {
        uint32_t index = preview.drawn_order[order];
        if (!is_leaf(preview.data.blocks[index].kind) || preview.places[index].is_hidden)
            continue;
        const MarkdownPlace &place = preview.places[index];
        preview.drawn_part = uint64_t(order) << 32;
        lay_out_leaf(preview, index, place.width, &painter, QPointF(place.left, place.top), -INFINITY, INFINITY);
    }
    preview.text_pass = MarkdownTextPass::Draw;

    // The clipboard shares the string, so the preview keeps none of it.
    QApplication::clipboard()->setText(preview.copied_text);
    if (preview.flashes_copies) {
        preview.flash_clock.start();
        preview.flash_timer.start(FLASH_FRAME_MILLISECONDS, &preview);
        preview.viewport()->update();
    }
    preview.copied_text = QString();
}

// Searches the preview's shown text, every leaf but hidden ones, for an expression: the matches counted, the one after
// from or before it found, and which is selected. The leaves' inlines are parsed and their text built for it, but not
// laid out, and nothing is kept.
static void search_markdown(MarkdownPreview &preview, const QRegularExpression &expression, MarkdownTextPlace from, bool is_backwards)
{
    MarkdownSearch &search = preview.search;
    search = {};
    search.expression = &expression;
    search.from = from;
    search.is_backwards = is_backwards;
    search.found_start.part = UINT64_MAX;
    search.selection_start = preview.selection_anchor;
    search.selection_end = preview.selection_end;
    if (is_text_place_before(search.selection_end, search.selection_start)) {
        search.selection_start = preview.selection_end;
        search.selection_end = preview.selection_anchor;
    }

    preview.text_pass = MarkdownTextPass::Search;
    for (size_t order = 0; order < preview.drawn_order.size() && preview.document; ++order) {
        uint32_t index = preview.drawn_order[order];
        const MarkdownPlace &place = preview.places[index];
        if (!is_leaf(preview.data.blocks[index].kind) || place.is_hidden)
            continue;
        preview.drawn_part = uint64_t(order) << 32;
        lay_out_leaf(preview, index, place.width, nullptr, QPointF(), 0, 0);
    }
    preview.text_pass = MarkdownTextPass::Draw;

    // Past the last match, the search goes round to the first; before the first, to the last.
    if (search.found_start.part == UINT64_MAX && search.count > 0) {
        search.found_start = is_backwards ? search.last_start : search.first_start;
        search.found_end = is_backwards ? search.last_end : search.first_end;
    }
}

// Selects the next match after the selection, or the one before it, or from the selection's start when the query
// changed, and scrolls its leaf into view when it isn't.
static void select_markdown_match(MarkdownPreview &preview, const QRegularExpression &expression, bool is_backwards, bool is_from_start)
{
    MarkdownTextPlace start = preview.selection_anchor, end = preview.selection_end;
    if (is_text_place_before(end, start)) {
        start = preview.selection_end;
        end = preview.selection_anchor;
    }
    search_markdown(preview, expression, is_backwards || is_from_start ? start : end, is_backwards);
    if (preview.search.found_start.part == UINT64_MAX)
        return;

    preview.selection_anchor = preview.search.found_start;
    preview.selection_end = preview.search.found_end;
    const MarkdownPlace &place = preview.places[preview.drawn_order[size_t(preview.search.found_start.part >> 32)]];
    float scroll = float(preview.verticalScrollBar()->value()), height = float(preview.viewport()->height());
    if (place.top < scroll || place.bottom > scroll + height)
        preview.verticalScrollBar()->setValue(int(place.top - height / 3));
    preview.viewport()->update();
}

static void select_all_markdown(MarkdownPreview &preview)
{
    preview.selection_anchor = {0, 0};
    preview.selection_end = {UINT64_MAX, INT_MAX};
    preview.viewport()->update();
}

// Copies a code block's lines, with line breaks between them, and shows its copy button's check mark for a while.
static void copy_code_block(MarkdownPreview &preview, uint32_t block)
{
    const MarkdownBlock &leaf = preview.data.blocks[block];
    const char16_t *units = preview.document->text.units.data();
    QString text;
    for (uint32_t index = 0; index < leaf.lines_count; ++index) {
        const MarkdownLine &line = preview.data.lines[leaf.lines_first + index];
        if (index > 0)
            text.append(u'\n');
        text.append(QString(qsizetype(line.virtual_spaces), QChar(u' ')));
        text.append(QStringView(units + line.start, qsizetype(line.end - line.start)));
    }
    QApplication::clipboard()->setText(text);
    preview.copied_code_block = block;
    preview.copied_timer.start(MARKDOWN_COPIED_MILLISECONDS, &preview);
    preview.viewport()->update(code_copy_button_rect(preview, block).toAlignedRect());
}

// Scrolls a block an anchor names to the top of the view: a footnote's definition (fn-N), the first paragraph or
// heading referring to it (fnref-N), or a heading, by GitHub's anchor for its text. Where earlier headings have the same
// anchor, a heading's has -1, -2 and on after it.
static void scroll_to_markdown_anchor(MarkdownPreview &preview, const QString &fragment)
{
    MarkdownData &data = preview.data;
    const char16_t *units = preview.document->text.units.data();
    QString wanted = fragment.toLower();
    uint32_t found = NO_MARKDOWN_BLOCK;
    bool is_number = false;

    if (wanted.startsWith(QStringLiteral("fn-"))) {
        uint32_t number = wanted.mid(3).toUInt(&is_number);
        for (size_t order = preview.flow_end; order < preview.drawn_order.size() && found == NO_MARKDOWN_BLOCK; ++order) {
            const MarkdownBlock &block = data.blocks[preview.drawn_order[order]];
            if (is_number && block.kind == MarkdownBlockKind::FootnoteDefinition && block.footnote.number == number)
                found = preview.drawn_order[order];
        }
    } else if (wanted.startsWith(QStringLiteral("fnref-"))) {
        uint32_t number = wanted.mid(6).toUInt(&is_number);
        for (size_t order = 0; is_number && order < preview.flow_end && found == NO_MARKDOWN_BLOCK; ++order) {
            uint32_t index = preview.drawn_order[order];
            const MarkdownBlock &block = data.blocks[index];
            if ((block.kind != MarkdownBlockKind::Paragraph && block.kind != MarkdownBlockKind::Heading) || block.lines_count == 0)
                continue;
            parse_markdown_inlines(data, units, index, preview.inline_data);
            for (const MarkdownInline &event : preview.inline_data.inlines) {
                if (event.kind == MarkdownInlineKind::FootnoteReference && event.link == number)
                    found = index;
            }
        }
    } else {
        // "name-2" may be the third heading named "name".
        int dash = int(wanted.lastIndexOf(u'-'));
        uint32_t duplicate = dash > 0 ? wanted.mid(dash + 1).toUInt(&is_number) : 0;
        QStringView base = is_number ? QStringView(wanted).left(dash) : QStringView(wanted);
        uint32_t base_count = 0;
        std::vector<char16_t> text, anchor;
        for (size_t order = 0; order < preview.flow_end && found == NO_MARKDOWN_BLOCK; ++order) {
            uint32_t index = preview.drawn_order[order];
            const MarkdownBlock &block = data.blocks[index];
            if (block.kind != MarkdownBlockKind::Heading || block.lines_count == 0)
                continue;
            parse_markdown_inlines(data, units, index, preview.inline_data);
            text.clear();
            for (const MarkdownInline &event : preview.inline_data.inlines) {
                if (event.kind == MarkdownInlineKind::Text || event.kind == MarkdownInlineKind::Code) {
                    const char16_t *characters = preview.inline_data.text.data() + event.text_start;
                    text.insert(text.end(), characters, characters + event.text_length);
                }
            }
            anchor.clear();
            append_markdown_heading_anchor(anchor, text.data(), uint32_t(text.size()));
            QStringView name(anchor.data(), qsizetype(anchor.size()));
            if (name == QStringView(wanted) && base_count == 0)
                found = index;
            if (is_number && name == base) {
                if (base_count == duplicate)
                    found = index;
                base_count += 1;
            }
        }
    }

    if (found != NO_MARKDOWN_BLOCK)
        preview.verticalScrollBar()->setValue(int(preview.places[found].top));
}

// Window.cpp opens a linked file in the editor.
static void open_markdown_file_link(MarkdownPreview &preview, const QString &path, const QString &fragment);

// Follows a link as VS Code's preview does: a target starting with '#' scrolls the preview, a URL opens in the
// browser, and any other target is a file next to the document, which opens in the editor.
static void follow_markdown_link(MarkdownPreview &preview, const QString &target)
{
    if (target.startsWith(u'#')) {
        scroll_to_markdown_anchor(preview, QUrl::fromPercentEncoding(target.mid(1).toUtf8()));
        return;
    }

    // A URL's scheme is letters and dashes before a colon, more than one letter, since one is a Windows drive.
    int colon = int(target.indexOf(u':'));
    bool is_url = colon > 1;
    for (int index = 0; is_url && index < colon; ++index)
        is_url = target[index].isLetter() || target[index] == u'-';
    if (is_url) {
        QDesktopServices::openUrl(QUrl(target));
        return;
    }

    int hash = int(target.indexOf(u'#'));
    QString path = QUrl::fromPercentEncoding(target.left(hash).toUtf8());
    open_markdown_file_link(preview, path, hash >= 0 ? target.mid(hash + 1) : QString());
}

void MarkdownPreview::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !document || drawn_order.empty())
        return;
    QPointF point = event->position();

    // A code block's copy button copies it.
    if (hovered_block != NO_MARKDOWN_BLOCK && data.blocks[hovered_block].kind == MarkdownBlockKind::CodeBlock &&
        code_copy_button_rect(*this, hovered_block).contains(point)) {
        copy_code_block(*this, hovered_block);
        return;
    }

    // A press soon after a double click, near it, is a triple click.
    bool is_triple_click = event->timestamp() - double_click_time < ulong(QApplication::doubleClickInterval()) &&
                           (point - double_click_point).manhattanLength() < 5;
    bool is_extending = (event->modifiers() & Qt::ShiftModifier) && !is_triple_click;
    MarkdownSelectionUnit unit = is_triple_click ? MarkdownSelectionUnit::Part : MarkdownSelectionUnit::Character;
    MarkdownHit hit = start_markdown_selection(*this, point, unit, is_extending);
    pressed_link_target = hit.link_part != UINT64_MAX && !is_extending ? hit_link_target : QString();
}

// A double click selects the word there. The window's filter sees it first, and goes to its line in the editor.
void MarkdownPreview::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !document || drawn_order.empty())
        return;
    double_click_time = event->timestamp();
    double_click_point = event->position();
    start_markdown_selection(*this, event->position(), MarkdownSelectionUnit::Word, false);
}

// A drag moves the selection's end, scrolling while it's above or below the view. Otherwise the mouse hovers.
void MarkdownPreview::mouseMoveEvent(QMouseEvent *event)
{
    mouse_point = event->position();
    is_mouse_over = true;
    if (!is_selecting) {
        update_markdown_hover(*this);
        return;
    }
    if (!document || drawn_order.empty())
        return;
    extend_markdown_selection(*this, find_text_hit_at(*this, mouse_point));
    if ((mouse_point.y() < 0 || mouse_point.y() >= viewport()->height()) && !drag_scroll_timer.isActive())
        drag_scroll_timer.start(16, this);
}

// The button coming up ends the drag, and follows the link it went down on when nothing was selected.
void MarkdownPreview::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    is_selecting = false;
    drag_scroll_timer.stop();
    QString target = pressed_link_target;
    pressed_link_target.clear();
    bool is_selected = selection_anchor.part != selection_end.part || selection_anchor.character != selection_end.character;
    if (!target.isEmpty() && !is_selected && document) {
        MarkdownHit hit = find_text_hit_at(*this, event->position());
        if (hit.link_part != UINT64_MAX && hit_link_target == target)
            follow_markdown_link(*this, target);
    }

    // A click on the text of an HTML block opening a <details> opens or closes it.
    if (target.isEmpty() && !is_selected && document && !drawn_order.empty()) {
        MarkdownHit hit = find_text_hit_at(*this, event->position());
        uint32_t index = drawn_order[size_t(hit.place.part >> 32)];
        bool is_open;
        if (hit.is_over_text && find_details_opening(*this, index, is_open)) {
            places[index].is_details_toggled = !places[index].is_details_toggled;
            needs_placing = true;
            measure_timer.start(0, this);
            viewport()->update();
        }
    }
    update_markdown_hover(*this);
}

// Copy and Select All, as a browser's menu has them.
void MarkdownPreview::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    QAction *copy = menu.addAction(QStringLiteral("Copy"));
    copy->setEnabled(selection_anchor.part != selection_end.part || selection_anchor.character != selection_end.character);
    QAction *select_all = menu.addAction(QStringLiteral("Select All"));
    QAction *chosen = menu.exec(event->globalPos());
    if (chosen == copy)
        copy_markdown_selection(*this);
    else if (chosen == select_all)
        select_all_markdown(*this);
}

// A browser's keys: Home and End go to the top and the bottom, Space and Shift with it a page down and up. The arrows
// and the page keys scroll as the scroll area has them.
void MarkdownPreview::keyPressEvent(QKeyEvent *event)
{
    QScrollBar *bar = verticalScrollBar();
    bool is_shift = (event->modifiers() & Qt::ShiftModifier) != 0;
    switch (event->key()) {
        case Qt::Key_Home: bar->triggerAction(QAbstractSlider::SliderToMinimum); break;
        case Qt::Key_End: bar->triggerAction(QAbstractSlider::SliderToMaximum); break;
        case Qt::Key_Space: bar->triggerAction(is_shift ? QAbstractSlider::SliderPageStepSub : QAbstractSlider::SliderPageStepAdd); break;
        default: QAbstractScrollArea::keyPressEvent(event); break;
    }
}

// The mouse leaving the viewport takes the hover with it. The scroll area doesn't pass that event on by itself.
bool MarkdownPreview::viewportEvent(QEvent *event)
{
    if (event->type() == QEvent::Leave) {
        is_mouse_over = false;
        update_markdown_hover(*this);
    }
    return QAbstractScrollArea::viewportEvent(event);
}

//
// Images: the workers' results, animations, and giving up pixels.
//

// Whether any preview drew an image where it still is on screen.
static bool is_image_on_screen(uint32_t index)
{
    for (MarkdownPreview *preview : markdown_previews) {
        for (const MarkdownDrawnImage &drawn : preview->drawn_images) {
            if (drawn.image == index)
                return true;
        }
    }
    return false;
}

// Asks for the next frame of every animation on screen whose frame is due, and sets the timer for the next one due.
// An animation off screen asks for nothing, so it costs nothing until it's drawn again.
static void run_markdown_animations()
{
    qint64 now = image_data.clock.elapsed();
    qint64 next_due = INT64_MAX;
    for (uint32_t index = 0; index < image_data.images.size(); ++index) {
        MarkdownImage &image = image_data.images[index];
        if (!image.animation || image.is_decoding || !is_image_on_screen(index))
            continue;
        if (now >= image.next_frame_time)
            decode_markdown_image(index, image.pixels.size());
        else
            next_due = qMin(next_due, image.next_frame_time);
    }
    if (next_due == INT64_MAX)
        image_data.events->animation_timer.stop();
    else
        image_data.events->animation_timer.start(int(next_due - now), image_data.events);
}

// An image's size or its failing changes the leaves holding it: every leaf that may hold an image is measured again,
// with the view kept where it is.
static void measure_image_leaves_again(MarkdownPreview &preview)
{
    if (!preview.document)
        return;
    const char16_t *units = preview.document->text.units.data();
    bool is_any = false;
    for (uint32_t index = 0; index < preview.data.blocks.size(); ++index) {
        const MarkdownBlock &block = preview.data.blocks[index];
        if (!is_leaf(block.kind) || block.kind == MarkdownBlockKind::CodeBlock)
            continue;
        bool may_hold_image = false;
        for (uint32_t at = block.source_start; at + 1 < block.source_end && !may_hold_image; ++at)
            may_hold_image = (units[at] == u'!' && units[at + 1] == u'[') || (units[at] == u'<' && (units[at + 1] | 0x20) == u'i');
        if (may_hold_image) {
            preview.places[index].is_measured = false;
            is_any = true;
        }
    }
    if (is_any) {
        preview.measure_timer.start(0, &preview);
        preview.viewport()->update();
    }
}

static bool release_image_pixels();

// The workers' finished jobs: sizes and pixels arrive, and the previews draw them where they are.
bool MarkdownImageEvents::event(QEvent *event)
{
    if (event->type() != IMAGE_JOBS_DONE_EVENT)
        return QObject::event(event);

    std::vector<MarkdownImageJob> jobs;
    {
        std::lock_guard<std::mutex> hold(image_data.lock);
        jobs.swap(image_data.finished_jobs);
    }

    qint64 now = image_data.clock.elapsed();
    bool is_size_changed = false;
    for (MarkdownImageJob &job : jobs) {
        MarkdownImage &image = image_data.images[job.image];

        // A fetch: the image's size, or its failing. New bytes give up the pixels of the old ones.
        if (job.kind == MarkdownImageJobKind::Fetch) {
            MarkdownImageState state = job.is_failed ? MarkdownImageState::Failed : MarkdownImageState::OnDisk;
            is_size_changed = is_size_changed || state != image.state || job.natural_width != image.natural_width ||
                              job.natural_height != image.natural_height;
            image.state = state;
            image.natural_width = job.natural_width;
            image.natural_height = job.natural_height;
            if (job.is_changed && !image.is_decoding) {
                image.pixels = QImage();
                delete image.animation;
                image.animation = nullptr;
            }
            continue;
        }

        // A decode: the pixels, or an animation's frame, drawn where the previews have the image.
        image.is_decoding = false;
        if (job.is_failed) {
            image.state = MarkdownImageState::Failed;
            is_size_changed = true;
            continue;
        }
        image.pixels = job.pixels;
        image.animation = job.animation;
        image.next_frame_time = now + job.frame_delay;
        for (MarkdownPreview *preview : markdown_previews) {
            for (const MarkdownDrawnImage &drawn : preview->drawn_images) {
                if (drawn.image == job.image)
                    preview->viewport()->update(drawn.rect);
            }
        }
    }

    if (is_size_changed) {
        for (MarkdownPreview *preview : markdown_previews)
            measure_image_leaves_again(*preview);
    }
    run_markdown_animations();
    if (release_image_pixels() && !release_timer.isActive())
        release_timer.start(int(IMAGE_RELEASE_MILLISECONDS / 2), this);
    return true;
}

// Gives up pixels, keeping the image's size: those no preview has drawn for a while, and more while the pixels kept are
// over three screens' worth of the previews' views, the longest undrawn first. Pixels on screen stay. Says whether any
// are kept.
static bool release_image_pixels()
{
    qint64 limit = 0;
    for (MarkdownPreview *preview : markdown_previews) {
        qreal ratio = preview->devicePixelRatioF();
        limit += qint64(3 * 4 * preview->viewport()->width() * preview->viewport()->height() * ratio * ratio);
    }

    qint64 now = image_data.clock.elapsed();
    qint64 kept = 0;
    for (uint32_t index = 0; index < image_data.images.size(); ++index) {
        MarkdownImage &image = image_data.images[index];
        if (image.pixels.isNull() || image.is_decoding)
            continue;
        if (is_image_on_screen(index))
            image.last_drawn_time = now;
        if (now - image.last_drawn_time < IMAGE_RELEASE_MILLISECONDS) {
            kept += image.pixels.sizeInBytes();
            continue;
        }
        image.pixels = QImage();
        delete image.animation;
        image.animation = nullptr;
    }

    while (kept > limit) {
        uint32_t oldest = NO_IMAGE;
        for (uint32_t index = 0; index < image_data.images.size(); ++index) {
            const MarkdownImage &image = image_data.images[index];
            if (image.pixels.isNull() || image.is_decoding || image.last_drawn_time == now)
                continue;
            if (oldest == NO_IMAGE || image.last_drawn_time < image_data.images[oldest].last_drawn_time)
                oldest = index;
        }
        if (oldest == NO_IMAGE)
            break;
        MarkdownImage &image = image_data.images[oldest];
        kept -= image.pixels.sizeInBytes();
        image.pixels = QImage();
        delete image.animation;
        image.animation = nullptr;
    }
    return kept > 0;
}

// Animations' frames come due, and pixels no preview has drawn for a while are given up.
void MarkdownImageEvents::timerEvent(QTimerEvent *event)
{
    if (event->timerId() == animation_timer.timerId())
        run_markdown_animations();
    else if (!release_image_pixels())
        release_timer.stop();
}
