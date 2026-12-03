// The Markdown preview: a document's Markdown drawn the way GitHub and Visual Studio Code show it, from the blocks
// Markdown.cpp reads. Like the editor, it keeps only where each block goes once its height is measured at the
// preview's width, and lays out the blocks it draws as it draws them, into one QTextLayout it reuses. main_qt.cpp
// includes it after TextView.cpp and before Window.cpp.

#include "../Markdown.hpp"

// GitHub's Markdown style, in ems of the body text where GitHub uses em.
static const float MARKDOWN_PADDING = 26;                // around the document, in pixels, as Visual Studio Code's preview
static const float MARKDOWN_LINE_HEIGHT = 1.6f;          // body text's line height
static const float MARKDOWN_CODE_LINE_HEIGHT = 1.45f;
static const float MARKDOWN_CODE_SIZE = 0.85f;           // code's size
static const float MARKDOWN_BLOCK_GAP = 1.0f;            // below paragraphs, lists, quotes, code and tables
static const float MARKDOWN_HEADING_GAP = 1.5f;          // above headings, and around thematic breaks
static const float MARKDOWN_TIGHT_ITEM_GAP = 0.25f;      // between a tight list's items
static const float MARKDOWN_LIST_INDENT = 2.0f;
static const float MARKDOWN_QUOTE_BAR = 0.25f;
static const float MARKDOWN_QUOTE_INDENT = 1.25f;        // the bar and the space after it
static const float MARKDOWN_CODE_PADDING = 1.0f;
static const float MARKDOWN_CELL_PADDING_X = 0.8125f;    // 13 px at 16
static const float MARKDOWN_CELL_PADDING_Y = 0.375f;     // 6 px at 16
static const float MARKDOWN_HEADING_SIZES[6] = {2.0f, 1.5f, 1.25f, 1.0f, 0.875f, 0.85f};
static const float MARKDOWN_HEADING_LINE_HEIGHT = 1.25f;
static const uint32_t MARKDOWN_MEASURE_MILLISECONDS = 4;    // how long each idle step measures leaves for

// Where a block goes: its top and bottom in the preview, and its left edge and width, a container spanning its
// children. A leaf's own height, without the gaps around it, is measured once it's laid out at the preview's width,
// and estimated until then. A list item keeps its number in the list.
struct MarkdownPlace {
    float top, bottom;
    float left, width;
    float height;
    uint32_t number;
    bool is_measured;
};

// A link in the text being laid out: its characters, and its target among the inline links.
struct MarkdownTextLink {
    int start, length;
    uint32_t link;
};

// An image in the text being laid out: the character holding its place, its size, its target among the inline links,
// and its alt text in image_alts.
struct MarkdownTextImage {
    int position;
    float width, height;
    uint32_t link;
    int alt_start, alt_length;
};

// Inline code or a key in the text being laid out, drawn on a box with rounded corners, its padding included.
struct MarkdownTextBox {
    int start, length;
    bool is_keyboard;
};

// One open container while placing: where its next child goes, and the kind of the last one placed.
struct MarkdownPlacing {
    uint32_t block;
    float next_top;
    bool has_child;
    MarkdownBlockKind last_child_kind;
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
enum class MarkdownTextPass : uint8_t { Draw, HitTest, Copy };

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

    // The text selected, from where the left button was pressed to where the mouse is. Equal ends select nothing.
    MarkdownTextPlace selection_anchor = {}, selection_end = {};
    bool is_selecting = false;               // the left button is held down, moving the selection's end

    // The text part being drawn, and what else the drawing does: a hit test finds the place at hit_point, the last part
    // at or before it in reading order; copying adds the selected text to copied_text.
    uint64_t drawn_part = 0;
    MarkdownTextPass text_pass = MarkdownTextPass::Draw;
    QPointF hit_point;
    MarkdownTextPlace hit_place = {};
    float hit_part_top = 0;
    QString copied_text;
    uint64_t last_copied_part = 0;
    float last_copied_top = 0;

    // How it looks: from the theme, the appearance and the editor's font size.
    const Theme *theme = nullptr;
    TextAppearance appearance;
    float font_size = 14;                    // the body text's, in pixels
    QFont body_font, code_font;
    QColor paper_color, text_color, muted_color, border_color, code_background_color, link_color;
    QTextCharFormat selected_format;         // the theme's selection colors
    float no_break_space_width = 0;          // the body font's, which images and padding widen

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
    std::vector<MarkdownPlacing> placing_stack;

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void timerEvent(QTimerEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
};

MarkdownPreview::MarkdownPreview()
{
    setFrameStyle(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);    // every pixel is drawn, so a scroll can move them
    viewport()->setCursor(Qt::IBeamCursor);
    verticalScrollBar()->setSingleStep(20);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
}

static float em(const MarkdownPreview &preview, float ems)
{
    return preview.font_size * ems;
}

static float body_line_height(const MarkdownPreview &preview)
{
    return std::round(preview.font_size * MARKDOWN_LINE_HEIGHT);
}

static float code_line_height(const MarkdownPreview &preview)
{
    return std::round(preview.font_size * MARKDOWN_CODE_SIZE * MARKDOWN_CODE_LINE_HEIGHT);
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
// editor's size, 14 px at the default 12, and its code the editor's font, the family named or the editor's default
// when the name is empty. Both ask for vertical hinting, which draws them with DirectWrite, as the editor's text is,
// color emoji included.
static void apply_markdown_style(MarkdownPreview &preview, const Theme &theme, const TextAppearance &appearance, int editor_font_size,
                                 const QString &code_family)
{
    float size = std::round(editor_font_size * 7.0f / 6.0f);
    QFont code = editor_code_font(code_family);
    code.setPixelSize(int(std::round(size * MARKDOWN_CODE_SIZE)));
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
    preview.link_color = alert_color(preview, MarkdownAlert::Note);    // GitHub's link blue
    preview.selected_format = QTextCharFormat();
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
    float box_padding = em(preview, 0.4f * MARKDOWN_CODE_SIZE);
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

// An image's place: a spacer as wide as the image. Until the image is loaded, it's its alt text in a box.
static void add_display_image(MarkdownPreview &preview, uint32_t link, int alt_start, int alt_length, float width, float height)
{
    if (width <= 0) {
        QFontMetricsF metrics(preview.body_font);
        QString alt = preview.image_alts.mid(alt_start, alt_length);
        width = float(metrics.horizontalAdvance(alt.isEmpty() ? QStringLiteral("image") : alt)) + em(preview, 1.0f);
        height = float(metrics.height()) + em(preview, 0.5f);
    }
    preview.display_images.push_back({int(preview.display_text.size()), width, height, link, alt_start, alt_length});
    add_display_spacer(preview, width);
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
        // A closed <details> shows its summary after a triangle pointing right.
        static const QChar TRIANGLE[2] = {QChar(0x25B8), QChar(u' ')};
        if (!is_closing)
            add_display_text(preview, state, TRIANGLE, 2, 0);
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
        add_display_image(preview, link, alt_start, int(preview.image_alts.size()) - alt_start, 0, 0);
    }
}

// Builds the display text, formats, links and images from the inlines just parsed into preview.inline_data.
static void build_display_text(MarkdownPreview &preview, uint32_t base_style)
{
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
                add_display_image(preview, state.image_link, state.alt_start, int(preview.image_alts.size()) - state.alt_start, 0, 0);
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

// A text part of the leaf being drawn, laid out in preview.layout, drawn at origin with its selected characters. A hit
// test takes it when it starts at or before the point, in a row below the part taken last or left of the point; copying
// adds its selected text, after a tab when it's in the same row as the part before, a line break when it's in the same
// leaf, and a blank line when it isn't.
static void draw_text_part(MarkdownPreview &preview, QPainter &painter, QPointF origin)
{
    QTextLayout &layout = preview.layout;
    uint64_t part = preview.drawn_part;
    preview.drawn_part += 1;
    int length = int(layout.text().size());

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

    if (is_selected && to > from) {
        QList<QTextLayout::FormatRange> selections = {{from, to - from, preview.selected_format}};
        layout.draw(&painter, origin, selections);
    } else {
        layout.draw(&painter, origin);
    }

    if (preview.text_pass == MarkdownTextPass::HitTest) {
        QPointF point = preview.hit_point - origin;
        bool is_new_row = float(origin.y()) > preview.hit_part_top;
        if (point.y() >= 0 && (is_new_row || point.x() >= 0)) {
            int line_number = 0;
            for (int number = 1; number < layout.lineCount(); ++number) {
                if (layout.lineAt(number).y() <= point.y())
                    line_number = number;
            }
            QTextLine line = layout.lineAt(line_number);
            preview.hit_place = {part, line.isValid() ? line.xToCursor(point.x()) : 0};
            preview.hit_part_top = float(origin.y());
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

// Lays the display text out in width, wrapping, each line at least line_height tall with the text in its middle, and
// an image on a line sitting on its baseline and making the line taller when it must. Draws it at origin when there's
// a painter. Returns its height.
static float lay_out_display_text(MarkdownPreview &preview, const QFont &font, float line_height, float width, Qt::Alignment alignment,
                                  QPainter *painter, QPointF origin)
{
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

    // Inline code and keys: a box behind each, in pieces where the text wraps, as tall as the code font and a little
    // more. A key's box has a border.
    if (!preview.display_boxes.empty()) {
        QFontMetricsF code_metrics(preview.code_font);
        float padding = em(preview, 0.2f * MARKDOWN_CODE_SIZE);
        float box_ascent = float(code_metrics.ascent()) + padding;
        float box_height = float(code_metrics.ascent() + code_metrics.descent()) + 2 * padding;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setBrush(preview.code_background_color);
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

    // Images: their alt text in a box until they're loaded.
    for (const MarkdownTextImage &image : preview.display_images) {
        QTextLine line = layout.lineForTextPosition(image.position);
        if (!line.isValid())
            continue;
        float x = float(line.cursorToX(image.position));
        float bottom = float(line.y() + line.ascent());
        QRectF box(origin.x() + x, origin.y() + bottom - image.height, image.width, image.height);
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
        build_display_text(preview, 0);
        QFont font = heading_font(preview, leaf.heading_level);
        float line_height = std::round(float(font.pixelSize()) * MARKDOWN_HEADING_LINE_HEIGHT);
        float height = lay_out_display_text(preview, font, line_height, width, Qt::AlignLeft, painter, origin);

        // h1 and h2 have a rule under them, below a little padding.
        if (leaf.heading_level <= 2) {
            height += em(preview, 0.3f);
            if (painter)
                painter->fillRect(QRectF(origin.x(), origin.y() + height, width, 1), preview.border_color);
            height += 1;
        }
        return height;
    }

    build_display_text(preview, 0);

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
    build_display_text(preview, 0);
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

// A code block: its lines in the code font, colored by its language, inside a padded box. It doesn't wrap. Only the
// lines in view are laid out when drawn.
static float lay_out_code_leaf(MarkdownPreview &preview, uint32_t block, float width, QPainter *painter, QPointF origin, float view_top, float view_bottom)
{
    const MarkdownBlock &leaf = preview.data.blocks[block];
    float padding = em(preview, MARKDOWN_CODE_PADDING);
    float line_height = code_line_height(preview);
    float height = float(leaf.lines_count) * line_height + 2 * padding;
    if (!painter)
        return height;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(preview.code_background_color);
    painter->drawRoundedRect(QRectF(origin.x(), origin.y(), width, height), 6, 6);
    painter->setClipRect(QRectF(origin.x() + padding / 2, origin.y(), width - padding, height), Qt::IntersectClip);
    painter->setPen(preview.text_color);

    // The language is the info string's first word.
    const char16_t *units = preview.document->text.units.data();
    Language language = Language::Plain;
    if (leaf.code.fence_char && leaf.code.info_end > leaf.code.info_start) {
        uint32_t word_end = leaf.code.info_start;
        while (word_end < leaf.code.info_end && units[word_end] != u' ' && units[word_end] != u'\t')
            word_end += 1;
        language = language_for_fence(std::u16string_view(units + leaf.code.info_start, word_end - leaf.code.info_start));
        if (language == Language::Count)
            language = Language::Plain;
    }

    // Each line is a text part, numbered by the line even when the lines above it aren't drawn.
    QFontMetricsF metrics(preview.code_font);
    float text_top = (line_height - float(metrics.ascent() + metrics.descent())) / 2;
    uint64_t first_part = preview.drawn_part;
    LexState state = {};
    QList<QTextLayout::FormatRange> formats;
    QTextOption option;
    option.setWrapMode(QTextOption::NoWrap);
    for (uint32_t index = 0; index < leaf.lines_count; ++index) {
        const MarkdownLine &line = preview.data.lines[leaf.lines_first + index];
        QString text(qsizetype(line.virtual_spaces), QChar(u' '));
        text.append(QStringView(units + line.start, qsizetype(line.end - line.start)));
        float y = origin.y() + padding + float(index) * line_height;
        bool is_visible = y + line_height >= view_top && y <= view_bottom;
        if (!is_visible && language == Language::Plain)
            continue;
        add_code_line_formats(preview, std::u16string_view(reinterpret_cast<const char16_t *>(text.utf16()), size_t(text.size())), language, state, formats);
        if (!is_visible)
            continue;

        QTextLayout &layout = preview.layout;
        layout.setText(text);
        layout.setFont(preview.code_font);
        layout.setFormats(formats);
        layout.setTextOption(option);
        layout.beginLayout();
        QTextLine text_line = layout.createLine();
        if (text_line.isValid()) {
            text_line.setLineWidth(1e6);
            text_line.setPosition(QPointF(0, text_top));
        }
        layout.endLayout();
        preview.drawn_part = first_part + index;
        draw_text_part(preview, *painter, QPointF(origin.x() + padding, y));
    }
    painter->restore();
    return height;
}

// A table: column widths from the cells' natural widths, shrunk to fit when they're too wide, so long cells wrap;
// rows as tall as their tallest cell; the header bold; borders around every cell; every other body row tinted.
static float lay_out_table_leaf(MarkdownPreview &preview, uint32_t block, float width, QPainter *painter, QPointF origin)
{
    MarkdownData &data = preview.data;
    const MarkdownBlock &table = data.blocks[block];
    const char16_t *units = preview.document->text.units.data();
    uint32_t columns = table.table.column_count;
    float padding_x = em(preview, MARKDOWN_CELL_PADDING_X), padding_y = em(preview, MARKDOWN_CELL_PADDING_Y);
    float line_height = body_line_height(preview);

    // Natural widths: each cell laid out on one line.
    std::vector<float> &widths = preview.column_widths;
    widths.assign(columns, 0);
    for (uint32_t row = 0; row < table.lines_count; ++row) {
        find_markdown_table_cells(data, units, block, row);
        for (uint32_t cell = 0; cell < columns; ++cell) {
            uint32_t start = data.cell_starts[cell], end = data.cell_ends[cell];
            parse_markdown_cell_inlines(data, units, start, end, preview.inline_data);
            build_display_text(preview, row == 0 ? DISPLAY_BOLD : 0);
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
            build_display_text(preview, row == 0 ? DISPLAY_BOLD : 0);
            row_height = qMax(row_height, lay_out_display_text(preview, preview.body_font, line_height, widths[cell] - 2 * padding_x, Qt::AlignLeft, nullptr, QPointF()));
        }
        row_height += 2 * padding_y;

        if (painter) {
            if (row > 0 && row % 2 == 0)
                painter->fillRect(QRectF(origin.x(), origin.y() + y, table_width, row_height), preview.code_background_color);
            float x = 0;
            for (uint32_t cell = 0; cell < columns; ++cell) {
                parse_markdown_cell_inlines(data, units, starts[cell], ends[cell], preview.inline_data);
                build_display_text(preview, row == 0 ? DISPLAY_BOLD : 0);
                Qt::Alignment alignment = ALIGNMENTS[int(data.table_alignments[table.table.alignments_first + cell])];
                painter->setPen(preview.text_color);
                lay_out_display_text(preview, preview.body_font, line_height, widths[cell] - 2 * padding_x, alignment, painter,
                                     QPointF(origin.x() + x + padding_x, origin.y() + y + padding_y));
                // The cell's top and left border; the table's right and bottom ones follow, all inside its box.
                painter->fillRect(QRectF(origin.x() + x, origin.y() + y, widths[cell], 1), preview.border_color);
                painter->fillRect(QRectF(origin.x() + x, origin.y() + y, 1, row_height), preview.border_color);
                x += widths[cell];
            }
            painter->fillRect(QRectF(origin.x() + table_width - 1, origin.y() + y, 1, row_height), preview.border_color);
        }
        y += row_height;
    }
    if (painter)
        painter->fillRect(QRectF(origin.x(), origin.y() + y - 1, table_width, 1), preview.border_color);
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
        case MarkdownBlockKind::ThematicBreak:
            if (painter)
                painter->fillRect(QRectF(origin.x(), origin.y(), width, em(preview, 0.25f)), preview.border_color);
            return em(preview, 0.25f);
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
// em each. Code blocks and thematic breaks are exact.
static float estimate_leaf_height(MarkdownPreview &preview, uint32_t block, float width)
{
    const MarkdownBlock &leaf = preview.data.blocks[block];
    switch (leaf.kind) {
        case MarkdownBlockKind::CodeBlock:
        case MarkdownBlockKind::ThematicBreak:
            return lay_out_leaf(preview, block, width, nullptr, QPointF(), 0, 0);
        case MarkdownBlockKind::FrontMatter:
            return 0;
        case MarkdownBlockKind::Heading:
            return std::round(em(preview, MARKDOWN_HEADING_SIZES[leaf.heading_level - 1] * MARKDOWN_HEADING_LINE_HEIGHT)) +
                   (leaf.heading_level <= 2 ? em(preview, 0.3f) + 1 : 0);
        case MarkdownBlockKind::Table:
            return float(leaf.lines_count) * (body_line_height(preview) + 2 * em(preview, MARKDOWN_CELL_PADDING_Y));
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

// The gap between two blocks next to each other in a container, as GitHub's style puts them: none inside a tight
// list's items, a quarter em between its items, an em between most blocks, and more above headings and around
// thematic breaks.
static float gap_between(const MarkdownPreview &preview, const MarkdownBlock &container, MarkdownBlockKind previous, MarkdownBlockKind next)
{
    const MarkdownData &data = preview.data;
    if (container.kind == MarkdownBlockKind::ListItem && data.blocks[container.parent].list.is_tight)
        return 0;
    if (container.kind == MarkdownBlockKind::List)
        return container.list.is_tight ? em(preview, MARKDOWN_TIGHT_ITEM_GAP) : em(preview, MARKDOWN_BLOCK_GAP);
    if (next == MarkdownBlockKind::Heading || next == MarkdownBlockKind::ThematicBreak || previous == MarkdownBlockKind::ThematicBreak)
        return em(preview, MARKDOWN_HEADING_GAP);
    return em(preview, MARKDOWN_BLOCK_GAP);
}

// How far a container's children are indented from its left, and how much it gives up on its right.
static void find_container_insets(const MarkdownPreview &preview, const MarkdownBlock &container, float &left, float &right, float &top)
{
    left = right = top = 0;
    switch (container.kind) {
        case MarkdownBlockKind::BlockQuote:
            left = em(preview, MARKDOWN_QUOTE_INDENT);
            right = em(preview, 1.0f);
            if (container.alert != MarkdownAlert::None)
                top = body_line_height(preview) + em(preview, 0.5f);
            break;
        case MarkdownBlockKind::List:
            left = em(preview, MARKDOWN_LIST_INDENT);
            break;
        default:
            break;
    }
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

        // Containers this block isn't in close, each as tall as its children.
        while (stack.size() > 1 && stack.back().block != block.parent) {
            MarkdownPlacing closed = stack.back();
            stack.pop_back();
            MarkdownPlace &closed_place = preview.places[closed.block];
            closed_place.bottom = closed.has_child ? closed.next_top : closed_place.top + body_line_height(preview);
            MarkdownPlacing &holder = stack.back();
            holder.next_top = closed_place.bottom;
            holder.has_child = true;
            holder.last_child_kind = data.blocks[closed.block].kind;
        }

        MarkdownPlacing &holder = stack.back();
        const MarkdownBlock &container = data.blocks[holder.block];
        const MarkdownPlace &container_place = preview.places[holder.block];
        float inset_left, inset_right, inset_top;
        find_container_insets(preview, container, inset_left, inset_right, inset_top);
        place.left = container_place.left + inset_left;
        place.width = qMax(1.0f, container_place.width - inset_left - inset_right);

        // Front matter is hidden, and takes no room.
        if (block.kind == MarkdownBlockKind::FrontMatter) {
            place.top = place.bottom = holder.next_top;
            continue;
        }

        float gap = holder.has_child ? gap_between(preview, container, holder.last_child_kind, block.kind) : inset_top;
        place.top = holder.next_top + gap;

        if (is_leaf(block.kind)) {
            place.bottom = place.top + place.height;
            holder.next_top = place.bottom;
            holder.has_child = true;
            holder.last_child_kind = block.kind;
        } else {
            stack.push_back({index, place.top, false, MarkdownBlockKind::Document});
        }
    }

    while (stack.size() > 1) {
        MarkdownPlacing closed = stack.back();
        stack.pop_back();
        MarkdownPlace &closed_place = preview.places[closed.block];
        closed_place.bottom = closed.has_child ? closed.next_top : closed_place.top + body_line_height(preview);
        stack.back().next_top = closed_place.bottom;
        stack.back().has_child = true;
        stack.back().last_child_kind = data.blocks[closed.block].kind;
    }
    return stack.back().next_top;
}

// Places every block: the document's flow, then the footnotes, each like an item of one ordered list, below a rule.
static void place_blocks(MarkdownPreview &preview)
{
    MarkdownData &data = preview.data;
    preview.needs_placing = false;
    if (data.blocks.empty())
        return;

    float width = qMax(1.0f, float(preview.viewport()->width()) - 2 * MARKDOWN_PADDING);
    MarkdownPlace &document = preview.places[0];
    document.top = MARKDOWN_PADDING;
    document.left = MARKDOWN_PADDING;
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
    stack.push_back({0, MARKDOWN_PADDING, false, MarkdownBlockKind::Document});
    size_t flow_end = preview.drawn_order.size();
    for (size_t order = 0; order < preview.drawn_order.size(); ++order) {
        if (data.blocks[preview.drawn_order[order]].kind == MarkdownBlockKind::FootnoteDefinition) {
            flow_end = order;
            break;
        }
    }
    preview.flow_end = flow_end;
    float bottom = place_run(preview, stack, 1, flow_end);

    // The footnotes, below a rule.
    if (flow_end < preview.drawn_order.size()) {
        stack.back().next_top = bottom + em(preview, MARKDOWN_HEADING_GAP) * 2;
        stack.back().has_child = false;
        size_t order = flow_end;
        while (order < preview.drawn_order.size()) {
            uint32_t definition = preview.drawn_order[order];
            size_t end = order + 1;
            while (end < preview.drawn_order.size() && data.blocks[preview.drawn_order[end]].kind != MarkdownBlockKind::FootnoteDefinition)
                end += 1;

            // A definition is placed as the document's child, whatever held it.
            MarkdownPlace &place = preview.places[definition];
            place.left = MARKDOWN_PADDING + em(preview, MARKDOWN_LIST_INDENT);
            place.width = qMax(1.0f, width - em(preview, MARKDOWN_LIST_INDENT));
            place.top = stack.back().next_top + (stack.back().has_child ? em(preview, MARKDOWN_TIGHT_ITEM_GAP) : 0);
            place.number = data.blocks[definition].footnote.number;
            stack.push_back({definition, place.top, false, MarkdownBlockKind::Document});
            bottom = place_run(preview, stack, order + 1, end);
            place.bottom = qMax(place.top + body_line_height(preview), bottom);
            stack.back().next_top = place.bottom;
            stack.back().has_child = true;
            order = end;
        }
        bottom = stack.back().next_top;
    }

    document.bottom = bottom;
    preview.content_height = bottom + MARKDOWN_PADDING;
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

// Reads the document's blocks again, every leaf's height estimated until it's measured.
static void read_markdown_document(MarkdownPreview &preview)
{
    MarkdownData &data = preview.data;
    preview.selection_anchor = preview.selection_end = {};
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
    float width = qMax(1.0f, float(preview.viewport()->width()) - 2 * MARKDOWN_PADDING);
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

    // A selection's places are in the drawn order, which the edit changes.
    preview.selection_anchor = preview.selection_end = {};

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

    // The blocks read again. The old ones and their places are kept to match against. A link definition or footnote
    // coming or going can change any leaf's text, so then nothing matches.
    size_t old_definitions = data.link_definitions.size();
    uint32_t old_footnotes = data.footnote_count;
    std::swap(preview.old_blocks, data.blocks);
    std::swap(preview.old_places, preview.places);
    const std::vector<char16_t> &units = preview.document->text.units;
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
        first_back = new_back;
        first_back_old = old_back;
        old_back = previous_leaf(old_blocks, old_back);
        new_back = previous_leaf(new_blocks, new_back);
    }

    // The leaves between are new: estimated, placed, then measured at once when there are few, and placed again.
    uint32_t middle_end = first_back == NO_MARKDOWN_BLOCK ? uint32_t(new_blocks.size()) : first_back;
    float width = qMax(1.0f, float(preview.viewport()->width()) - 2 * MARKDOWN_PADDING);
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

// The mark beside the leaf holding the caret's line: a bar in the left margin, as tall as the leaf. Empty when the
// line is between blocks.
static QRect caret_mark_rect(const MarkdownPreview &preview)
{
    if (preview.caret_line == NO_POSITION || preview.flow_end == 0)
        return QRect();
    uint32_t index = preview.drawn_order[find_drawn_block_at_line(preview, preview.caret_line)];
    const MarkdownBlock &block = preview.data.blocks[index];
    if (!is_leaf(block.kind) || preview.caret_line > block.last_line)
        return QRect();
    const MarkdownPlace &place = preview.places[index];
    float scroll = float(preview.verticalScrollBar()->value());
    int top = int(std::floor(place.top - scroll)), bottom = int(std::ceil(place.bottom - scroll));
    return QRect(int(MARKDOWN_PADDING / 2) - 1, top, 2, bottom - top);
}

// Marks the editor caret's line, drawing again only where the mark was and where it goes.
static void set_markdown_caret_line(MarkdownPreview &preview, uint32_t line)
{
    if (line == preview.caret_line)
        return;
    QRect before = caret_mark_rect(preview);
    preview.caret_line = line;
    QRect after = caret_mark_rect(preview);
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
        if (!is_leaf(data.blocks[index].kind) || place.is_measured)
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

void MarkdownPreview::timerEvent(QTimerEvent *event)
{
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
    float width = qMax(1.0f, float(viewport()->width()) - 2 * MARKDOWN_PADDING);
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
        return;
    }
    viewport()->scroll(0, dy);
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
        case MarkdownBlockKind::BlockQuote: {
            QColor bar = block.alert != MarkdownAlert::None ? alert_color(preview, block.alert) : preview.border_color;
            painter.fillRect(QRectF(place.left, top, em(preview, MARKDOWN_QUOTE_BAR), bottom - top), bar);
            if (block.alert != MarkdownAlert::None) {
                float x = place.left + em(preview, MARKDOWN_QUOTE_INDENT), size = em(preview, 1.0f);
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
                painter.fillRect(QRectF(MARKDOWN_PADDING, top - em(preview, MARKDOWN_HEADING_GAP), preview.places[0].width, 1), preview.border_color);
            break;
        }

        default:
            break;
    }
}

void MarkdownPreview::paintEvent(QPaintEvent *event)
{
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
        if (place.bottom < view_top || index == 0)
            continue;
        if (!is_leaf(data.blocks[index].kind)) {
            draw_container(*this, painter, index, scroll);
            continue;
        }
        painter.setPen(text_color);
        drawn_part = uint64_t(order) << 32;
        lay_out_leaf(*this, index, place.width, &painter, QPointF(place.left, place.top - scroll), draw_top, draw_bottom);
    }

    QRect mark = caret_mark_rect(*this);
    if (mark.intersects(event->rect()))
        painter.fillRect(mark, muted_color);
}

//
// Selecting and copying text.
//

// The place in the text at a point in the viewport, in the leaf at its height or the leaf after it when it's between
// leaves. It runs the leaf's drawing code into a 1-pixel image, so it finds the text exactly where it's drawn.
static MarkdownTextPlace find_text_place_at(MarkdownPreview &preview, QPointF point)
{
    float scroll = float(preview.verticalScrollBar()->value());
    size_t order = find_drawn_block_at(preview, float(point.y()) + scroll);
    while (order + 1 < preview.drawn_order.size() && !is_leaf(preview.data.blocks[preview.drawn_order[order]].kind))
        order += 1;
    uint32_t index = preview.drawn_order[order];
    const MarkdownPlace &place = preview.places[index];

    QImage pixel(1, 1, QImage::Format_RGB32);
    QPainter painter(&pixel);
    preview.text_pass = MarkdownTextPass::HitTest;
    preview.hit_point = point;
    preview.hit_place = {uint64_t(order) << 32, 0};
    preview.hit_part_top = -INFINITY;
    preview.drawn_part = uint64_t(order) << 32;
    float view_height = float(preview.viewport()->height());
    lay_out_leaf(preview, index, place.width, &painter, QPointF(place.left, place.top - scroll), float(point.y()) - view_height,
                 float(point.y()));
    preview.text_pass = MarkdownTextPass::Draw;
    return preview.hit_place;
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
        if (!is_leaf(preview.data.blocks[index].kind))
            continue;
        const MarkdownPlace &place = preview.places[index];
        preview.drawn_part = uint64_t(order) << 32;
        lay_out_leaf(preview, index, place.width, &painter, QPointF(place.left, place.top), -INFINITY, INFINITY);
    }
    preview.text_pass = MarkdownTextPass::Draw;

    // The clipboard shares the string, so the preview keeps none of it.
    QApplication::clipboard()->setText(preview.copied_text);
    preview.copied_text = QString();
}

static void select_all_markdown(MarkdownPreview &preview)
{
    preview.selection_anchor = {0, 0};
    preview.selection_end = {UINT64_MAX, INT_MAX};
    preview.viewport()->update();
}

// The left button selects from where it's pressed to where the mouse is. With Shift, it moves the selection's end.
void MarkdownPreview::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !document || drawn_order.empty())
        return;
    MarkdownTextPlace place = find_text_place_at(*this, event->position());
    if (!(event->modifiers() & Qt::ShiftModifier))
        selection_anchor = place;
    selection_end = place;
    is_selecting = true;
    viewport()->update();
}

void MarkdownPreview::mouseMoveEvent(QMouseEvent *event)
{
    if (!is_selecting || drawn_order.empty())
        return;
    MarkdownTextPlace place = find_text_place_at(*this, event->position());
    if (place.part == selection_end.part && place.character == selection_end.character)
        return;
    selection_end = place;
    viewport()->update();
}

void MarkdownPreview::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        is_selecting = false;
}
