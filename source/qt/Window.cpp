// The editor window: tabs of TextViews, the menus, the status bar, the theme picker, the text appearance panel, and
// the run pane. main_qt.cpp includes RunPane.cpp and TextView.cpp before this file.

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProxyStyle>
#include <QPushButton>
#include <QSaveFile>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyleHints>
#include <QStyleOption>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QHeaderView>
#include <QIconEngine>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <filesystem>
#include <vector>

// The status bar's memory readout, for working on the editor: on Windows, and not in a release build, which
// build.bat release makes with RELEASE_BUILD defined.
#if defined(Q_OS_WIN) && !defined(RELEASE_BUILD)
#define SHOWS_MEMORY
#endif

#ifdef SHOWS_MEMORY
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#endif

//
// The style: Fusion, with flat document tabs, and lists that drop down from their boxes.
//

// The tab bar a style call is for, when it's a document-mode bar along the top like the window's. The close buttons
// on its tabs are its children.
static const QTabBar *document_tab_bar(const QWidget *widget)
{
    const QTabBar *bar = qobject_cast<const QTabBar *>(widget);
    if (!bar && widget)
        bar = qobject_cast<const QTabBar *>(widget->parentWidget());
    if (bar && bar->documentMode() && bar->shape() == QTabBar::RoundedNorth)
        return bar;

    return nullptr;
}

static bool is_active_group_tab_bar(const QTabBar *bar);

// The × every close button draws, a tab's and a title bar's, around its center: one filled shape, so both strokes
// have the same coverage where they cross.
static const QPointF CLOSE_CROSS[12] = {
    {-3, -2}, {-2, -3}, {0, -1}, {2, -3}, {3, -2}, {1, 0},
    {3, 2}, {2, 3}, {0, 1}, {-2, 3}, {-3, 2}, {-1, 0},
};

// The title bar close icon: the × a tab's close button draws, at its size, in the middle of the icon, drawn in device
// pixels, so it's sharp at any display scale. It's fainter when not hovered, as a tab's is.
struct CloseIconEngine : QIconEngine {
    QColor color;

    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State) override
    {
        QColor tint = color;
        tint.setAlpha(mode == QIcon::Disabled ? 80 : mode == QIcon::Active ? 230 : 170);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(tint);
        painter->translate(QRectF(rect).center());
        painter->drawPolygon(CLOSE_CROSS, 12);
        painter->restore();
    }

    // Pixmaps start transparent, at the display's scale, which Qt's own don't.
    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override
    {
        QPixmap pixmap(QSize(qRound(size.width() * scale), qRound(size.height() * scale)));
        pixmap.fill(Qt::transparent);
        pixmap.setDevicePixelRatio(scale);
        QPainter painter(&pixmap);
        paint(&painter, QRect(QPoint(0, 0), size), mode, state);
        return pixmap;
    }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    {
        return scaledPixmap(size, mode, state, 1);
    }

    QIconEngine *clone() const override
    {
        CloseIconEngine *engine = new CloseIconEngine;
        engine->color = color;
        return engine;
    }
};

struct ApplicationStyle : QProxyStyle {
    ApplicationStyle() : QProxyStyle(QStringLiteral("Fusion")) {}

    // A combo box's list opens below the box, or above it without room, rather than over it with the current item
    // on the box, so the arrow keys go down the list from the box. A tree's selected row is highlighted across,
    // indentation and arrow too.
    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget, QStyleHintReturn *returned) const override
    {
        if (hint == SH_ComboBox_Popup)
            return 0;
        if (hint == SH_ItemView_ShowDecorationSelected)
            return 1;
        return QProxyStyle::styleHint(hint, option, widget, returned);
    }

    // A tab is a faint tint over the window's color, stronger when hovered and stronger still when current, with
    // hairline edges, and the highlight color along the bottom of the active group's current tab.
    void drawControl(ControlElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget) const override
    {
        if (element != CE_TabBarTabShape || !document_tab_bar(widget)) {
            QProxyStyle::drawControl(element, option, painter, widget);
            return;
        }

        QRect tab = option->rect;
        bool selected = option->state.testFlag(State_Selected);
        bool hovered = option->state.testFlag(State_MouseOver);
        QColor tint = option->palette.color(QPalette::WindowText);
        painter->fillRect(tab, option->palette.brush(QPalette::Window));
        tint.setAlpha(selected ? 20 : hovered ? 15 : 7);
        painter->fillRect(tab, tint);
        tint.setAlpha(13);
        painter->fillRect(QRect(tab.left(), tab.top(), tab.width(), 1), tint);
        tint.setAlpha(22);
        painter->fillRect(QRect(tab.right(), tab.top(), 1, tab.height()), tint);
        painter->fillRect(QRect(tab.left(), tab.bottom(), tab.width(), 1), tint);
        if (selected && is_active_group_tab_bar(document_tab_bar(widget)))
            painter->fillRect(QRect(tab.left(), tab.bottom() - 1, tab.width() - 1, 2), option->palette.brush(QPalette::Highlight));
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget) const override
    {
        // A tree's selected row is highlighted across already, and Fusion's focus rectangle around its item would
        // draw a darker line where the item starts.
        if (element == PE_FrameFocusRect && qobject_cast<const QTreeView *>(widget))
            return;

        const QTabBar *bar = nullptr;
        if (element == PE_FrameTabBarBase || element == PE_IndicatorTabClose)
            bar = document_tab_bar(widget);

        // Hairlines along the top of the bar and under its tabs.
        if (bar && element == PE_FrameTabBarBase) {
            QColor tint = option->palette.color(QPalette::WindowText);
            tint.setAlpha(13);
            painter->fillRect(QRect(0, 0, bar->width(), 1), tint);
            tint.setAlpha(22);
            painter->fillRect(QRect(option->rect.left(), option->rect.bottom(), option->rect.width(), 1), tint);
            return;
        }

        // The close button: an × on a rounded square while hovered or pressed.
        if (bar && element == PE_IndicatorTabClose) {
            QRectF bounds(option->rect);
            bool hovered = option->state.testAnyFlags(State_MouseOver | State_Sunken);
            QColor tint = option->palette.color(QPalette::WindowText);
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(Qt::NoPen);
            if (hovered) {
                tint.setAlpha(option->state.testFlag(State_Sunken) ? 50 : 29);
                painter->setBrush(tint);
                painter->drawRoundedRect(bounds.adjusted(1, 1, -1, -1), 2, 2);
            }

            // The center can lie between device pixels, even at 100% scaling.
            tint.setAlpha(hovered || option->state.testFlag(State_Selected) ? 205 : 132);
            painter->translate(bounds.center());
            painter->setBrush(tint);
            painter->drawPolygon(CLOSE_CROSS, 12);
            painter->restore();
            return;
        }

        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    // Title bars, the output pane's and the find bar's close button, close with the tabs' ×.
    QIcon standardIcon(StandardPixmap icon, const QStyleOption *option, const QWidget *widget) const override
    {
        if (icon != SP_TitleBarCloseButton && icon != SP_DockWidgetCloseButton)
            return QProxyStyle::standardIcon(icon, option, widget);

        CloseIconEngine *engine = new CloseIconEngine;
        engine->color = (option ? option->palette : QApplication::palette()).color(QPalette::WindowText);
        return QIcon(engine);
    }

    QRect subElementRect(SubElement element, const QStyleOption *option, const QWidget *widget) const override
    {
        QRect rect = QProxyStyle::subElementRect(element, option, widget);
        if (element == SE_TabBarTabRightButton && rect.isValid() && document_tab_bar(widget))
            rect.translate(option->direction == Qt::RightToLeft ? -2 : 2, 0);
        return rect;
    }

    // Fusion insets tab labels and buttons by half of these spaces. A dock's title bar button, the output pane's
    // close button, is its 10 px framed icon and 4 px around it: 18 px square, as a tab's is.
    int pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const override
    {
        if (metric == PM_DockWidgetTitleBarButtonMargin)
            return 4;

        int size = 0;
        switch (metric) {
            case PM_TabBarTabHSpace: size = 14; break;
            case PM_TabBarTabVSpace: size = 8; break;
            case PM_TabBarBaseOverlap: size = 1; break;
            case PM_TabCloseIndicatorWidth: size = 18; break;
            case PM_TabCloseIndicatorHeight: size = 18; break;
            default: break;
        }
        if (size && document_tab_bar(widget))
            return size;

        return QProxyStyle::pixelMetric(metric, option, widget);
    }
};

// Fusion's dark colors, or a dark palette of our own where the platform can't give them.
static void use_dark_widgets(QApplication &application)
{
    application.setStyle(new ApplicationStyle);
    application.styleHints()->setColorScheme(Qt::ColorScheme::Dark);
    if (application.palette().color(QPalette::Window).lightness() >= 128) {
        QPalette palette(QColor(53, 53, 53), QColor(35, 35, 35));
        palette.setColor(QPalette::Base, QColor(27, 27, 27));
        palette.setColor(QPalette::AlternateBase, QColor(41, 41, 41));
        palette.setColor(QPalette::Highlight, QColor(48, 98, 155));
        palette.setColor(QPalette::HighlightedText, Qt::white);
        application.setPalette(palette);
    }

    // Windows' dark theme gives check boxes and radio buttons a palette made for its own style, whose base is the
    // accent color, and Fusion fills every box with the base, checked or not. They take the application's palette.
    application.setPalette(application.palette(), "QCheckBox");
    application.setPalette(application.palette(), "QRadioButton");
}

//
// The window's data.
//

static const char SAMPLE_MAIN[] = R"rs(// Edit this file, or open one of your own with Ctrl+O.
mod sample;

use sample::Entry;

fn summarize(entries: &[Entry]) -> (usize, u32) {
    let active = entries.iter().filter(|entry| entry.enabled);
    active.fold((0, 0), |(count, total), entry| {
        (count + 1, total + entry.score)
    })
}

fn main() {
    let entries = [
        Entry::new("café", 21, true),
        Entry::new("naïve", 34, false),
        Entry::new("日本語 🍦", 55, true),
    ];

    for entry in &entries {
        println!("{:>4}  {}", entry.score, entry.name);
    }

    let (count, total) = summarize(&entries);
    println!("{count} active entries, {total} points");
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn counts_only_enabled_entries() {
        let entries = [Entry::new("first", 8, true), Entry::new("second", 13, false)];
        assert_eq!(summarize(&entries), (1, 8));
    }
}
)rs";

static const char SAMPLE_MODULE[] = R"rs(#[derive(Debug)]
pub struct Entry {
    pub name: &'static str,
    pub score: u32,
    pub enabled: bool,
}

impl Entry {
    pub const fn new(name: &'static str, score: u32, enabled: bool) -> Self {
        Self { name, score, enabled }
    }
}
)rs";

static const char UTF8_BOM[] = "\xef\xbb\xbf";
static const int THEME_COUNT = int(sizeof themes / sizeof themes[0]);
static const int MINIMUM_FONT_SIZE = 9, MAXIMUM_FONT_SIZE = 36;    // in pixels
static const int MINIMUM_LINE_HEIGHT = 100, MAXIMUM_LINE_HEIGHT = 200;    // in percent of the font's line spacing

// The text appearance panel's sliders, in percent, and the settings that keep them.
struct AppearanceControl {
    const char *label;
    int TextAppearance::*value;
    int minimum, maximum;
};

static const int APPEARANCE_CONTROL_COUNT = 4;
static const AppearanceControl APPEARANCE_CONTROLS[APPEARANCE_CONTROL_COUNT] = {
    {"Stroke weight", &TextAppearance::stroke, 0, 100},
    {"Saturation", &TextAppearance::saturation, 0, 160},
    {"Brightness", &TextAppearance::brightness, 65, 135},
    {"Contrast", &TextAppearance::contrast, 65, 135},
};

// What the menu items do. Each item carries its command as its data.
enum Command {
    COMMAND_NONE,
    COMMAND_NEW_TAB, COMMAND_NEW_WINDOW, COMMAND_OPEN, COMMAND_SAVE, COMMAND_SAVE_AS, COMMAND_CLOSE_TAB, COMMAND_RUN, COMMAND_SETTINGS,
    COMMAND_EXIT,
    COMMAND_UNDO, COMMAND_REDO, COMMAND_CUT, COMMAND_COPY, COMMAND_PASTE, COMMAND_SELECT_ALL, COMMAND_TOGGLE_COMMENT,
    COMMAND_SHOW_COMPLETIONS, COMMAND_FIND, COMMAND_FIND_NEXT, COMMAND_FIND_PREVIOUS, COMMAND_REPLACE, COMMAND_REPLACE_MATCH,
    COMMAND_REPLACE_ALL, COMMAND_CLOSE_FIND,
    COMMAND_CURSOR_ABOVE, COMMAND_CURSOR_BELOW, COMMAND_CURSORS_TO_LINE_ENDS, COMMAND_NEXT_OCCURRENCE, COMMAND_ALL_OCCURRENCES,
    COMMAND_UNDO_CURSORS,
    COMMAND_ZOOM_IN, COMMAND_ZOOM_OUT, COMMAND_RESET_ZOOM, COMMAND_OUTPUT,
    COMMAND_LINE_NUMBERS, COMMAND_VIM_MODE, COMMAND_SPLIT_RIGHT, COMMAND_SPLIT_DOWN, COMMAND_MARKDOWN_PREVIEW,
};

// The settings every window shows, and the file that keeps them. current_theme is the theme the settings name. A
// window's hidden tabs take the settings up when they're next shown.
static EditorSettings editor_settings;
static const Theme *current_theme;
static fs::path settings_path;

struct PreviewPane;

// A group of tabs: a tab bar over the current tab's view, as Visual Studio Code's editor groups are. A window's
// groups are the leaves of a tree of splitters, and each tab's view is a page of one group. A group stays in its
// window; tabs move between groups and windows.
struct TabGroup : QTabWidget {
    PreviewPane *preview = nullptr;    // the Markdown preview following it, or null

    void tab_changed();
    void tab_close_requested(int index);
    bool eventFilter(QObject *object, QEvent *event) override;
};

// A Markdown preview beside a group, another leaf of the window's tree: one tab, "Preview name.md", over the preview,
// so it looks like the groups beside it. It shows the group's current tab when that's Markdown.
struct PreviewPane : QTabWidget {
    MarkdownPreview preview;
    TabGroup *followed_group = nullptr;

    void close_requested();
    void preview_scrolled(int value);
};

// A splitter between groups, whose divider is a hairline in a band wide enough to grab. Double-clicking a divider
// gives the splitter's groups equal room.
struct GroupSplitterHandle : QSplitterHandle {
    GroupSplitterHandle(Qt::Orientation orientation, QSplitter *parent) : QSplitterHandle(orientation, parent) {}
    void paintEvent(QPaintEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
};

struct GroupSplitter : QSplitter {
    QSplitterHandle *createHandle() override { return new GroupSplitterHandle(orientation(), this); }
};

// Where a dragged tab goes when the button comes up: nowhere, into a tab bar at a place, into a group, into a new
// group on a side of one, or into a new window.
enum DropTarget {
    DROP_NONE, DROP_TAB_BAR, DROP_INTO_GROUP, DROP_LEFT, DROP_RIGHT, DROP_UP, DROP_DOWN, DROP_NEW_WINDOW,
};

// The drop indicator, a child of the window transparent to the mouse, placed where a dragged tab would go: tinted over
// the group or half of the group, or a solid bar between tabs. Moving it redraws only where it was and where it goes.
struct DropOverlay : QWidget {
    bool is_bar = false;

    void paintEvent(QPaintEvent *event) override;
};

struct EditorWindow;

// The dragged tab's picture hangs this many pixels right of and below the cursor, as the system's drag pictures do.
// It mustn't be under the cursor's point: Qt's topLevelAt on Windows finds windows that are transparent to input.
static const int GHOST_OFFSET = 4;

// A tab being dragged, from the press on it until the button comes up. There's one mouse, so one drag at a time.
// The bar that was pressed keeps the mouse until the release, even outside the window, and the keyboard while
// dragging, so Escape cancels.
struct TabDragState {
    TextView *view = nullptr;    // the tab pressed, or null
    QPoint press_position;       // on the screen
    QPoint grab_offset;          // where in the tab it was pressed
    bool is_dragging = false;    // moved far enough from the press to be a drag
    QLabel *ghost = nullptr;     // the tab's picture by the cursor while dragging
    DropTarget target = DROP_NONE;
    TabGroup *target_group = nullptr;
    int target_index = 0;        // for DROP_TAB_BAR, the place in the bar
    EditorWindow *overlay_window = nullptr;    // the window showing the drop indicator
};

static TabDragState tab_drag;

struct EditorWindow : QMainWindow {
    // The central widget is the root of the groups' tree, which is never removed. Under it, a splitter always has
    // two or more children and the other orientation from its parent's. The active group is the one the menus, the
    // status bar and the find bar work on: the last one with focus.
    GroupSplitter *root_splitter = nullptr;
    TabGroup *active_group = nullptr;
    DropOverlay *drop_overlay = nullptr;     // made for the first tab dragged over the window
    QLabel *position_label = nullptr;
    QComboBox *language_picker = nullptr;
    QLabel *encoding_label = nullptr;
    QLabel *memory_label = nullptr;          // with SHOWS_MEMORY only
    int memory_timer = 0;
    QAction *line_numbers_action = nullptr;
    QAction *vim_mode_action = nullptr;

    // The find bar, made the first time it opens, and the search it runs on the current tab. The match count is kept
    // with the tab and text version it was made for, so moving the caret doesn't count again.
    QFrame *find_bar = nullptr;
    QToolButton *replace_toggle = nullptr;
    QLineEdit *find_field = nullptr;
    QLineEdit *replace_field = nullptr;
    QWidget *replace_buttons = nullptr;
    QToolButton *match_case_button = nullptr;
    QToolButton *whole_word_button = nullptr;
    QToolButton *regular_expression_button = nullptr;
    QLabel *find_count_label = nullptr;
    QRegularExpression find_expression;
    MarkdownPreview *found_preview = nullptr;    // the preview the bar searches, when Find was asked for in one
    TextView *counted_view = nullptr;
    uint32_t counted_version = 0;
    uint32_t counted_matches = 0;

    int wheel_zoom = 0;                      // how far the wheel turned toward the next zoom step, in eighths of a degree
    bool close_approved = false;             // Exit asked about every changed tab already
    QStringList dropped_paths;               // files dropped on the window, which open once the drop is done

    // The run pane, made for the first run, and the tab that run came from until the tab closes.
    RunPane *run_pane = nullptr;
    TextView *run_view = nullptr;
    QString run_path;

    void closeEvent(QCloseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;
    void timerEvent(QTimerEvent *event) override;

    // What the window's widgets tell it.
    void command_chosen(QAction *action);
    void focus_changed(QWidget *old, QWidget *now);
    void language_chosen(int row);
    void open_dropped_files();
    void run_vim_action();
    void find_query_changed();
    void replace_toggled();
};

//
// Tabs and the status bar.
//

static std::string_view byte_view(const QByteArray &bytes)
{
    return std::string_view(bytes.constData(), size_t(bytes.size()));
}

static fs::path fs_path(const QString &path)
{
    return fs::path(std::u16string_view(reinterpret_cast<const char16_t *>(path.utf16()), size_t(path.size())));
}

static TextView *active_view(const EditorWindow &window)
{
    return static_cast<TextView *>(window.active_group->currentWidget());
}

static EditorWindow &window_of(const QWidget *widget)
{
    return *static_cast<EditorWindow *>(widget->window());
}

// The group a tab's view is a page of. QTabWidget keeps its pages in a stacked widget, its child.
static TabGroup *group_of(const TextView *view)
{
    return static_cast<TabGroup *>(view->parentWidget()->parentWidget());
}

// A window's groups in the order they're on screen, left to right and top to bottom, added to groups. The tree's
// other leaves, panes that aren't tabs, are left out.
static void collect_groups(const QSplitter *splitter, std::vector<TabGroup *> &groups)
{
    for (int index = 0; index < splitter->count(); ++index) {
        QWidget *child = splitter->widget(index);
        TabGroup *group = dynamic_cast<TabGroup *>(child);
        GroupSplitter *inner = dynamic_cast<GroupSplitter *>(child);
        if (group)
            groups.push_back(group);
        else if (inner)
            collect_groups(inner, groups);
    }
}

// The style draws the current tab's highlight only in the active group, so the group the keys go to shows.
static bool is_active_group_tab_bar(const QTabBar *bar)
{
    EditorWindow *window = dynamic_cast<EditorWindow *>(bar->window());
    return !window || window->active_group == bar->parentWidget();
}

static QString tab_label(const TextView &view)
{
    QString label = view.document.name;
    label.replace(u'&', QStringLiteral("&&"));
    if (view.document.file_missing)
        label += QStringLiteral(" (deleted)");
    return view.text.modified ? QStringLiteral("* ") + label : label;
}

// The path the tab's file was opened or saved at, which runs use, or nothing for text that was never saved.
static QString saved_path(const TextView &view)
{
    return view.document.file_path.isEmpty() ? QString() : QString::fromUtf8(view.document.language_path);
}

// The tab's label and tool tip, the file's path or the tab's name, after its name, file or saved state changed.
static void update_tab_label(TextView &view)
{
    TabGroup *group = group_of(&view);
    int index = group->indexOf(&view);
    QString path = saved_path(view);
    group->setTabText(index, tab_label(view));
    group->setTabToolTip(index, path.isEmpty() ? view.document.name : QDir::toNativeSeparators(path));
}

// The text as it's saved: UTF-8, with the file's own line endings.
static QByteArray source_bytes(const TextView &view)
{
    QString text = qstring_of(std::u16string_view(view.text.units.data(), view.text.units.size()));
    if (view.document.file_format.newline == LineEnding::CRLF)
        text.replace(u'\n', QStringLiteral("\r\n"));
    else if (view.document.file_format.newline == LineEnding::CR)
        text.replace(u'\n', u'\r');
    return text.toUtf8();
}

// The caret's line and column, which change with every move of the caret.
static void update_position(EditorWindow &window)
{
    TextView *view = active_view(window);
    if (!view) {
        window.position_label->clear();
        return;
    }

    uint32_t line = caret_line(*view);
    QString position = QStringLiteral("Ln %1, Col %2").arg(line + 1).arg(view->caret - line_start(*view, line) + 1);
    if (!view->cursors.empty())
        position += QStringLiteral("  ·  %1 cursors").arg(view->cursors.size());
    if (view->vim_on)
        position += QStringLiteral("  ·  ") + qstring_of(Vim::Status(view->vim));
    window.position_label->setText(position);
}

// The caret's place, and the encoding and font size, which change only with the tab and the zoom.
static void update_status(EditorWindow &window)
{
    update_position(window);
    window.encoding_label->setText(active_view(window) ? QStringLiteral("UTF-8  ·  %1 px").arg(editor_settings.font_size) : QString());
}

// The picker shows the tab's language mode. While the tab detects its language, the first row, Auto Detect, names the
// language detected.
static void update_language_picker(EditorWindow &window)
{
    TextView *view = active_view(window);
    QString automatic = QStringLiteral("Auto Detect");
    if (view && view->document.mode == Language::Count)
        automatic = QStringLiteral("%1 (Auto)").arg(QString::fromUtf8(language_info(view->text.language).name));

    window.language_picker->setEnabled(view != nullptr);
    window.language_picker->setItemText(0, automatic);
    window.language_picker->setCurrentIndex(view ? window.language_picker->findData(int(view->document.mode)) : -1);
}

//
// The find bar, under the tabs. It searches the current tab, which highlights the matches it shows.
//

// Counting stops past this many matches, and the bar shows "999+", which keeps the count short and cheap.
static const uint32_t MAX_COUNTED_MATCHES = 999;

// Whether the bar has a search to run: it shows, and its query isn't empty and compiles.
static bool has_find_search(const EditorWindow &window)
{
    return window.find_bar && window.find_bar->isVisible() && !window.find_field->text().isEmpty() && window.find_expression.isValid();
}

// "3 of 120" when the selection is a match, or else how many there are.
static void update_find_count(EditorWindow &window)
{
    TextView *view = active_view(window);
    QLabel *label = window.find_count_label;
    label->setToolTip(QString());
    if ((!view && !window.found_preview) || window.find_field->text().isEmpty()) {
        label->setText(QStringLiteral("No results"));
        return;
    }
    if (!window.find_expression.isValid()) {
        label->setText(QStringLiteral("Invalid expression"));
        label->setToolTip(window.find_expression.errorString());
        return;
    }

    // With nothing selected the count can't change until the text does, so moving the caret doesn't count again. A
    // preview counts by searching its shown text.
    uint32_t selected_number = 0;
    bool is_counted = window.counted_view == view && window.counted_version == view->document.text_version;
    if (window.found_preview) {
        MarkdownPreview &preview = *window.found_preview;
        search_markdown(preview, window.find_expression, preview.selection_anchor, false);
        window.counted_matches = qMin(preview.search.count, MAX_COUNTED_MATCHES + 1);
        selected_number = preview.search.selected_number;
    } else if (view->caret != view->anchor || !is_counted) {
        window.counted_matches = count_matches(*view, window.find_expression, MAX_COUNTED_MATCHES + 1, selected_number);
        window.counted_view = view;
        window.counted_version = view->document.text_version;
    }

    QString count = window.counted_matches > MAX_COUNTED_MATCHES ? QStringLiteral("%1+").arg(MAX_COUNTED_MATCHES) : QString::number(window.counted_matches);
    if (!window.counted_matches)
        label->setText(QStringLiteral("No results"));
    else if (selected_number)
        label->setText(QStringLiteral("%1 of %2").arg(selected_number).arg(count));
    else
        label->setText(window.counted_matches == 1 ? QStringLiteral("1 result") : QStringLiteral("%1 results").arg(count));
}

// The active group's current tab highlights the bar's matches while it has a search, and the count follows. The
// other groups' tabs, which also show, highlight none.
static void show_find_matches(EditorWindow &window)
{
    std::vector<TabGroup *> groups;
    collect_groups(window.root_splitter, groups);
    for (TabGroup *group : groups) {
        TextView *shown = static_cast<TextView *>(group->currentWidget());
        if (shown && group != window.active_group && shown->find_expression) {
            shown->find_expression = nullptr;
            shown->viewport()->update();
        }
    }

    // A preview the bar searches highlights its matches instead of the tab.
    TextView *view = active_view(window);
    MarkdownPreview *preview = window.found_preview;
    if (preview) {
        preview->find_expression = has_find_search(window) ? &window.find_expression : nullptr;
        preview->viewport()->update();
    }
    if (view) {
        view->find_expression = has_find_search(window) && !preview ? &window.find_expression : nullptr;
        view->viewport()->update();
    }
    if (view || preview)
        update_find_count(window);
}

// A button on the bar that runs a command through command_chosen, as a menu item does.
static QToolButton *make_find_button(EditorWindow &window, const char *text, Command command, const char *tip)
{
    QToolButton *button = new QToolButton(window.find_bar);
    QAction *action = new QAction(QString::fromUtf8(text), button);
    action->setData(int(command));
    action->setToolTip(QString::fromUtf8(tip));
    button->setDefaultAction(action);
    QObject::connect(button, &QToolButton::triggered, &window, &EditorWindow::command_chosen);
    return button;
}

// An option of the bar: a button that stays down, and searches again when it changes.
static QToolButton *make_find_option(EditorWindow &window, const char *text, const char *tip)
{
    QToolButton *button = new QToolButton(window.find_bar);
    button->setText(QString::fromUtf8(text));
    button->setToolTip(QString::fromUtf8(tip));
    button->setCheckable(true);
    button->setAutoRaise(true);
    QObject::connect(button, &QToolButton::toggled, &window, &EditorWindow::find_query_changed);
    return button;
}

// How far down the find bar reaches over the view's text, in pixels from the text's top, or 0 when it's hidden.
static int find_bar_cover(const EditorWindow &window, const TextView &view)
{
    if (!window.find_bar || !window.find_bar->isVisible())
        return 0;
    return window.find_bar->geometry().bottom() + 1 - view.viewport()->mapTo(&window, QPoint(0, 0)).y();
}

// The bar sits at the top right of the active group's tab, left of where its scroll bar goes, so it stays put whether
// the tab has one or not.
static void place_find_bar(EditorWindow &window)
{
    TabGroup *group = window.active_group;
    QWidget *page = window.found_preview ? static_cast<QWidget *>(window.found_preview) : group->currentWidget();
    QRect area = page ? QRect(page->mapTo(&window, QPoint(0, 0)), page->size()) : QRect(group->mapTo(&window, QPoint(0, 0)), group->size());
    int scroll_bar_width = window.style()->pixelMetric(QStyle::PM_ScrollBarExtent);

    // The query field is 28 characters wide. In a narrow group it gives up width, down to 8, so the bar stays over
    // its group. Narrower still, the bar starts at the group's left and reaches over its scroll bar.
    int room = area.width() - scroll_bar_width;
    int character = window.find_field->fontMetrics().averageCharWidth();
    window.find_field->setMinimumWidth(character * 28);
    window.find_bar->adjustSize();
    if (window.find_bar->width() > room) {
        window.find_field->setMinimumWidth(std::max(character * 8, character * 28 - (window.find_bar->width() - room)));
        window.find_bar->adjustSize();
    }

    int x = std::max(area.left(), area.right() + 1 - scroll_bar_width - window.find_bar->width());
    window.find_bar->move(x, area.top());
    window.find_bar->raise();
}

// A framed box over the editor. Left, an arrow that shows the replace row. Row one: the query, the options, the
// count, previous, next and close. Row two: the replacement, Replace and Replace All.
static void make_find_bar(EditorWindow &window)
{
    window.find_bar = new QFrame(&window);
    window.find_bar->setFrameShape(QFrame::StyledPanel);
    window.find_bar->setAutoFillBackground(true);

    QGridLayout *grid = new QGridLayout(window.find_bar);
    grid->setContentsMargins(4, 4, 4, 4);
    grid->setHorizontalSpacing(2);
    grid->setVerticalSpacing(4);

    window.replace_toggle = new QToolButton(window.find_bar);
    window.replace_toggle->setArrowType(Qt::RightArrow);
    window.replace_toggle->setToolTip(QStringLiteral("Toggle Replace"));
    window.replace_toggle->setCheckable(true);
    window.replace_toggle->setAutoRaise(true);
    window.replace_toggle->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    QObject::connect(window.replace_toggle, &QToolButton::toggled, &window, &EditorWindow::replace_toggled);
    grid->addWidget(window.replace_toggle, 0, 0, 2, 1);

    window.find_field = new QLineEdit(window.find_bar);
    window.find_field->setPlaceholderText(QStringLiteral("Find"));
    window.find_field->installEventFilter(&window);
    QObject::connect(window.find_field, &QLineEdit::textChanged, &window, &EditorWindow::find_query_changed);
    grid->addWidget(window.find_field, 0, 1);

    window.match_case_button = make_find_option(window, "Aa", "Match Case");
    window.whole_word_button = make_find_option(window, "ab", "Whole Words");
    window.regular_expression_button = make_find_option(window, ".*", "Regular Expression");
    QFont underlined = window.whole_word_button->font();
    underlined.setUnderline(true);
    window.whole_word_button->setFont(underlined);
    grid->addWidget(window.match_case_button, 0, 2);
    grid->addWidget(window.whole_word_button, 0, 3);
    grid->addWidget(window.regular_expression_button, 0, 4);

    // The count keeps one width, so the buttons after it don't move as it changes.
    window.find_count_label = new QLabel(window.find_bar);
    window.find_count_label->setMinimumWidth(window.find_count_label->fontMetrics().horizontalAdvance(QStringLiteral("999 of 999+")));
    window.find_count_label->setAlignment(Qt::AlignCenter);
    grid->addWidget(window.find_count_label, 0, 5);

    QToolButton *previous = make_find_button(window, "Previous Match", COMMAND_FIND_PREVIOUS, "Previous Match");
    QToolButton *next = make_find_button(window, "Next Match", COMMAND_FIND_NEXT, "Next Match");
    QToolButton *close = make_find_button(window, "Close", COMMAND_CLOSE_FIND, "Close");
    previous->setArrowType(Qt::UpArrow);
    next->setArrowType(Qt::DownArrow);
    close->defaultAction()->setIcon(window.style()->standardIcon(QStyle::SP_TitleBarCloseButton));
    previous->setAutoRaise(true);
    next->setAutoRaise(true);
    close->setAutoRaise(true);
    grid->addWidget(previous, 0, 6);
    grid->addWidget(next, 0, 7);
    grid->addWidget(close, 0, 8);

    window.replace_field = new QLineEdit(window.find_bar);
    window.replace_field->setPlaceholderText(QStringLiteral("Replace"));
    window.replace_field->installEventFilter(&window);
    window.replace_field->hide();
    grid->addWidget(window.replace_field, 1, 1);

    window.replace_buttons = new QWidget(window.find_bar);
    QHBoxLayout *row = new QHBoxLayout(window.replace_buttons);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    // The two buttons fill the width of the options, count and arrows above them.
    QToolButton *replace = make_find_button(window, "Replace", COMMAND_REPLACE_MATCH, "Replace this match and find the next");
    QToolButton *replace_all = make_find_button(window, "Replace All", COMMAND_REPLACE_ALL, "Replace every match");
    replace->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    replace_all->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    row->addWidget(replace);
    row->addWidget(replace_all);
    window.replace_buttons->hide();
    grid->addWidget(window.replace_buttons, 1, 2, 1, 7);
}

// Opens the bar, with the replace row or without, on the selection when it's within one line.
static void show_find_bar(EditorWindow &window, bool with_replace)
{
    if (!window.find_bar)
        make_find_bar(window);
    window.replace_toggle->setChecked(with_replace && !window.found_preview);
    window.replace_toggle->setEnabled(!window.found_preview);
    window.find_bar->show();
    place_find_bar(window);

    // An expression search looks for the selected text as it is, so it's escaped.
    TextView *view = active_view(window);
    if (view && view->caret != view->anchor && !window.found_preview) {
        uint32_t start = selection_start(*view);
        std::u16string_view selected(view->text.units.data() + start, selection_end(*view) - start);
        QString query = qstring_of(selected);
        if (window.regular_expression_button->isChecked())
            query = QRegularExpression::escape(query);
        if (selected.find(u'\n') == std::u16string_view::npos)
            window.find_field->setText(query);
    }

    show_find_matches(window);
    window.find_field->selectAll();
    window.find_field->setFocus();
}

static void hide_find_bar(EditorWindow &window)
{
    window.find_bar->hide();
    show_find_matches(window);
    if (window.found_preview)
        window.found_preview->setFocus();
    else if (active_view(window))
        active_view(window)->setFocus();
}

// The bar searches the tab again, the preview it searched no longer highlighting its matches.
static void stop_finding_in_preview(EditorWindow &window)
{
    if (!window.found_preview)
        return;
    window.found_preview->find_expression = nullptr;
    window.found_preview->viewport()->update();
    window.found_preview = nullptr;
    if (window.replace_toggle)
        window.replace_toggle->setEnabled(true);
}

// Find Next and Find Previous. Before there is a query they open the bar.
static void find_match(EditorWindow &window, bool backwards)
{
    TextView *view = active_view(window);
    if (!view && !window.found_preview)
        return;
    if (!window.find_bar || window.find_field->text().isEmpty()) {
        show_find_bar(window, false);
        return;
    }
    if (window.found_preview) {
        if (window.find_expression.isValid())
            select_markdown_match(*window.found_preview, window.find_expression, backwards, false);
        update_find_count(window);
        return;
    }

    if (window.find_expression.isValid())
        select_match(*view, window.find_expression, backwards ? selection_start(*view) : selection_end(*view), backwards,
                     find_bar_cover(window, *view));
}

// Replace: the selection when it's a match, then the next match.
static void replace_match(EditorWindow &window)
{
    TextView *view = active_view(window);
    if (!view || !has_find_search(window) || window.found_preview)
        return;

    replace_selected_match(*view, window.find_expression, view_of(window.replace_field->text()), window.regular_expression_button->isChecked());
    select_match(*view, window.find_expression, selection_end(*view), false, find_bar_cover(window, *view));
}

// A view takes up the settings as they are now: a tab as it's shown, and the settings window's preview.
static void show_settings_in_view(TextView &view)
{
    apply_appearance(view, *current_theme, editor_settings.text_appearance);
    apply_font(view, QString::fromStdString(editor_settings.font_name), editor_settings.font_size, editor_settings.line_height);
    set_line_numbers_shown(view, editor_settings.show_line_numbers);
    apply_vim_settings(view, editor_settings.vim);
    set_vim_mode(view, editor_settings.vim_mode);
}

// The window shows the active group's current tab in its title, the language picker, and the status bar, and the
// tab takes up the find bar's search.
static void show_active_tab(EditorWindow &window)
{
    TextView *view = active_view(window);
    stop_finding_in_preview(window);
    if (window.find_bar) {
        window.counted_view = nullptr;
        show_find_matches(window);
        place_find_bar(window);
    }
    window.line_numbers_action->setChecked(editor_settings.show_line_numbers);
    window.vim_mode_action->setChecked(editor_settings.vim_mode);
    window.setWindowTitle(view ? view->document.name + QStringLiteral(" — Retina Code") : QStringLiteral("Retina Code"));
    update_language_picker(window);
    update_status(window);
}

static void follow_group(PreviewPane &pane);
static void show_view_in_preview(PreviewPane &pane, TextView &view, uint32_t changes);

// What a tab's view reports: the status bar follows the caret, the tab's label shows whether the text is saved, and
// the language picker shows the language detected.
static void view_changed(void *context, TextView &view, uint32_t changes)
{
    EditorWindow &window = *static_cast<EditorWindow *>(context);
    if (changes & VIEW_CARET_MOVED)
        update_position(window);
    if ((changes & VIEW_CARET_MOVED) && &view == active_view(window) && window.find_bar && window.find_bar->isVisible())
        update_find_count(window);
    if (changes & VIEW_MODIFIED_CHANGED)
        update_tab_label(view);
    if ((changes & VIEW_LANGUAGE_CHANGED) && &view == active_view(window))
        update_language_picker(window);
    PreviewPane *pane = group_of(&view)->preview;
    if (pane && group_of(&view)->currentWidget() == &view) {
        if (changes & VIEW_LANGUAGE_CHANGED)
            follow_group(*pane);
        show_view_in_preview(*pane, view, changes);
    }
    if (changes & VIEW_VIM_ACTION)
        QTimer::singleShot(0, &window, &EditorWindow::run_vim_action);
}

// A view in a window reports to it, and Control and the wheel over it zoom.
static void attach_view(EditorWindow &window, TextView *view)
{
    view->notify = view_changed;
    view->notify_context = &window;
    view->viewport()->installEventFilter(&window);
}

// A view goes last in a group of a window.
static void put_view_in_group(EditorWindow &window, TabGroup &group, TextView *view)
{
    attach_view(window, view);
    group.addTab(view, QString());
    update_tab_label(*view);
}

// A new tab, with a new document, last in the active group.
static TextView *add_tab(EditorWindow &window, const QString &name, const QString &text, const QString &source_path,
                         const QString &file_path)
{
    TextView *view = new TextView(name, text, source_path, *current_theme, editor_settings.font_size, editor_settings.text_appearance);
    view->document.file_path = file_path;
    put_view_in_group(window, *window.active_group, view);
    return view;
}

// Another view of a document, last in a group of a window.
static TextView *add_document_view(EditorWindow &window, TabGroup &group, TextDocument &document)
{
    TextView *view = new TextView(document, *current_theme, editor_settings.font_size, editor_settings.text_appearance);
    put_view_in_group(window, group, view);
    return view;
}

// The pane a preview is the page of. QTabWidget keeps its pages in a stacked widget, its child.
static PreviewPane *pane_of(const MarkdownPreview *preview)
{
    return static_cast<PreviewPane *>(preview->parentWidget()->parentWidget());
}

static void update_preview_label(PreviewPane &pane)
{
    QString label = QStringLiteral("Preview");
    if (pane.preview.document)
        label += u' ' + pane.preview.document->name;
    label.replace(u'&', QStringLiteral("&&"));
    pane.setTabText(0, label);
}

// Every view of a document shows its name and saved state, and every preview of it its name.
static void update_document_labels(TextDocument &document)
{
    for (TextView *view : document.views)
        update_tab_label(*view);
    for (MarkdownPreview *preview : document.previews)
        update_preview_label(*pane_of(preview));
}

// One side of a preview and its tab moving the other, which mustn't move the first back.
static bool is_syncing_scroll;

// The tab its preview follows, when it shows the preview's document, or null.
static TextView *previewed_view(const PreviewPane &pane)
{
    TextView *view = static_cast<TextView *>(pane.followed_group->currentWidget());
    return view && &view->document == pane.preview.document ? view : nullptr;
}

// A preview shows the text at the top of its tab's view, and marks the caret's line.
static void show_view_in_preview(PreviewPane &pane, TextView &view, uint32_t changes)
{
    if (&view.document != pane.preview.document)
        return;
    if ((changes & VIEW_SCROLLED) && !is_syncing_scroll) {
        is_syncing_scroll = true;
        float y = markdown_y_for_line(pane.preview, view.top_line) - css_pixels(pane.preview, MARKDOWN_TOP_PADDING);
        pane.preview.verticalScrollBar()->setValue(int(std::round(y)));
        is_syncing_scroll = false;
    }
    if (changes & VIEW_CARET_MOVED)
        set_markdown_caret_line(pane.preview, line_of_offset(view.text, view.caret));
}

// Scrolling the preview scrolls its tab to the same text, unless the preview moved itself as it placed blocks.
void PreviewPane::preview_scrolled(int value)
{
    TextView *view = previewed_view(*this);
    if (!view || is_syncing_scroll || preview.is_placing_view)
        return;
    is_syncing_scroll = true;
    set_top_line(*view, markdown_line_at_y(preview, float(value) + css_pixels(preview, MARKDOWN_TOP_PADDING)), 0);
    is_syncing_scroll = false;
}

// A preview shows its group's current tab when that's Markdown, at the tab's place, and keeps the last one when it
// isn't.
static void follow_group(PreviewPane &pane)
{
    TextView *view = static_cast<TextView *>(pane.followed_group->currentWidget());
    if (!view || view->document.text.language != Language::Markdown || &view->document == pane.preview.document)
        return;
    show_markdown_document(pane.preview, &view->document);
    update_preview_label(pane);
    show_view_in_preview(pane, *view, VIEW_SCROLLED | VIEW_CARET_MOVED);
}

// The group the menus, status bar and find bar work on. Its current tab's highlight shows.
static void set_active_group(EditorWindow &window, TabGroup *group)
{
    if (window.active_group == group)
        return;

    TabGroup *previous = window.active_group;
    window.active_group = group;
    previous->tabBar()->update();
    group->tabBar()->update();
    show_active_tab(window);
}

// Shows a tab, makes its group active and gives it focus. The tab can be in another window, which then comes to the
// front.
static void select_tab(EditorWindow &window, TextView *view)
{
    EditorWindow &owner = window_of(view);
    TabGroup *group = group_of(view);
    group->setCurrentWidget(view);
    set_active_group(owner, group);
    if (&owner != &window) {
        owner.raise();
        owner.activateWindow();
    }
    view->setFocus();
}

// Whether a tab in any window has this name.
static bool is_tab_name_taken(const QString &name)
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *window = dynamic_cast<EditorWindow *>(widget);
        if (!window)
            continue;

        std::vector<TabGroup *> groups;
        collect_groups(window->root_splitter, groups);
        for (TabGroup *group : groups) {
            for (int index = 0; index < group->count(); ++index) {
                if (static_cast<TextView *>(group->widget(index))->document.name == name)
                    return true;
            }
        }
    }

    return false;
}

// An empty tab named Untitled, or Untitled 2 and on when a tab in any window, restored ones too, has that name.
static void new_tab(EditorWindow &window)
{
    QString name = QStringLiteral("Untitled");
    for (int number = 2; is_tab_name_taken(name); number += 1)
        name = QStringLiteral("Untitled %1").arg(number);
    select_tab(window, add_tab(window, name, QString(), QString(), QString()));
}

// What a window shows when it opens with no files named.
static void load_samples(EditorWindow &window)
{
    TextView *first = add_tab(window, QStringLiteral("main.rs"), QString::fromUtf8(SAMPLE_MAIN), QString(), QString());
    add_tab(window, QStringLiteral("sample.rs"), QString::fromUtf8(SAMPLE_MODULE), QString(), QString());
    select_tab(window, first);
}

// Every window shows the settings as they are now, in every group's shown tab. Hidden tabs take them up as they're
// shown.
static void show_settings_in_every_window()
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *window = dynamic_cast<EditorWindow *>(widget);
        if (!window)
            continue;

        std::vector<TabGroup *> groups;
        collect_groups(window->root_splitter, groups);
        for (TabGroup *group : groups) {
            if (group->currentWidget())
                show_settings_in_view(*static_cast<TextView *>(group->currentWidget()));
            if (group->preview) {
                apply_markdown_style(group->preview->preview, *current_theme, editor_settings.text_appearance, editor_settings.font_size,
                                     QString::fromStdString(editor_settings.font_name));
                group->preview->preview.flashes_copies = editor_settings.vim.flash_yank;
            }
        }
        show_active_tab(*window);
    }
}

static void save_settings()
{
    editor_settings.theme_name = current_theme->name;
    write_settings(settings_path, editor_settings);
}

static void zoom(int size)
{
    size = std::clamp(size, MINIMUM_FONT_SIZE, MAXIMUM_FONT_SIZE);
    if (size == editor_settings.font_size)
        return;

    editor_settings.font_size = size;
    show_settings_in_every_window();
    save_settings();
}

// A warning in plain text, so file names show as they are.
static void show_warning(EditorWindow &window, const QString &title, const QString &text, const QString &details)
{
    QMessageBox message(QMessageBox::Warning, title, text, QMessageBox::Ok, &window);
    message.setTextFormat(Qt::PlainText);
    message.setDetailedText(details);
    message.exec();
}

//
// Files.
//

// A file's path with links resolved, so a file has one tab however it's reached.
static QString resolved_path(const QFileInfo &info)
{
    QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? info.absoluteFilePath() : canonical;
}

// The tab that has a file, in this window or another, since two tabs on one file would save over each other. Qt can
// keep the caller's spelling of a path on a volume that ignores case, so paths that differ only in case are the same
// file when the file system says so.
static TextView *tab_for_path(EditorWindow &window, const QString &path)
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *each = dynamic_cast<EditorWindow *>(widget);
        if (!each || (each != &window && !each->isVisible()))
            continue;

        std::vector<TabGroup *> groups;
        collect_groups(each->root_splitter, groups);
        for (TabGroup *group : groups) {
            for (int index = 0; index < group->count(); ++index) {
                TextView *view = static_cast<TextView *>(group->widget(index));
                if (view->document.file_path == path)
                    return view;

                if (view->document.file_path.compare(path, Qt::CaseInsensitive) == 0) {
                    std::error_code failure;
                    if (std::filesystem::equivalent(QFileInfo(path).filesystemAbsoluteFilePath(),
                                                    QFileInfo(view->document.file_path).filesystemAbsoluteFilePath(), failure))
                        return view;
                }
            }
        }
    }

    return nullptr;
}

static bool read_entire_file(const QString &path, QByteArray &bytes, QString &error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        error = file.errorString();
        return false;
    }

    return true;
}

// A UTF-8 file never has more UTF-16 units than bytes, so it decodes straight into the text. False for bytes that
// aren't UTF-8 text.
static bool decode_text(const QByteArray &bytes, QString &text, FileFormat &format)
{
    text.resize(bytes.size());
    size_t unit_count;
    if (!decode_text_file(byte_view(bytes), reinterpret_cast<char16_t *>(text.data()), unit_count, format))
        return false;

    text.truncate(qsizetype(unit_count));
    return true;
}

// Opens a file in a new tab, or finds the tab that has it. The error says why a file can't open: it's missing,
// unreadable, or not UTF-8 text.
static TextView *open_file(EditorWindow &window, const QString &path, QString &error)
{
    QFileInfo info(path);
    if (!info.isFile()) {
        error = QStringLiteral("Choose an existing file.");
        return nullptr;
    }

    QString source = info.absoluteFilePath();
    QString file_path = resolved_path(info);
    TextView *open = tab_for_path(window, file_path);
    if (open)
        return open;

    // The stamp comes first, so a write that lands during the read shows as a change at the next check.
    FileStamp stamp = read_file_stamp(fs_path(file_path));
    QByteArray bytes;
    if (!read_entire_file(source, bytes, error))
        return nullptr;
    QString text;
    FileFormat format;
    if (!decode_text(bytes, text, format)) {
        error = QStringLiteral("Choose a UTF-8 text file.");
        return nullptr;
    }

    TextView *view = add_tab(window, info.fileName(), text, source, file_path);
    view->document.file_format = format;
    view->document.file_stamp = stamp;
    return view;
}

// Opens files in tabs and selects the first. One message lists the files that couldn't open.
static void open_files(EditorWindow &window, const QStringList &paths)
{
    TextView *first = nullptr;
    QStringList errors;
    for (const QString &path : paths) {
        QString error;
        TextView *view = open_file(window, path, error);
        if (!view)
            errors.append(QStringLiteral("%1 — %2").arg(QDir::toNativeSeparators(path), error));
        else if (!first)
            first = view;
    }

    if (first)
        select_tab(window, first);
    if (errors.size() == 1)
        show_warning(window, QStringLiteral("Open Files"), errors[0], QString());
    if (errors.size() > 1)
        show_warning(window, QStringLiteral("Open Files"), QStringLiteral("Could not open %1 files.").arg(errors.size()), errors.join(u'\n'));
}

// Writes the tab's text to the file in one step, so a save that fails leaves the file as it was.
static QString write_file(const TextView &view, const QString &path)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return file.errorString();
    if (view.document.file_format.bom && file.write(UTF8_BOM, 3) != 3)
        return file.errorString();

    QByteArray bytes = source_bytes(view);
    if (file.write(bytes) != bytes.size() || !file.commit())
        return file.errorString();
    return QString();
}

// Makes the tab's text its file's again, after the file changed on disk. stamp is the file's, read before the file is.
// A file that can't be read now, while something writes or locks it, is left for the next check; one that's no
// longer text leaves the tab's text as it is, counted as modified, so Save asks before writing over it. Says whether
// the text is the file's.
static bool reload_tab(TextView &view, FileStamp stamp)
{
    QByteArray bytes;
    QString error;
    if (!read_entire_file(view.document.file_path, bytes, error))
        return false;
    QString text;
    FileFormat format;
    if (!decode_text(bytes, text, format)) {
        mark_document_modified(view.document);
        return false;
    }
    bytes.clear();

    reload_view_text(view, view_of(text));
    view.document.file_format = format;
    view.document.file_stamp = stamp;
    return true;
}

// Compares tabs' files with the versions their text came from: every tab, or the tab each window shows. Asking the
// file system about a file can take tens of microseconds (57 us measured on Windows), so only the shown tabs, each
// group's current one, are checked every second, and every tab as the editor comes to the front and as it quits. A
// tab without unsaved changes takes up a changed file, as Visual Studio Code does, unless text is being composed or a
// Vim change is open, which the next check waits out. A tab with unsaved changes is left for Save to ask about. A
// missing file marks its tab deleted, and the text counts as unsaved until the file comes back.
static void check_files_on_disk(bool every_tab)
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *window = dynamic_cast<EditorWindow *>(widget);
        if (!window || !window->isVisible())
            continue;

        std::vector<TabGroup *> groups;
        collect_groups(window->root_splitter, groups);
        for (TabGroup *group : groups) {
            int first = every_tab ? 0 : group->currentIndex();
            int end = every_tab ? group->count() : first + 1;
            for (int index = std::max(first, 0); index < end; ++index) {
                TextView &view = *static_cast<TextView *>(group->widget(index));
                if (view.document.file_path.isEmpty())
                    continue;

                FileStamp stamp = read_file_stamp(fs_path(view.document.file_path));
                bool is_missing = stamp.size < 0;
                if (is_missing != view.document.file_missing) {
                    view.document.file_missing = is_missing;
                    update_document_labels(view.document);
                }

                bool is_busy = view.preedit_position >= 0 || (view.vim_on && view.vim.change);
                if (!is_missing && !view.text.modified && !is_busy && !is_same_file_stamp(stamp, view.document.file_stamp))
                    reload_tab(view, stamp);
            }
        }
    }
}

// The file changed on disk since the tab's text last matched it, and the text has changes of its own. Overwrite
// writes them over the file. Revert takes the file's version, with the changes one Undo away. Says whether to go on
// saving.
static bool confirm_overwrite_changed_file(EditorWindow &window, TextView &view, FileStamp stamp)
{
    QMessageBox message(QMessageBox::Warning, QStringLiteral("File Changed on Disk"),
                        QStringLiteral("%1 changed on disk since it was opened or saved.").arg(view.document.name), QMessageBox::Cancel, &window);
    message.setTextFormat(Qt::PlainText);
    message.setInformativeText(QStringLiteral("Overwrite it with your changes, or revert to the file on disk? After a revert, Undo brings your changes back."));
    QPushButton *overwrite = message.addButton(QStringLiteral("Overwrite"), QMessageBox::AcceptRole);
    QPushButton *revert = message.addButton(QStringLiteral("Revert"), QMessageBox::DestructiveRole);
    message.exec();

    if (message.clickedButton() == revert && !reload_tab(view, stamp))
        show_warning(window, QStringLiteral("Could Not Revert"), QStringLiteral("%1 can't be read as UTF-8 text right now.").arg(view.document.name), QString());
    return message.clickedButton() == overwrite;
}

static bool save_tab(EditorWindow &window, TextView *view, bool choose_path);

static bool save_new_document(TextView &view)
{
    return save_tab(window_of(&view), &view, true);
}

// Saves the tab to its file, or to a file the user picks for Save As or when it has none. A deleted file is written
// again. Says whether it saved.
static bool save_tab(EditorWindow &window, TextView *view, bool choose_path)
{
    if (!view)
        return false;
    choose_path = choose_path || view->document.file_path.isEmpty();
    if (!choose_path && !view->text.modified && !view->document.file_missing)
        return true;

    if (!choose_path) {
        FileStamp stamp = read_file_stamp(fs_path(view->document.file_path));
        if (stamp.size >= 0 && !is_same_file_stamp(stamp, view->document.file_stamp) && !confirm_overwrite_changed_file(window, *view, stamp))
            return false;
    }

    QString path = view->document.file_path;
    if (choose_path) {
        QString suggested = saved_path(*view);
        if (suggested.isEmpty()) {
            QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
            QDir folder(!documents.isEmpty() && QDir(documents).exists() ? documents : QDir::homePath());
            suggested = folder.filePath(view->document.name);
        }
        path = QFileDialog::getSaveFileName(&window, QStringLiteral("Save As"), suggested);
        if (path.isEmpty())
            return false;
    }

    QFileInfo info(path);
    QString destination = resolved_path(info);
    TextView *other = choose_path ? tab_for_path(window, destination) : nullptr;
    if (other && &other->document != &view->document) {
        show_warning(window, QStringLiteral("Could Not Save"),
                     QStringLiteral("%1 — This file is open in another tab.").arg(QDir::toNativeSeparators(path)), QString());
        return false;
    }

    QString error = write_file(*view, destination);
    if (!error.isEmpty()) {
        show_warning(window, QStringLiteral("Could Not Save"), QStringLiteral("%1 — %2").arg(QDir::toNativeSeparators(path), error), QString());
        return false;
    }

    // After Save As the tab takes the file's name and path, and detects its language again from the new name.
    if (choose_path) {
        info.refresh();
        view->document.name = info.fileName();
        view->document.file_path = resolved_path(info);
        view->document.language_path = QDir::fromNativeSeparators(info.absoluteFilePath()).toUtf8();
        view->document.detects_from_text = detect_language(byte_view(view->document.language_path)) == Language::Plain;
        if (view->document.mode == Language::Count)
            set_document_language(view->document, detect_document_language(view->document));
    }

    view->document.file_stamp = read_file_stamp(fs_path(view->document.file_path));
    view->document.file_missing = false;
    mark_document_saved(view->document);
    update_document_labels(view->document);
    if (view == active_view(window))
        show_active_tab(window);
    return true;
}

//
// The session: every window and tab, kept in the program's data folder, so quitting never asks and never loses work.
//

// session_path is session.ini, which lists the windows and their tabs. Text that isn't in a file, unsaved changes or
// text never saved, is in drafts_folder as <draft number>.txt. Both are empty unless this process owns the session,
// which one process at a time does. The others ask about changed tabs as they quit.
static QString session_path;
static QString drafts_folder;
static std::string written_session;             // session.ini as last written
static std::vector<uint32_t> written_drafts;    // the drafts it names, and at first every draft file found
static uint32_t next_draft_number = 1;
static uint32_t session_version_total;          // the tabs' text versions added up, when the session was last looked at
static bool session_ended;                      // the program is quitting, with the session written as it stays

static const char *const LINE_ENDING_NAMES[] = {"lf", "crlf", "cr"};    // by LineEnding

static QString draft_path(uint32_t number)
{
    return drafts_folder + QString::number(number) + QStringLiteral(".txt");
}

// Takes the session in a data folder, and numbers new drafts after the ones there.
static void start_session(const QString &data_folder)
{
    session_path = data_folder + QStringLiteral("/session.ini");
    drafts_folder = data_folder + QStringLiteral("/drafts/");
    QDir().mkpath(drafts_folder);

    QStringList names = QDir(drafts_folder).entryList({QStringLiteral("*.txt")}, QDir::Files);
    for (const QString &name : names) {
        bool is_number;
        uint32_t number = name.chopped(4).toUInt(&is_number);
        if (is_number) {
            written_drafts.push_back(number);
            next_draft_number = std::max(next_draft_number, number + 1);
        }
    }
}

// Writes the document's text to its draft in one step, so a write that fails leaves the draft as it was.
static bool write_draft(TextDocument &document)
{
    QByteArray bytes = QStringView(document.text.units.data(), qsizetype(document.text.units.size())).toUtf8();
    QSaveFile file(draft_path(document.draft_number));
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return false;

    document.draft_text_version = document.text_version;
    return true;
}

// What write_session gathers as it goes through the windows: session.ini's text, the drafts it names, the drafts to
// write, and the text versions of the tabs with drafts added up.
struct SessionWriting {
    std::string text;
    std::vector<uint32_t> drafts;
    std::vector<TextDocument *> stale_drafts;
    uint32_t version_total = 0;
};

// A tab's fields, ending with its tab line. Each view of a document is a tab, with the document's draft.
static void write_session_tab(SessionWriting &writing, TextView &view, bool is_current)
{
    // Text that isn't in its file has a draft, whose text versions count toward the wait for typing. A new draft
    // takes a number, and a version the text isn't at, so it's written. A document's other views find it counted.
    TextDocument &document = view.document;
    if (!document.file_path.isEmpty() && !document.text.modified && !document.file_missing) {
        document.draft_number = 0;
    } else {
        if (!document.draft_number) {
            document.draft_number = next_draft_number;
            document.draft_text_version = document.text_version - 1;
            next_draft_number += 1;
        }

        bool is_counted = false;
        for (uint32_t draft : writing.drafts)
            is_counted = is_counted || draft == document.draft_number;
        if (!is_counted) {
            if (document.draft_text_version != document.text_version)
                writing.stale_drafts.push_back(&document);
            writing.drafts.push_back(document.draft_number);
            writing.version_total += document.text_version;
        }
    }

    char fields[320];
    std::snprintf(fields, sizeof fields,
                  "draft = %u\nmodified = %s\nline_ending = %s\nbom = %s\nfile_time = %lld\nfile_size = %lld\n"
                  "caret = %u\nanchor = %u\ntop_line = %u\ncurrent = %s\n",
                  document.draft_number, document.text.modified ? "true" : "false", LINE_ENDING_NAMES[int(document.file_format.newline)],
                  document.file_format.bom ? "true" : "false", (long long)document.file_stamp.write_time, (long long)document.file_stamp.size,
                  view.caret, view.anchor, view.top_line, is_current ? "true" : "false");
    writing.text += fields;
    if (!document.file_path.isEmpty()) {
        writing.text += "file = ";
        writing.text += document.language_path.constData();
        writing.text += '\n';
    }
    if (document.mode != Language::Count) {
        writing.text += "language = ";
        writing.text += language_info(document.mode).name;
        writing.text += '\n';
    }
    writing.text += "tab = ";
    writing.text += document.name.toUtf8().constData();
    writing.text += '\n';
}

// A splitter's line, its orientation and its children's sizes, then its children in order, then an end line. A group
// is a group line, "active" for the window's active group, then its tabs.
static void write_session_splitter(SessionWriting &writing, const EditorWindow &window, const QSplitter *splitter)
{
    writing.text += splitter->orientation() == Qt::Horizontal ? "split = horizontal" : "split = vertical";
    QList<int> sizes = splitter->sizes();
    for (int size : sizes)
        writing.text += ' ' + std::to_string(size);
    writing.text += '\n';

    for (int child = 0; child < splitter->count(); ++child) {
        TabGroup *group = dynamic_cast<TabGroup *>(splitter->widget(child));
        GroupSplitter *inner = dynamic_cast<GroupSplitter *>(splitter->widget(child));
        PreviewPane *pane = dynamic_cast<PreviewPane *>(splitter->widget(child));
        if (inner)
            write_session_splitter(writing, window, inner);
        if (pane) {
            std::vector<TabGroup *> groups;
            collect_groups(window.root_splitter, groups);
            size_t number = 0;
            while (number < groups.size() && groups[number] != pane->followed_group)
                number += 1;
            writing.text += "preview = " + std::to_string(number) + '\n';
        }
        if (!group)
            continue;

        writing.text += group == window.active_group ? "group = active\n" : "group =\n";
        for (int index = 0; index < group->count(); ++index)
            write_session_tab(writing, *static_cast<TextView *>(group->widget(index)), index == group->currentIndex());
    }

    writing.text += "end =\n";
}

// Writes the drafts whose text changed, then session.ini if it changed, then deletes the drafts it no longer names.
// Drafts go first, so session.ini never names one that isn't there. Says whether the session is written, which it
// can't be without one. With when_idle, it writes nothing while text keeps changing from one call to the next, so
// typing into a large file doesn't write it over and over, and only a failed write returns false.
static bool write_session(bool when_idle)
{
    if (session_path.isEmpty())
        return false;
    if (session_ended)
        return true;

    // The windows, the active one last so it opens on top.
    std::vector<EditorWindow *> windows;
    EditorWindow *active = dynamic_cast<EditorWindow *>(QApplication::activeWindow());
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *window = dynamic_cast<EditorWindow *>(widget);
        if (window && window != active && window->isVisible())
            windows.push_back(window);
    }
    if (active && active->isVisible())
        windows.push_back(active);

    SessionWriting writing;
    for (EditorWindow *window : windows) {
        writing.text += "window = ";
        writing.text += window->saveGeometry().toHex().constData();
        writing.text += '\n';
        write_session_splitter(writing, *window, window->root_splitter);
    }

    // Text that changed since the last look is still being typed, so it waits.
    bool text_changed = writing.version_total != session_version_total;
    session_version_total = writing.version_total;
    if (when_idle && text_changed)
        return true;

    for (TextDocument *document : writing.stale_drafts) {
        if (!write_draft(*document))
            return false;
    }
    if (writing.text == written_session)
        return true;

    QSaveFile file(session_path);
    if (!file.open(QIODevice::WriteOnly) || file.write(writing.text.data(), qint64(writing.text.size())) != qint64(writing.text.size()) ||
        !file.commit())
        return false;

    // The drafts session.ini no longer names go: their tabs were saved or closed.
    for (uint32_t number : written_drafts) {
        bool is_named = false;
        for (uint32_t draft : writing.drafts)
            is_named = is_named || draft == number;
        if (!is_named)
            QFile::remove(draft_path(number));
    }
    written_session = writing.text;
    written_drafts = writing.drafts;
    return true;
}

// Every second: the shown tabs' files while the editor is in front, and the session.
static void check_files_and_write_session()
{
    if (QGuiApplication::applicationState() == Qt::ApplicationActive)
        check_files_on_disk(false);
    write_session(true);
}

// Coming to the front, the editor takes up at once what changed on disk while it was behind.
static void application_state_changed(Qt::ApplicationState state)
{
    if (state == Qt::ApplicationActive)
        check_files_on_disk(true);
}

// The program is quitting: the session is written now and stays as it is. Says whether it was, which it can't be
// without a session.
static bool end_session()
{
    // A file deleted behind a tab nobody looked at leaves the text as the only copy, which the session keeps.
    if (!session_path.isEmpty() && !session_ended)
        check_files_on_disk(true);
    session_ended = write_session(false);
    return session_ended;
}

// Asks whether to save a tab's changes before it closes. Says whether it may close.
static bool confirm_close_tab(EditorWindow &window, TextView *view)
{
    if (!view->text.modified && !view->document.file_missing)
        return true;

    QString question = view->text.modified ? QStringLiteral("Save changes to %1?") : QStringLiteral("%1 was deleted on disk. Save it?");
    QMessageBox::StandardButton choice = QMessageBox::question(&window, QStringLiteral("Unsaved Changes"), question.arg(view->document.name),
                                                               QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                                                               QMessageBox::Cancel);
    if (choice == QMessageBox::Save)
        return save_tab(window, view, false);
    return choice == QMessageBox::Discard;
}

// Asks about the changed documents a closing window takes with it, or when quitting, the changed documents of every
// window, as each window is asked in turn. A document is asked about once, at its first view, and not while a view of
// it stays open in another window. Says whether the window may close.
static bool confirm_close(EditorWindow &window, bool is_quitting)
{
    std::vector<TabGroup *> groups;
    collect_groups(window.root_splitter, groups);
    for (TabGroup *group : groups) {
        for (int index = 0; index < group->count(); ++index) {
            TextView *view = static_cast<TextView *>(group->widget(index));
            bool is_last_view = true;
            for (TextView *other : view->document.views)
                is_last_view = is_last_view && (is_quitting || &window_of(other) == &window);
            if (is_last_view && view == view->document.views[0] && !confirm_close_tab(window, view))
                return false;
        }
    }

    return true;
}

//
// Groups: the splits of a window's tabs.
//

static TabGroup *make_group(EditorWindow &window)
{
    TabGroup *group = new TabGroup;
    group->setDocumentMode(true);
    group->setTabsClosable(true);
    group->setElideMode(Qt::ElideMiddle);
    group->tabBar()->installEventFilter(group);
    // The find bar follows the active group as it moves and resizes.
    group->installEventFilter(&window);
    QObject::connect(group, &QTabWidget::currentChanged, group, &TabGroup::tab_changed);
    QObject::connect(group, &QTabWidget::tabCloseRequested, group, &TabGroup::tab_close_requested);
    return group;
}

static GroupSplitter *make_splitter(Qt::Orientation orientation)
{
    GroupSplitter *splitter = new GroupSplitter;
    splitter->setOrientation(orientation);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(4);
    return splitter;
}

// Puts a pane beside a leaf of the tree, a group or a pane that isn't tabs, after it (right or below) or before it,
// splitting its room in half. A splitter of the other orientation takes the leaf's place when its own runs the wrong
// way, so splitters alternate.
static void put_beside_leaf(QWidget *leaf, QWidget *added, Qt::Orientation orientation, bool after)
{
    QSplitter *parent = static_cast<QSplitter *>(leaf->parentWidget());
    int index = parent->indexOf(leaf);
    QList<int> sizes = parent->sizes();

    // The root with one leaf can turn either way.
    if (parent->count() == 1)
        parent->setOrientation(orientation);

    if (parent->orientation() == orientation) {
        int half = sizes[index] / 2;
        sizes[index] -= half;
        sizes.insert(after ? index + 1 : index, half);
        parent->insertWidget(after ? index + 1 : index, added);
        parent->setSizes(sizes);
        return;
    }

    GroupSplitter *splitter = make_splitter(orientation);
    parent->replaceWidget(index, splitter);
    splitter->addWidget(after ? leaf : added);
    splitter->addWidget(after ? added : leaf);
    leaf->show();
    parent->setSizes(sizes);
    splitter->setSizes({1, 1});
}

// A new, empty group beside a group.
static TabGroup *split_group(EditorWindow &window, TabGroup *group, Qt::Orientation orientation, bool after)
{
    TabGroup *added = make_group(window);
    put_beside_leaf(group, added, orientation, after);
    return added;
}

// Removes a leaf of the tree, a group or a pane that isn't tabs, and deletes it once its events are done. A splitter
// left with one child gives its room to that child. When that child is a splitter, it runs the way the splitter's
// parent does, so its children join the parent's.
static void remove_leaf(EditorWindow &window, QWidget *leaf)
{
    QSplitter *parent = static_cast<QSplitter *>(leaf->parentWidget());
    int index = parent->indexOf(leaf);
    QList<int> sizes = parent->sizes();
    sizes.removeAt(index);
    leaf->hide();
    leaf->setParent(nullptr);
    leaf->deleteLater();
    parent->setSizes(sizes);

    if (parent->count() > 1)
        return;

    QWidget *only = parent->widget(0);
    QSplitter *only_splitter = dynamic_cast<GroupSplitter *>(only);
    if (parent == window.root_splitter) {
        if (!only_splitter)
            return;

        // The root takes its only splitter's orientation and children.
        QList<int> inner_sizes = only_splitter->sizes();
        parent->setOrientation(only_splitter->orientation());
        while (only_splitter->count())
            parent->addWidget(only_splitter->widget(0));
        delete only_splitter;
        parent->setSizes(inner_sizes);
        return;
    }

    QSplitter *grandparent = static_cast<QSplitter *>(parent->parentWidget());
    int place = grandparent->indexOf(parent);
    QList<int> outer_sizes = grandparent->sizes();
    if (!only_splitter) {
        grandparent->replaceWidget(place, only);
        only->show();
        delete parent;
        grandparent->setSizes(outer_sizes);
        return;
    }

    // The children share the room the splitter had, as they shared it inside.
    QList<int> inner_sizes = only_splitter->sizes();
    int room = outer_sizes[place], inner_total = 0;
    for (int size : inner_sizes)
        inner_total += size;
    outer_sizes.removeAt(place);
    for (int child = 0; child < inner_sizes.size(); ++child) {
        outer_sizes.insert(place + child, inner_total ? room * inner_sizes[child] / inner_total : room / int(inner_sizes.size()));
        grandparent->insertWidget(place + child, only_splitter->widget(0));
    }
    delete parent;
    grandparent->setSizes(outer_sizes);
}

// Closes a preview. Its document lets go of it at once, and the pane goes once its events are done.
static void close_preview(EditorWindow &window, PreviewPane &pane)
{
    if (window.found_preview == &pane.preview)
        stop_finding_in_preview(window);
    pane.followed_group->preview = nullptr;
    show_markdown_document(pane.preview, nullptr);
    remove_leaf(window, &pane);
}

// A link in a preview to a file: a path relative to the folder of the document it shows, opened in the group the
// preview follows. A fragment L12 puts the caret at the start of line 12; another names a heading in the Markdown file,
// which the preview then shows.
static void open_markdown_file_link(MarkdownPreview &preview, const QString &path, const QString &fragment)
{
    PreviewPane *pane = pane_of(&preview);
    if (!preview.document || path.isEmpty() || (preview.document->file_path.isEmpty() && QDir::isRelativePath(path)))
        return;
    QString folder = QFileInfo(preview.document->file_path).absolutePath();
    EditorWindow &window = window_of(pane);
    set_active_group(window, pane->followed_group);
    open_files(window, QStringList{QDir(folder).absoluteFilePath(path)});

    TextView *view = active_view(window);
    bool is_number = false;
    uint32_t line = fragment.startsWith(u'L') ? fragment.mid(1).toUInt(&is_number) : 0;
    if (!view || fragment.isEmpty())
        return;
    if (is_number && line > 0) {
        uint32_t start = line_start(*view, qMin(line, line_count(*view)) - 1);
        set_selection(*view, start, start);
    } else if (pane->preview.document == &view->document) {
        scroll_to_markdown_anchor(pane->preview, QUrl::fromPercentEncoding(fragment.toUtf8()));
    }
}

static void link_preview(PreviewPane &pane, TabGroup &group)
{
    pane.followed_group = &group;
    group.preview = &pane;
    follow_group(pane);
}

// Removes an empty group, which mustn't be the window's last. The group after it on screen, or before it when it's
// the last on screen, becomes active if it was, and takes its preview unless it has its own.
static void remove_group(EditorWindow &window, TabGroup *group)
{
    std::vector<TabGroup *> groups;
    collect_groups(window.root_splitter, groups);
    size_t screen_index = 0;
    while (groups[screen_index] != group)
        screen_index += 1;
    TabGroup *neighbor = screen_index + 1 < groups.size() ? groups[screen_index + 1] : groups[screen_index - 1];

    PreviewPane *pane = group->preview;
    if (pane && neighbor->preview)
        close_preview(window, *pane);
    else if (pane)
        link_preview(*pane, *neighbor);

    remove_leaf(window, group);
    if (window.active_group == group) {
        window.active_group = neighbor;
        neighbor->tabBar()->update();
        show_active_tab(window);
    }
}

// A preview pane, not yet following a group, in the editor's settings. The window hears its double-clicks and Control
// with the wheel.
static PreviewPane *make_preview_pane(EditorWindow &window)
{
    PreviewPane *pane = new PreviewPane;
    pane->setDocumentMode(true);
    pane->setTabsClosable(true);
    pane->setElideMode(Qt::ElideMiddle);
    pane->addTab(&pane->preview, QString());
    QObject::connect(pane, &QTabWidget::tabCloseRequested, pane, &PreviewPane::close_requested);
    QObject::connect(pane->preview.verticalScrollBar(), &QScrollBar::valueChanged, pane, &PreviewPane::preview_scrolled);
    pane->preview.viewport()->installEventFilter(&window);
    apply_markdown_style(pane->preview, *current_theme, editor_settings.text_appearance, editor_settings.font_size,
                         QString::fromStdString(editor_settings.font_name));
    pane->preview.flashes_copies = editor_settings.vim.flash_yank;
    update_preview_label(*pane);
    return pane;
}

// Ctrl+K V: a preview right of the active group showing its Markdown tab, or when the group has a preview, closing it.
// The tab keeps focus. Splitters made or closed around its group move focus away, so it's given back.
static void toggle_markdown_preview(EditorWindow &window)
{
    TabGroup *group = window.active_group;
    TextView *view = active_view(window);
    if (group->preview) {
        close_preview(window, *group->preview);
        if (view)
            select_tab(window, view);
        return;
    }
    if (!view || view->document.text.language != Language::Markdown)
        return;

    PreviewPane *pane = make_preview_pane(window);
    put_beside_leaf(group, pane, Qt::Horizontal, true);
    link_preview(*pane, *group);
    select_tab(window, view);
}

// The close button: the group the preview followed takes focus.
void PreviewPane::close_requested()
{
    EditorWindow &window = window_of(this);
    TabGroup *group = followed_group;
    close_preview(window, *this);
    if (group->currentWidget())
        select_tab(window, static_cast<TextView *>(group->currentWidget()));
}

// A window keeps one group at least, beside any panes that aren't tabs.
static bool is_last_group(const EditorWindow &window)
{
    std::vector<TabGroup *> groups;
    collect_groups(window.root_splitter, groups);
    return groups.size() == 1;
}

// Takes a tab's view out of its group, which closes when it's left empty, unless it's the window's only group.
static void take_tab(EditorWindow &window, TextView *view)
{
    TabGroup *group = group_of(view);
    group->removeTab(group->indexOf(view));
    if (group->count() == 0 && !is_last_group(window))
        remove_group(window, group);
}

static void close_tab(EditorWindow &window, TextView *view, bool ask);

// The window stops pointing at a tab that's closing or leaving it: the tab its run came from, and the tab the find
// bar counted.
static void forget_tab(EditorWindow &window, const TextView *view)
{
    if (window.run_view == view)
        window.run_view = nullptr;
    if (window.counted_view == view)
        window.counted_view = nullptr;
}

// Moves a tab into a group at an index in its tab bar as it is now, as that group's current tab, with focus. A tab
// from another window leaves that window's run and find bar behind, and reports to its new window.
static void move_tab(TextView *view, TabGroup *group, int index)
{
    EditorWindow &from = window_of(view), &to = window_of(group);
    TabGroup *source = group_of(view);
    if (source == group && index > group->indexOf(view))
        index -= 1;

    // A group shows a document once. Moved into a group that shows its document already, a view closes, and the one
    // there shows instead, as in Visual Studio Code.
    for (int each = 0; each < group->count(); ++each) {
        TextView *there = static_cast<TextView *>(group->widget(each));
        if (there != view && &there->document == &view->document) {
            close_tab(from, view, false);
            select_tab(to, there);
            return;
        }
    }

    take_tab(from, view);
    if (&from != &to) {
        forget_tab(from, view);
        view->find_expression = nullptr;
        view->viewport()->removeEventFilter(&from);
        attach_view(to, view);
    }

    group->insertTab(index, view, QString());
    update_tab_label(*view);
    group->setCurrentWidget(view);
    set_active_group(to, group);
    view->setFocus();
}

// Split Right and Split Down, Visual Studio Code's Split Editor: a new group beside the active one shows the current
// tab's document in a second view, at the same place.
static void split_active_group(EditorWindow &window, Qt::Orientation orientation)
{
    TextView *view = active_view(window);
    if (!view)
        return;

    TabGroup *group = split_group(window, window.active_group, orientation, true);
    TextView *copy = add_document_view(window, *group, view->document);
    set_selection(*copy, view->anchor, view->caret);
    set_top_line(*copy, view->top_line, 0);
    select_tab(window, copy);
}

// Closes a tab, after asking about its changes unless ask is false or another view of its document stays open. Focus
// stays in the window's tabs.
static void close_tab(EditorWindow &window, TextView *view, bool ask)
{
    if (ask && view->document.views.size() == 1 && !confirm_close_tab(window, view))
        return;

    forget_tab(window, view);
    bool had_focus = view->hasFocus();
    take_tab(window, view);
    delete view;
    if (had_focus && active_view(window))
        active_view(window)->setFocus();
}

// Exit: the session keeps every tab as it is. Without one, every window asks about its changed tabs, this one first,
// and a Cancel anywhere keeps them all open.
static void quit_application(EditorWindow &window)
{
    std::vector<EditorWindow *> windows;
    windows.push_back(&window);
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *other = dynamic_cast<EditorWindow *>(widget);
        if (other && other != &window && other->isVisible())
            windows.push_back(other);
    }

    if (!end_session()) {
        for (EditorWindow *each : windows) {
            if (!confirm_close(*each, true))
                return;
        }
    }
    for (EditorWindow *each : windows) {
        each->close_approved = true;
        each->close();
    }
}

//
// Themes and text appearance.
//

// The theme with this name, or Monokai.
static const Theme &find_theme(std::string_view name)
{
    const Theme *monokai = &themes[0];
    for (const Theme &theme : themes) {
        if (name == theme.name)
            return theme;
        if (std::string_view(theme.name) == "Monokai")
            monokai = &theme;
    }

    return *monokai;
}

//
// The settings window.
//

// A page of the settings window: the sidebar group it's under, its name, and other words the search finds it by.
struct SettingsPage {
    const char *group;
    const char *title;
    const char *keywords;
};

static const int SETTINGS_PAGE_COUNT = 6;
static const SettingsPage SETTINGS_PAGES[SETTINGS_PAGE_COUNT] = {
    {"Appearance", "Color Theme", "theme color colour scheme dark light"},
    {"Appearance", "Text Rendering", "stroke weight saturation brightness contrast"},
    {"Editor", "General", "line numbers gutter"},
    {"Editor", "Font", "font family typeface size line height spacing monospaced"},
    {"Vim", "General", "vim mode search ignore case smart case highlight matches incremental clipboard yank flash relative line numbers"},
    {"Vim", "Control Keys", "ctrl control keys shortcuts handle"},
};

// Vim's on-or-off settings, on the Vim page in their groups. Each tip names Vim's own option.
struct VimOption {
    const char *group;
    const char *label;
    bool VimSettings::*value;
    const char *tip;
};

static const int VIM_OPTION_COUNT = 7;
static const VimOption VIM_OPTIONS[VIM_OPTION_COUNT] = {
    {"Search", "&Ignore case", &VimSettings::ignore_case, "Searches match capital and small letters alike (ignorecase)."},
    {"Search", "S&mart case", &VimSettings::smart_case, "With Ignore case, a search with a capital letter in it matches case (smartcase)."},
    {"Search", "&Highlight matches", &VimSettings::highlight_search, "Every match of the last search shows (hlsearch)."},
    {"Search", "Search as you &type", &VimSettings::incremental_search, "The next match shows while the search is typed (incsearch)."},
    {"Editing", "Use the system &clipboard", &VimSettings::system_clipboard,
     "Yanks, deletes and puts without a register name use the clipboard, as the + register does (clipboard=unnamedplus)."},
    {"Editing", "&Flash copied text", &VimSettings::flash_yank, "Copied and yanked text flashes as it's copied, in the editor and the Markdown preview."},
    {"Display", "&Relative line numbers", &VimSettings::relative_line_numbers,
     "Line numbers count up and down from the caret's line, which shows its own (relativenumber)."},
};

// A search field over a tree of the pages by group on the left; the page on the right under its name, with a preview
// of the editor under it; and OK, Cancel and Apply. Every change shows at once in the preview and in every window;
// Apply and OK keep the changes in settings.ini, and Cancel or closing the window puts back the kept settings. The
// window is application-modal, so nothing else changes the settings while it's open, and it lives only while it's
// open.
struct SettingsWindow : QDialog {
    QTreeWidget *page_tree = nullptr;
    QTreeWidgetItem *page_items[SETTINGS_PAGE_COUNT] = {};
    QStackedWidget *pages = nullptr;
    QLabel *page_heading = nullptr;

    QComboBox *theme_picker = nullptr;
    int previewed_theme = -1;    // the theme the open list's highlighted row shows, or -1
    QFontComboBox *font_picker = nullptr;
    QCheckBox *monospaced_box = nullptr;
    QSpinBox *font_size_box = nullptr;
    QDoubleSpinBox *line_height_box = nullptr;
    QSlider *appearance_sliders[APPEARANCE_CONTROL_COUNT] = {};
    QLabel *appearance_numbers[APPEARANCE_CONTROL_COUNT] = {};
    QCheckBox *line_numbers_box = nullptr;
    QCheckBox *vim_mode_box = nullptr;
    QCheckBox *vim_option_boxes[VIM_OPTION_COUNT] = {};
    QTreeWidget *control_key_table = nullptr;
    TextView *preview = nullptr;
    QPushButton *apply_button = nullptr;

    // The settings in settings.ini, as the window opened or at the last Apply.
    EditorSettings kept_settings;
    const Theme *kept_theme = nullptr;

    // Shows changes in every window a moment after the controls change, so a dragged slider restyles every tab at
    // most once in 40 ms. The preview shows them at once.
    int show_timer = 0;

    explicit SettingsWindow(QWidget *parent) : QDialog(parent) {}
    void accept() override;
    void reject() override;
    void timerEvent(QTimerEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;

    void page_chosen(QTreeWidgetItem *item);
    void search_changed(const QString &text);
    void controls_changed();
    void theme_highlighted(int row);
    void end_theme_preview();
    void font_chosen();
    void monospaced_toggled(bool only_monospaced);
    void reset_text_rendering();
    void apply_settings();
};

// A page, laid out from the top.
static QVBoxLayout *add_settings_page(QStackedWidget *pages)
{
    QWidget *page = new QWidget;
    pages->addWidget(page);
    QVBoxLayout *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    return layout;
}

// A group box holding a form whose fields keep their own width, as a page's part.
static QFormLayout *add_settings_group(QVBoxLayout *page, const char *title)
{
    QGroupBox *group = new QGroupBox(QString::fromLatin1(title));
    page->addWidget(group);
    QFormLayout *form = new QFormLayout(group);
    form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
    return form;
}

static void show_settings_window(EditorWindow &window)
{
    SettingsWindow *settings = new SettingsWindow(&window);
    settings->setAttribute(Qt::WA_DeleteOnClose);
    settings->setWindowModality(Qt::ApplicationModal);
    settings->setWindowTitle(QStringLiteral("Settings"));
    settings->kept_settings = editor_settings;
    settings->kept_theme = current_theme;

    // The pages, in SETTINGS_PAGES's order.
    QStackedWidget *pages = new QStackedWidget;
    QVBoxLayout *theme_page = add_settings_page(pages);
    QVBoxLayout *text_page = add_settings_page(pages);
    QVBoxLayout *general_page = add_settings_page(pages);
    QVBoxLayout *font_page = add_settings_page(pages);
    QVBoxLayout *vim_page = add_settings_page(pages);
    QVBoxLayout *control_keys_page = add_settings_page(pages);

    // Color Theme: light themes then dark ones under headings, each list alphabetical, as AppKit's theme menu lists
    // them. A heading can't be chosen, and the arrow keys pass over it.
    QFormLayout *theme_form = add_settings_group(theme_page, "Color Theme");
    QComboBox *theme_picker = new QComboBox;
    theme_picker->setAccessibleName(QStringLiteral("Color theme"));
    theme_picker->setMaxVisibleItems(24);
    QStandardItemModel *theme_rows = static_cast<QStandardItemModel *>(theme_picker->model());
    QFont heading_font = theme_picker->font();
    heading_font.setBold(true);
    for (int dark = 0; dark < 2; ++dark) {
        if (dark)
            theme_picker->insertSeparator(theme_picker->count());
        theme_picker->addItem(QString::fromLatin1(dark ? "Dark" : "Light"), -1);
        QStandardItem *heading = theme_rows->item(theme_picker->count() - 1);
        heading->setFlags(Qt::NoItemFlags);
        heading->setFont(heading_font);

        int first = theme_picker->count();
        for (int index = 0; index < THEME_COUNT; ++index) {
            if (themes[index].dark != bool(dark))
                continue;
            QString name = QString::fromLatin1(themes[index].name);
            int row = first;
            while (row < theme_picker->count() && theme_picker->itemText(row).compare(name, Qt::CaseInsensitive) < 0)
                row += 1;
            theme_picker->insertItem(row, name, index);
        }
    }
    theme_picker->setCurrentIndex(theme_picker->findData(int(current_theme - themes)));
    theme_form->addRow(QStringLiteral("Theme:"), theme_picker);
    theme_page->addStretch(1);

    // Text Rendering: a slider for each control, with its value beside it, and Reset.
    QFormLayout *text_form = add_settings_group(text_page, "Text Rendering");
    for (int index = 0; index < APPEARANCE_CONTROL_COUNT; ++index) {
        const AppearanceControl &control = APPEARANCE_CONTROLS[index];
        QSlider *slider = new QSlider(Qt::Horizontal);
        slider->setRange(control.minimum, control.maximum);
        slider->setPageStep(5);
        slider->setValue(editor_settings.text_appearance.*control.value);
        slider->setMinimumWidth(280);
        slider->setAccessibleName(QString::fromLatin1(control.label));
        QLabel *number = new QLabel(QString::number(slider->value()) + u'%');
        number->setMinimumWidth(number->fontMetrics().horizontalAdvance(QStringLiteral("160%")) + 4);
        number->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        QHBoxLayout *row = new QHBoxLayout;
        row->addWidget(slider);
        row->addWidget(number);
        text_form->addRow(QString::fromLatin1(control.label) + u':', row);
        settings->appearance_sliders[index] = slider;
        settings->appearance_numbers[index] = number;
    }
    QPushButton *reset = new QPushButton(QStringLiteral("&Reset"));
    reset->setToolTip(QStringLiteral("Put every text rendering control back to its default."));
    text_form->addRow(QString(), reset);
    text_page->addStretch(1);

    // General: what shows beside the text.
    QCheckBox *line_numbers_box = new QCheckBox(QStringLiteral("Show line &numbers"));
    line_numbers_box->setChecked(editor_settings.show_line_numbers);
    add_settings_group(general_page, "Display")->addRow(line_numbers_box);
    general_page->addStretch(1);

    // Vim: Vim mode, then its options by group.
    QCheckBox *vim_mode_box = new QCheckBox(QStringLiteral("&Vim mode"));
    vim_mode_box->setChecked(editor_settings.vim_mode);
    vim_mode_box->setToolTip(QStringLiteral("Edit with Vim's modes and keys."));
    add_settings_group(vim_page, "Vim")->addRow(vim_mode_box);
    QFormLayout *option_form = nullptr;
    for (int index = 0; index < VIM_OPTION_COUNT; ++index) {
        const VimOption &option = VIM_OPTIONS[index];
        if (!index || std::string_view(option.group) != VIM_OPTIONS[index - 1].group)
            option_form = add_settings_group(vim_page, option.group);
        QCheckBox *box = new QCheckBox(QString::fromUtf8(option.label));
        box->setChecked(editor_settings.vim.*option.value);
        box->setToolTip(QString::fromUtf8(option.tip));
        option_form->addRow(box);
        settings->vim_option_boxes[index] = box;
    }
    vim_page->addStretch(1);

    // Control Keys: a row for each Control key Vim has, checked when Vim takes it.
    QLabel *control_keys_note = new QLabel(QStringLiteral("A checked key does what it does in Vim. An unchecked one does what it does "
                                                          "without Vim, so Ctrl+F finds and Ctrl+W closes the tab."));
    control_keys_note->setWordWrap(true);
    control_keys_page->addWidget(control_keys_note);
    QTreeWidget *control_key_table = new QTreeWidget;
    control_key_table->setAccessibleName(QStringLiteral("Control keys Vim takes"));
    control_key_table->setRootIsDecorated(false);
    control_key_table->setUniformRowHeights(true);
#ifdef Q_OS_MAC
    control_key_table->setHeaderLabels({QStringLiteral("Key"), QStringLiteral("In Vim")});
#else
    control_key_table->setHeaderLabels({QStringLiteral("Key"), QStringLiteral("In Vim"), QStringLiteral("Without Vim")});
#endif
    for (const VimControlKey &control : VIM_CONTROL_KEYS) {
        QTreeWidgetItem *row = new QTreeWidgetItem(control_key_table);
        row->setText(0, QStringLiteral("Ctrl+") + QChar(control.letter));
        row->setText(1, QString::fromLatin1(control.in_vim));
        row->setText(2, QString::fromLatin1(control.without_vim));
        row->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        bool taken = editor_settings.vim.control_keys.find(control.letter) != std::string::npos;
        row->setCheckState(0, taken ? Qt::Checked : Qt::Unchecked);
    }
    control_key_table->resizeColumnToContents(0);
    control_key_table->setColumnWidth(0, control_key_table->columnWidth(0) + 12);
    control_key_table->setColumnWidth(1, 300);
    int rows_height = control_key_table->sizeHintForRow(0) * VIM_CONTROL_KEY_COUNT;
    control_key_table->setMinimumHeight(rows_height + control_key_table->header()->sizeHint().height() + 2 * control_key_table->frameWidth());
    control_keys_page->addWidget(control_key_table);

    // Font: the monospaced families, then the size and the line height side by side.
    QFormLayout *font_form = add_settings_group(font_page, "Font");
    QFontComboBox *font_picker = new QFontComboBox;
    font_picker->setFontFilters(QFontComboBox::MonospacedFonts);
    font_picker->setEditable(false);
    font_picker->setAccessibleName(QStringLiteral("Font"));
    QFont shown_font = editor_code_font(QString::fromStdString(editor_settings.font_name));
    font_picker->setCurrentFont(shown_font);
    QCheckBox *monospaced_box = new QCheckBox(QStringLiteral("&Monospaced only"));
    monospaced_box->setChecked(true);
    monospaced_box->setToolTip(QStringLiteral("List only fonts whose characters are all the same width."));
    QHBoxLayout *font_row = new QHBoxLayout;
    font_row->addWidget(font_picker);
    font_row->addSpacing(12);
    font_row->addWidget(monospaced_box);
    font_form->addRow(QStringLiteral("&Font:"), font_row);
    static_cast<QLabel *>(font_form->labelForField(font_row))->setBuddy(font_picker);

    QSpinBox *font_size_box = new QSpinBox;
    font_size_box->setRange(MINIMUM_FONT_SIZE, MAXIMUM_FONT_SIZE);
    font_size_box->setSuffix(QStringLiteral(" px"));
    font_size_box->setValue(editor_settings.font_size);
    font_size_box->setAccessibleName(QStringLiteral("Font size"));
    font_size_box->setToolTip(QStringLiteral("Editor font size in logical pixels, before display scaling."));
    QDoubleSpinBox *line_height_box = new QDoubleSpinBox;
    line_height_box->setRange(MINIMUM_LINE_HEIGHT / 100.0, MAXIMUM_LINE_HEIGHT / 100.0);
    line_height_box->setSingleStep(0.1);
    line_height_box->setDecimals(1);
    line_height_box->setValue(editor_settings.line_height / 100.0);
    line_height_box->setAccessibleName(QStringLiteral("Line height"));
    line_height_box->setToolTip(QStringLiteral("Each line's height, as a multiple of the font's own line spacing."));
    QLabel *line_height_label = new QLabel(QStringLiteral("&Line height:"));
    line_height_label->setBuddy(line_height_box);
    QHBoxLayout *size_row = new QHBoxLayout;
    size_row->addWidget(font_size_box);
    size_row->addSpacing(16);
    size_row->addWidget(line_height_label);
    size_row->addWidget(line_height_box);
    size_row->addStretch(1);
    font_form->addRow(QStringLiteral("&Size:"), size_row);
    static_cast<QLabel *>(font_form->labelForField(size_row))->setBuddy(font_size_box);
    font_page->addStretch(1);

    // The preview: the sample as the editor shows it, with "active" selected on the caret's line. It's an editor
    // like any other, to click and select in, and anything typed into it goes with the window.
    QGroupBox *preview_group = new QGroupBox(QStringLiteral("Preview"));
    QVBoxLayout *preview_layout = new QVBoxLayout(preview_group);
    TextView *preview = new TextView(QStringLiteral("preview.rs"), QString::fromUtf8(SAMPLE_MAIN), QString(), *current_theme,
                                     editor_settings.font_size, editor_settings.text_appearance);
    preview->setMinimumHeight(170);
    uint32_t word = line_start(*preview, 6) + 8;
    set_selection(*preview, word, word + 6);
    show_settings_in_view(*preview);
    preview_layout->addWidget(preview);

    // The sidebar: a search field over the tree of pages, groups in bold, on the color of a list.
    QLineEdit *search = new QLineEdit;
    search->setPlaceholderText(QStringLiteral("Search settings"));
    search->setAccessibleName(QStringLiteral("Search settings"));
    search->setClearButtonEnabled(true);
    QIcon find_icon = QIcon::fromTheme(QIcon::ThemeIcon::EditFind);
    if (!find_icon.isNull())
        search->addAction(find_icon, QLineEdit::LeadingPosition);

    QTreeWidget *page_tree = new QTreeWidget;
    page_tree->setAccessibleName(QStringLiteral("Settings pages"));
    page_tree->setHeaderHidden(true);
    page_tree->setFrameShape(QFrame::NoFrame);
    page_tree->setUniformRowHeights(true);
    QSize row_size(0, page_tree->fontMetrics().height() + 12);
    QTreeWidgetItem *group_item = nullptr;
    for (int index = 0; index < SETTINGS_PAGE_COUNT; ++index) {
        const SettingsPage &page = SETTINGS_PAGES[index];
        QString group = QString::fromLatin1(page.group);
        if (!group_item || group_item->text(0) != group) {
            group_item = new QTreeWidgetItem(page_tree, {group});
            group_item->setFont(0, heading_font);
            group_item->setSizeHint(0, row_size);
        }
        QTreeWidgetItem *item = new QTreeWidgetItem(group_item, {QString::fromLatin1(page.title)});
        item->setData(0, Qt::UserRole, index);
        item->setSizeHint(0, row_size);
        settings->page_items[index] = item;
    }
    page_tree->expandAll();

    QFrame *sidebar = new QFrame;
    sidebar->setAutoFillBackground(true);
    sidebar->setBackgroundRole(QPalette::Base);
    int sidebar_width = QFontMetrics(heading_font).horizontalAdvance(QStringLiteral("Text Rendering")) + 2 * page_tree->indentation() + 48;
    sidebar->setFixedWidth(qMax(sidebar_width, 200));
    QVBoxLayout *search_row = new QVBoxLayout;
    search_row->setContentsMargins(8, 8, 8, 6);
    search_row->addWidget(search);
    QVBoxLayout *sidebar_layout = new QVBoxLayout(sidebar);
    sidebar_layout->setContentsMargins(0, 0, 0, 0);
    sidebar_layout->setSpacing(0);
    sidebar_layout->addLayout(search_row);
    sidebar_layout->addWidget(page_tree, 1);

    // The page under its name, as "Group › Page", and the preview under both.
    QLabel *page_heading = new QLabel;
    QFont page_heading_font = heading_font;
    page_heading_font.setPointSizeF(heading_font.pointSizeF() + 1);
    page_heading->setFont(page_heading_font);
    QVBoxLayout *right = new QVBoxLayout;
    right->setContentsMargins(14, 10, 12, 0);
    right->addWidget(page_heading);
    right->addSpacing(4);
    right->addWidget(pages);
    right->addWidget(preview_group, 1);

    QFrame *divider = new QFrame;
    divider->setFrameShape(QFrame::VLine);
    divider->setFrameShadow(QFrame::Plain);
    divider->setForegroundRole(QPalette::Mid);
    QHBoxLayout *body = new QHBoxLayout;
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    body->addWidget(sidebar);
    body->addWidget(divider);
    body->addLayout(right, 1);

    QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply);
    QVBoxLayout *layout = new QVBoxLayout(settings);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addLayout(body, 1);
    QVBoxLayout *button_row = new QVBoxLayout;
    button_row->setContentsMargins(12, 10, 12, 12);
    button_row->addWidget(buttons);
    layout->addLayout(button_row);

    settings->page_tree = page_tree;
    settings->pages = pages;
    settings->page_heading = page_heading;
    settings->theme_picker = theme_picker;
    settings->font_picker = font_picker;
    settings->monospaced_box = monospaced_box;
    settings->font_size_box = font_size_box;
    settings->line_height_box = line_height_box;
    settings->line_numbers_box = line_numbers_box;
    settings->vim_mode_box = vim_mode_box;
    settings->control_key_table = control_key_table;
    settings->preview = preview;
    settings->apply_button = buttons->button(QDialogButtonBox::Apply);
    settings->apply_button->setEnabled(false);

    // Every control reports to one place, which reads them all.
    QObject::connect(page_tree, &QTreeWidget::currentItemChanged, settings, &SettingsWindow::page_chosen);
    QObject::connect(search, &QLineEdit::textChanged, settings, &SettingsWindow::search_changed);
    QObject::connect(theme_picker, &QComboBox::currentIndexChanged, settings, &SettingsWindow::controls_changed);
    QObject::connect(theme_picker, &QComboBox::highlighted, settings, &SettingsWindow::theme_highlighted);
    theme_picker->view()->window()->installEventFilter(settings);
    QObject::connect(font_picker, &QFontComboBox::activated, settings, &SettingsWindow::font_chosen);
    QObject::connect(monospaced_box, &QCheckBox::toggled, settings, &SettingsWindow::monospaced_toggled);
    QObject::connect(font_size_box, &QSpinBox::valueChanged, settings, &SettingsWindow::controls_changed);
    QObject::connect(line_height_box, &QDoubleSpinBox::valueChanged, settings, &SettingsWindow::controls_changed);
    for (QSlider *slider : settings->appearance_sliders)
        QObject::connect(slider, &QSlider::valueChanged, settings, &SettingsWindow::controls_changed);
    QObject::connect(line_numbers_box, &QCheckBox::toggled, settings, &SettingsWindow::controls_changed);
    QObject::connect(vim_mode_box, &QCheckBox::toggled, settings, &SettingsWindow::controls_changed);
    for (QCheckBox *box : settings->vim_option_boxes)
        QObject::connect(box, &QCheckBox::toggled, settings, &SettingsWindow::controls_changed);
    QObject::connect(control_key_table, &QTreeWidget::itemChanged, settings, &SettingsWindow::controls_changed);
    QObject::connect(reset, &QPushButton::clicked, settings, &SettingsWindow::reset_text_rendering);
    QObject::connect(buttons, &QDialogButtonBox::accepted, settings, &SettingsWindow::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, settings, &SettingsWindow::reject);
    QObject::connect(settings->apply_button, &QPushButton::clicked, settings, &SettingsWindow::apply_settings);

    page_tree->setCurrentItem(settings->page_items[0]);
    settings->resize(820, 600);
    settings->show();
    search->setFocus();
}

// A page chosen in the tree shows with its name. A group shows its first page that the search left.
void SettingsWindow::page_chosen(QTreeWidgetItem *item)
{
    if (!item)
        return;
    for (int child = 0; child < item->childCount(); ++child) {
        if (!item->child(child)->isHidden()) {
            page_tree->setCurrentItem(item->child(child));
            return;
        }
    }
    if (item->childCount() > 0)
        return;

    // The page shown takes its own height, and the preview the rest: hidden pages don't count toward the stack's size.
    int index = item->data(0, Qt::UserRole).toInt();
    for (int page = 0; page < pages->count(); ++page) {
        QSizePolicy::Policy policy = page == index ? QSizePolicy::Preferred : QSizePolicy::Ignored;
        pages->widget(page)->setSizePolicy(policy, policy);
    }
    pages->setCurrentIndex(index);
    page_heading->setText(QString::fromLatin1(SETTINGS_PAGES[index].group) + QStringLiteral("  \u203a  ") +
                          QString::fromLatin1(SETTINGS_PAGES[index].title));
}

// The tree keeps the pages whose names or words have every word typed, and the groups that keep a page. When the
// page shown goes, the first one left shows.
void SettingsWindow::search_changed(const QString &text)
{
    QStringList words = text.split(u' ', Qt::SkipEmptyParts);
    for (int index = 0; index < SETTINGS_PAGE_COUNT; ++index) {
        const SettingsPage &page = SETTINGS_PAGES[index];
        QString searched = QString::fromLatin1(page.group) + u' ' + QString::fromLatin1(page.title) + u' ' + QString::fromLatin1(page.keywords);
        bool found = true;
        for (const QString &word : words)
            found = found && searched.contains(word, Qt::CaseInsensitive);
        page_items[index]->setHidden(!found);
    }

    QTreeWidgetItem *first_found = nullptr;
    for (int group = 0; group < page_tree->topLevelItemCount(); ++group) {
        QTreeWidgetItem *group_item = page_tree->topLevelItem(group);
        bool has_page = false;
        for (int child = 0; child < group_item->childCount(); ++child) {
            if (!group_item->child(child)->isHidden()) {
                has_page = true;
                if (!first_found)
                    first_found = group_item->child(child);
            }
        }
        group_item->setHidden(!has_page);
    }

    QTreeWidgetItem *current = page_tree->currentItem();
    if (first_found && (!current || current->isHidden()))
        page_tree->setCurrentItem(first_found);
}

// A family chosen in the font box. Only a choice changes the font: when the font in use isn't listed, the box shows
// another without choosing it.
void SettingsWindow::font_chosen()
{
    QString family = font_picker->currentFont().family();
    editor_settings.font_name = family == editor_code_font(QString()).family() ? std::string() : family.toStdString();
    controls_changed();
}

// The font box lists monospaced fonts or every font, still showing the font in use when it's listed.
void SettingsWindow::monospaced_toggled(bool only_monospaced)
{
    QFont shown = editor_code_font(QString::fromStdString(editor_settings.font_name));
    font_picker->setFontFilters(only_monospaced ? QFontComboBox::MonospacedFonts : QFontComboBox::AllFonts);
    font_picker->setCurrentFont(shown);
}

// While the theme list is open, the theme of the row the arrow keys or the mouse are on shows, as if chosen. Closing
// the list without choosing puts back the chosen one.
void SettingsWindow::theme_highlighted(int row)
{
    previewed_theme = theme_picker->itemData(row).toInt();
    controls_changed();
}

// The theme list's window hiding, however the list closed, ends the preview once Qt has finished closing it: a click
// hides the list before the clicked row becomes the chosen one, and the preview must end on that row.
bool SettingsWindow::eventFilter(QObject *object, QEvent *event)
{
    if (object == theme_picker->view()->window() && event->type() == QEvent::Hide && previewed_theme >= 0)
        QTimer::singleShot(0, this, &SettingsWindow::end_theme_preview);
    return QDialog::eventFilter(object, event);
}

// The chosen theme shows, and the list's highlight goes back to it, where the list opens next, without previewing
// again. The settings window is hidden by then when it's closing, and then its controls aren't read again.
void SettingsWindow::end_theme_preview()
{
    if (previewed_theme < 0 || !isVisible())
        return;
    QSignalBlocker quiet(theme_picker);
    theme_picker->view()->setCurrentIndex(theme_picker->model()->index(theme_picker->currentIndex(), 0));
    previewed_theme = -1;
    controls_changed();
}

// The settings become what the controls say, the preview shows them now, and every window a moment later.
void SettingsWindow::controls_changed()
{
    int theme = previewed_theme >= 0 ? previewed_theme : theme_picker->currentData().toInt();
    if (theme >= 0)
        current_theme = &themes[theme];
    editor_settings.font_size = font_size_box->value();
    editor_settings.line_height = int(std::lround(line_height_box->value() * 100));
    for (int index = 0; index < APPEARANCE_CONTROL_COUNT; ++index) {
        int value = appearance_sliders[index]->value();
        editor_settings.text_appearance.*APPEARANCE_CONTROLS[index].value = value;
        appearance_numbers[index]->setText(QString::number(value) + u'%');
    }
    editor_settings.show_line_numbers = line_numbers_box->isChecked();
    editor_settings.vim_mode = vim_mode_box->isChecked();
    for (int index = 0; index < VIM_OPTION_COUNT; ++index)
        editor_settings.vim.*VIM_OPTIONS[index].value = vim_option_boxes[index]->isChecked();
    editor_settings.vim.control_keys.clear();
    for (int row = 0; row < VIM_CONTROL_KEY_COUNT; ++row) {
        if (control_key_table->topLevelItem(row)->checkState(0) == Qt::Checked)
            editor_settings.vim.control_keys.push_back(VIM_CONTROL_KEYS[row].letter);
    }

    show_settings_in_view(*preview);
    if (!show_timer)
        show_timer = startTimer(40);

    // Apply has something to do while the settings differ from the kept ones.
    bool changed = current_theme != kept_theme || editor_settings.font_name != kept_settings.font_name ||
                   editor_settings.font_size != kept_settings.font_size || editor_settings.line_height != kept_settings.line_height ||
                   editor_settings.show_line_numbers != kept_settings.show_line_numbers || editor_settings.vim_mode != kept_settings.vim_mode;
    for (const AppearanceControl &control : APPEARANCE_CONTROLS)
        changed = changed || editor_settings.text_appearance.*control.value != kept_settings.text_appearance.*control.value;
    for (const VimOption &option : VIM_OPTIONS)
        changed = changed || editor_settings.vim.*option.value != kept_settings.vim.*option.value;
    changed = changed || editor_settings.vim.control_keys != kept_settings.vim.control_keys;
    apply_button->setEnabled(changed);
}

void SettingsWindow::timerEvent(QTimerEvent *event)
{
    if (event->timerId() != show_timer) {
        QDialog::timerEvent(event);
        return;
    }

    killTimer(show_timer);
    show_timer = 0;
    show_settings_in_every_window();
}

// The sliders go back to their defaults together, as one change.
void SettingsWindow::reset_text_rendering()
{
    TextAppearance defaults;
    for (int index = 0; index < APPEARANCE_CONTROL_COUNT; ++index) {
        QSlider *slider = appearance_sliders[index];
        slider->blockSignals(true);
        slider->setValue(defaults.*APPEARANCE_CONTROLS[index].value);
        slider->blockSignals(false);
    }
    controls_changed();
}

// The settings as they are become the kept ones, in settings.ini.
void SettingsWindow::apply_settings()
{
    save_settings();
    kept_settings = editor_settings;
    kept_theme = current_theme;
    apply_button->setEnabled(false);
}

void SettingsWindow::accept()
{
    apply_settings();
    if (show_timer) {
        killTimer(show_timer);
        show_timer = 0;
        show_settings_in_every_window();
    }
    QDialog::accept();
}

// Cancel, Escape and the close box: every window goes back to the kept settings.
void SettingsWindow::reject()
{
    if (show_timer) {
        killTimer(show_timer);
        show_timer = 0;
    }
    editor_settings = kept_settings;
    current_theme = kept_theme;
    show_settings_in_every_window();
    QDialog::reject();
}

#ifdef SHOWS_MEMORY
// The process's private working set, and its whole working set.
static void update_memory(EditorWindow &window)
{
    // The EX2 layout, which recent Windows fills in, including with SDKs that predate the type.
    struct ExtendedCounters {
        PROCESS_MEMORY_COUNTERS_EX counters;
        SIZE_T private_working_set;
        ULONG64 shared_commit;
    };
    ExtendedCounters sample = {};
    PROCESS_MEMORY_COUNTERS *counters = reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&sample.counters);
    HANDLE process = GetCurrentProcess();

    QString label;
    if (GetProcessMemoryInfo(process, counters, sizeof sample) && sample.private_working_set) {
        label = QStringLiteral("Private WS %1 MB  ·  WS %2 MB").arg(double(sample.private_working_set) / 1e6, 0, 'f', 1)
                    .arg(double(sample.counters.WorkingSetSize) / 1e6, 0, 'f', 1);
    } else if (GetProcessMemoryInfo(process, counters, sizeof sample.counters)) {
        label = QStringLiteral("WS %1 MB").arg(double(sample.counters.WorkingSetSize) / 1e6, 0, 'f', 1);
    }
    window.memory_label->setText(label);
}
#endif

//
// Running.
//

// A link in the run's output: "retina-source:current#line:column:encoding" for the file that ran, or a file URL with
// the same fragment for another file. Columns count characters (0), UTF-8 bytes (1), or UTF-16 units (2).
static void show_run_location(void *context, const QUrl &link)
{
    EditorWindow &window = *static_cast<EditorWindow *>(context);
    QStringList coordinates = link.fragment().split(u':');
    if (coordinates.size() != 3)
        return;
    int row = coordinates[0].toInt();
    int column = coordinates[1].toInt();
    int encoding = coordinates[2].toInt();
    if (row < 1 || column < 0)
        return;

    // The file that ran is its tab, or the file again if the tab closed.
    bool ran = link.scheme() == QLatin1StringView("retina-source");
    TextView *view = ran ? window.run_view : nullptr;
    if (!view) {
        QString path = ran ? window.run_path : link.toLocalFile();
        if (path.isEmpty())
            return;

        QString error;
        view = open_file(window, path, error);
        if (!view) {
            show_warning(window, QStringLiteral("Open Diagnostic"), error, QString());
            return;
        }
    }

    // The column as an offset in the line's UTF-16 units.
    uint32_t line = uint32_t(std::min(row, int(line_count(*view))) - 1);
    std::u16string_view text = line_text(view->text, line);
    int remaining = std::max(0, column - 1);
    int offset = 0;
    if (encoding == 2) {
        offset = std::min(remaining, int(text.size()));
    } else {
        while (remaining && offset < int(text.size())) {
            char16_t unit = text[size_t(offset)];
            bool pair = QChar::isHighSurrogate(unit) && size_t(offset) + 1 < text.size() && QChar::isLowSurrogate(text[size_t(offset) + 1]);
            int width = encoding != 1 || unit < 0x80 ? 1 : unit < 0x800 ? 2 : pair ? 4 : 3;
            if (remaining < width)
                break;
            remaining -= width;
            offset += pair ? 2 : 1;
        }
    }

    select_tab(window, view);
    uint32_t position = line_start(*view, line) + uint32_t(offset);
    set_selection(*view, position, position);
    center_caret(*view);
}

static void show_output(EditorWindow &window)
{
    if (!window.run_pane) {
        window.run_pane = new RunPane(&window);
        window.addDockWidget(Qt::BottomDockWidgetArea, window.run_pane);
        window.resizeDocks({window.run_pane}, {170}, Qt::Vertical);
        window.run_pane->link_clicked = show_run_location;
        window.run_pane->link_context = &window;
    }

    window.run_pane->show();
}

// Runs the current tab, or stops the run going on. A tab with unsaved changes, or one never saved, runs from a
// snapshot of its text.
static void run_current_file(EditorWindow &window)
{
    if (window.run_pane && run_going(*window.run_pane)) {
        stop_run(*window.run_pane);
        return;
    }
    TextView *view = active_view(window);
    if (!view)
        return;

    show_output(window);
    window.run_view = view;
    window.run_path = saved_path(*view);
    if (window.run_path.isEmpty() || view->text.modified || view->document.file_missing) {
        QByteArray bytes = source_bytes(*view);
        run_file(*window.run_pane, view->text.language, window.run_path, view->document.name, &bytes);
    } else {
        run_file(*window.run_pane, view->text.language, window.run_path, view->document.name, nullptr);
    }
}

//
// The window.
//

// A menu item for a command. Its own key comes first, so the menu shows it, then the platform's keys for the standard
// command. QMenuBar::triggered brings every item to EditorWindow::command_chosen.
static QAction *add_command(QMenu *menu, const char *label, Command command, QKeySequence key, QKeySequence::StandardKey standard)
{
    QList<QKeySequence> shortcuts = QKeySequence::keyBindings(standard);
    if (!key.isEmpty()) {
        shortcuts.removeAll(key);
        shortcuts.prepend(key);
    }

    QAction *action = menu->addAction(QString::fromUtf8(label));
    action->setData(int(command));
    action->setShortcuts(shortcuts);
    return action;
}

// Reads settings_path, before the first window. Values outside what the menus and sliders allow are brought inside.
static void load_editor_settings()
{
    editor_settings = EditorSettings();
    read_settings(settings_path, editor_settings);

    current_theme = &find_theme(editor_settings.theme_name);
    editor_settings.font_size = std::clamp(editor_settings.font_size, MINIMUM_FONT_SIZE, MAXIMUM_FONT_SIZE);
    editor_settings.line_height = std::clamp(editor_settings.line_height, MINIMUM_LINE_HEIGHT, MAXIMUM_LINE_HEIGHT);

    // The Control keys go in VIM_CONTROL_KEYS's order, and only ones Vim has, so two lists of the same keys are equal.
    std::string keys;
    for (const VimControlKey &control : VIM_CONTROL_KEYS) {
        if (editor_settings.vim.control_keys.find(control.letter) != std::string::npos)
            keys.push_back(control.letter);
    }
    editor_settings.vim.control_keys = keys;
    for (const AppearanceControl &control : APPEARANCE_CONTROLS) {
        int &value = editor_settings.text_appearance.*control.value;
        value = std::clamp(value, control.minimum, control.maximum);
    }
}

// A window with no tabs yet.
static EditorWindow *create_window()
{
    EditorWindow *window = new EditorWindow;
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->resize(1040, 720);
    window->setMinimumSize(510, 340);
    window->setWindowTitle(QStringLiteral("Retina Code"));
    window->setAcceptDrops(true);

    window->root_splitter = make_splitter(Qt::Horizontal);
    window->active_group = make_group(*window);
    window->root_splitter->addWidget(window->active_group);
    window->setCentralWidget(window->root_splitter);

    // The status bar: the caret's line and column, the language picker, the encoding and font size, and on Windows
    // the memory. The picker lists Auto Detect, Plain Text, then the other languages by name.
    window->position_label = new QLabel(window);
    window->position_label->setContentsMargins(3, 0, 0, 0);
    window->language_picker = new QComboBox(window);
    window->language_picker->setAccessibleName(QStringLiteral("Language"));
    window->language_picker->setToolTip(QStringLiteral("Choose this tab's language mode."));
    window->language_picker->addItem(QStringLiteral("Auto Detect"), int(Language::Count));
    window->language_picker->addItem(QString::fromUtf8(language_info(Language(0)).name), 0);
    for (int language = 1; language < int(Language::Count); ++language) {
        QString name = QString::fromUtf8(language_info(Language(language)).name);
        int row = 2;
        while (row < window->language_picker->count() && window->language_picker->itemText(row).compare(name, Qt::CaseInsensitive) < 0)
            row += 1;
        window->language_picker->insertItem(row, name, language);
    }
    window->encoding_label = new QLabel(window);
    window->encoding_label->setToolTip(QStringLiteral("Editor font size in logical pixels, before display scaling."));
    window->statusBar()->addWidget(window->position_label);
    window->statusBar()->addPermanentWidget(window->language_picker);
    window->statusBar()->addPermanentWidget(window->encoding_label);

    // The menus.
    QKeySequence none;
    QMenu *file_menu = window->menuBar()->addMenu(QStringLiteral("&File"));
    add_command(file_menu, "&New Tab", COMMAND_NEW_TAB, none, QKeySequence::New)->setAutoRepeat(false);
    add_command(file_menu, "New &Window", COMMAND_NEW_WINDOW, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N), QKeySequence::UnknownKey)->setAutoRepeat(false);
    file_menu->addSeparator();
    add_command(file_menu, "&Open…", COMMAND_OPEN, none, QKeySequence::Open)->setIcon(window->style()->standardIcon(QStyle::SP_DirOpenIcon));
    add_command(file_menu, "&Save", COMMAND_SAVE, none, QKeySequence::Save)->setAutoRepeat(false);
    add_command(file_menu, "Save &As…", COMMAND_SAVE_AS, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S), QKeySequence::UnknownKey)->setAutoRepeat(false);
    file_menu->addSeparator();
    add_command(file_menu, "&Close Tab", COMMAND_CLOSE_TAB, QKeySequence(Qt::CTRL | Qt::Key_W), QKeySequence::Close);
    file_menu->addSeparator();
    add_command(file_menu, "&Run Current File", COMMAND_RUN, QKeySequence(Qt::CTRL | Qt::Key_R), QKeySequence::UnknownKey)->setAutoRepeat(false);
    file_menu->addSeparator();
    add_command(file_menu, "&Settings…", COMMAND_SETTINGS, QKeySequence(Qt::CTRL | Qt::Key_Comma), QKeySequence::Preferences)
        ->setMenuRole(QAction::PreferencesRole);
    file_menu->addSeparator();
    add_command(file_menu, "E&xit", COMMAND_EXIT, none, QKeySequence::Quit);

    QMenu *edit_menu = window->menuBar()->addMenu(QStringLiteral("&Edit"));
    add_command(edit_menu, "&Undo", COMMAND_UNDO, none, QKeySequence::Undo);
    add_command(edit_menu, "&Redo", COMMAND_REDO, none, QKeySequence::Redo);
    edit_menu->addSeparator();
    add_command(edit_menu, "Cu&t", COMMAND_CUT, none, QKeySequence::Cut);
    add_command(edit_menu, "&Copy", COMMAND_COPY, none, QKeySequence::Copy);
    add_command(edit_menu, "&Paste", COMMAND_PASTE, none, QKeySequence::Paste);
    add_command(edit_menu, "Select &All", COMMAND_SELECT_ALL, none, QKeySequence::SelectAll);
    edit_menu->addSeparator();
    add_command(edit_menu, "&Find…", COMMAND_FIND, none, QKeySequence::Find);
    add_command(edit_menu, "Find &Next", COMMAND_FIND_NEXT, none, QKeySequence::FindNext);
    add_command(edit_menu, "Find Pre&vious", COMMAND_FIND_PREVIOUS, none, QKeySequence::FindPrevious);
    add_command(edit_menu, "R&eplace…", COMMAND_REPLACE, none, QKeySequence::Replace);
    edit_menu->addSeparator();
#ifdef Q_OS_MAC
    // Control+/ too, and Control+Space for completions since Command+Space is Spotlight. Qt::META is the Control key.
    add_command(edit_menu, "Toggle Line &Comment", COMMAND_TOGGLE_COMMENT, QKeySequence(Qt::CTRL | Qt::Key_Slash), QKeySequence::UnknownKey)
        ->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Slash), QKeySequence(Qt::META | Qt::Key_Slash)});
    add_command(edit_menu, "Show &Completions", COMMAND_SHOW_COMPLETIONS, QKeySequence(Qt::META | Qt::Key_Space), QKeySequence::UnknownKey);
#else
    add_command(edit_menu, "Toggle Line &Comment", COMMAND_TOGGLE_COMMENT, QKeySequence(Qt::CTRL | Qt::Key_Slash), QKeySequence::UnknownKey);
    add_command(edit_menu, "Show &Completions", COMMAND_SHOW_COMPLETIONS, QKeySequence(Qt::CTRL | Qt::Key_Space), QKeySequence::UnknownKey);
#endif

    // The keys are Visual Studio Code's. On macOS Qt::CTRL is Command and Qt::ALT is Option.
    QMenu *selection_menu = window->menuBar()->addMenu(QStringLiteral("&Selection"));
    add_command(selection_menu, "Add Cursor &Above", COMMAND_CURSOR_ABOVE, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_Up), QKeySequence::UnknownKey);
    add_command(selection_menu, "Add Cursor &Below", COMMAND_CURSOR_BELOW, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_Down), QKeySequence::UnknownKey);
    add_command(selection_menu, "Add Cursors to &Line Ends", COMMAND_CURSORS_TO_LINE_ENDS, QKeySequence(Qt::SHIFT | Qt::ALT | Qt::Key_I),
                QKeySequence::UnknownKey);
    add_command(selection_menu, "Add &Next Occurrence", COMMAND_NEXT_OCCURRENCE, QKeySequence(Qt::CTRL | Qt::Key_D), QKeySequence::UnknownKey);
    add_command(selection_menu, "Select All &Occurrences", COMMAND_ALL_OCCURRENCES, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_L),
                QKeySequence::UnknownKey);
    add_command(selection_menu, "&Undo Cursor Change", COMMAND_UNDO_CURSORS, QKeySequence(Qt::CTRL | Qt::Key_U), QKeySequence::UnknownKey);

    // Zoom In takes Control+= too, the same key without Shift on most layouts.
    QMenu *view_menu = window->menuBar()->addMenu(QStringLiteral("&View"));
    QAction *zoom_in = add_command(view_menu, "Zoom &In", COMMAND_ZOOM_IN, none, QKeySequence::ZoomIn);
    QList<QKeySequence> zoom_in_keys = zoom_in->shortcuts();
    zoom_in_keys.removeAll(QKeySequence(Qt::CTRL | Qt::Key_Equal));
    zoom_in_keys.append(QKeySequence(Qt::CTRL | Qt::Key_Equal));
    zoom_in->setShortcuts(zoom_in_keys);
    add_command(view_menu, "Zoom &Out", COMMAND_ZOOM_OUT, none, QKeySequence::ZoomOut);
    add_command(view_menu, "&Reset Zoom", COMMAND_RESET_ZOOM, QKeySequence(Qt::CTRL | Qt::Key_0), QKeySequence::UnknownKey);
    view_menu->addSeparator();
    add_command(view_menu, "&Output", COMMAND_OUTPUT, none, QKeySequence::UnknownKey);
    view_menu->addSeparator();
    window->line_numbers_action = add_command(view_menu, "Show &Line Numbers", COMMAND_LINE_NUMBERS, none, QKeySequence::UnknownKey);
    window->line_numbers_action->setCheckable(true);
    window->vim_mode_action = add_command(view_menu, "&Vim Mode", COMMAND_VIM_MODE, none, QKeySequence::UnknownKey);
    window->vim_mode_action->setCheckable(true);

    // Visual Studio Code's keys: Control+\ splits right, and Control+K Control+\ splits down.
    view_menu->addSeparator();
    add_command(view_menu, "Split &Right", COMMAND_SPLIT_RIGHT, QKeySequence(Qt::CTRL | Qt::Key_Backslash), QKeySequence::UnknownKey);
    add_command(view_menu, "Split &Down", COMMAND_SPLIT_DOWN, QKeySequence(Qt::CTRL | Qt::Key_K, Qt::CTRL | Qt::Key_Backslash),
                QKeySequence::UnknownKey);

    // Visual Studio Code's keys for the preview to the side, Control+K V, and Control+Shift+V.
    view_menu->addSeparator();
    add_command(view_menu, "&Markdown Preview", COMMAND_MARKDOWN_PREVIEW, none, QKeySequence::UnknownKey)
        ->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_K, Qt::NoModifier | Qt::Key_V), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V)});

    QObject::connect(window->menuBar(), &QMenuBar::triggered, window, &EditorWindow::command_chosen);
    QObject::connect(qApp, &QApplication::focusChanged, window, &EditorWindow::focus_changed);
    QObject::connect(window->language_picker, &QComboBox::activated, window, &EditorWindow::language_chosen);

#ifdef SHOWS_MEMORY
    window->memory_label = new QLabel(window);
    window->memory_label->setToolTip(QStringLiteral("Resident memory for this process. MB = 1,000,000 bytes."));
    window->statusBar()->addPermanentWidget(window->memory_label);
    window->memory_timer = window->startTimer(2000);
#endif

    show_active_tab(*window);
    return window;
}

static void new_window()
{
    EditorWindow *window = create_window();
    new_tab(*window);
    window->show();
    window->raise();
    window->activateWindow();
}

// A tab as session.ini describes it, gathered field by field until its tab line.
struct SessionTab {
    QString file_path;           // the file the tab shows, or empty for text never saved
    int draft_number = 0;        // the draft its text is in, or 0 when its text is its file's
    bool is_modified = false;
    bool is_current = false;
    FileFormat file_format;
    FileStamp file_stamp;        // the file as the draft's text last matched it
    Language mode = Language::Count;
    int caret = 0, anchor = 0, top_line = 0;
};

// A place in the text saved with the session: inside the text, and not between the halves of a surrogate pair, since
// the file may have changed since.
static uint32_t restored_offset(const TextView &view, int offset)
{
    const std::vector<char16_t> &units = view.text.units;
    uint32_t at = uint32_t(std::clamp(offset, 0, int(units.size())));
    if (at > 0 && at < units.size() && QChar::isLowSurrogate(units[at]) && QChar::isHighSurrogate(units[at - 1]))
        at -= 1;
    return at;
}

// Opens a tab with its draft's text, or its file's when it has no draft. A tab whose file is gone and had no unsaved
// changes is left out, since there's nothing in it to keep.
static void restore_tab(EditorWindow &window, const SessionTab &tab, const QString &name)
{
    // A document an earlier tab opened, with this tab's draft, or without a draft this tab's file, gets another view.
    TextDocument *shown = nullptr;
    QString path = tab.draft_number == 0 && !tab.file_path.isEmpty() ? resolved_path(QFileInfo(tab.file_path)) : QString();
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *each = dynamic_cast<EditorWindow *>(widget);
        std::vector<TabGroup *> groups;
        if (each)
            collect_groups(each->root_splitter, groups);
        for (TabGroup *group : groups) {
            for (int index = 0; index < group->count() && !shown; ++index) {
                TextDocument &document = static_cast<TextView *>(group->widget(index))->document;
                bool is_draft = tab.draft_number > 0 && document.draft_number == uint32_t(tab.draft_number);
                if (is_draft || (!path.isEmpty() && document.draft_number == 0 && document.file_path == path))
                    shown = &document;
            }
        }
    }

    QFile draft(draft_path(uint32_t(tab.draft_number)));
    bool has_draft = !shown && tab.draft_number > 0 && draft.open(QIODevice::ReadOnly);
    TextView *view;
    if (shown) {
        view = add_document_view(window, *window.active_group, *shown);
    } else if (!has_draft) {
        QString error;
        view = open_file(window, tab.file_path, error);
        if (!view)
            return;
    } else if (tab.file_path.isEmpty()) {
        view = add_tab(window, name, QString::fromUtf8(draft.readAll()), QString(), QString());
    } else {
        QFileInfo info(tab.file_path);
        view = add_tab(window, info.fileName(), QString::fromUtf8(draft.readAll()), info.absoluteFilePath(), resolved_path(info));
        view->document.file_format = tab.file_format;
        view->document.file_stamp = tab.file_stamp;
    }

    if (!shown && tab.mode != Language::Count)
        set_language_mode(view->document, tab.mode);
    if (has_draft) {
        if (tab.is_modified)
            mark_document_modified(view->document);
        view->document.draft_number = uint32_t(tab.draft_number);
        view->document.draft_text_version = view->document.text_version;
    }

    set_selection(*view, restored_offset(*view, tab.anchor), restored_offset(*view, tab.caret));
    set_top_line(*view, uint32_t(std::max(tab.top_line, 0)), 0);
    if (tab.is_current)
        group_of(view)->setCurrentWidget(view);
}

// A splitter session.ini opened, whose children's sizes are set once they're all in.
struct RestoredSplitter {
    QSplitter *splitter;
    QList<int> sizes;
};

// A preview session.ini opened, and the number of the group it follows, which may come after it.
struct RestoredPreview {
    PreviewPane *pane;
    int group_number;
};

// A restored window links its previews to their groups, drops the groups left empty by tabs that couldn't come back,
// keeping at least one, makes the group the session named active, and shows. A preview whose group is gone, or taken
// by another preview, goes too.
static void show_restored_window(EditorWindow &window, TabGroup *active, const std::vector<RestoredPreview> &previews)
{
    std::vector<TabGroup *> groups;
    collect_groups(window.root_splitter, groups);
    for (const RestoredPreview &restored : previews) {
        bool has_group = restored.group_number >= 0 && size_t(restored.group_number) < groups.size();
        if (has_group && !groups[size_t(restored.group_number)]->preview)
            link_preview(*restored.pane, *groups[size_t(restored.group_number)]);
        else
            remove_leaf(window, restored.pane);
    }
    if (groups.empty()) {
        window.active_group = make_group(window);
        window.root_splitter->addWidget(window.active_group);
    } else {
        window.active_group = active ? active : groups[0];
        for (TabGroup *group : groups) {
            if (group->count() == 0 && !is_last_group(window))
                remove_group(window, group);
        }
    }

    window.show();
    show_active_tab(window);
}

// Opens the windows and tabs session.ini lists, each window shown once its tabs are in. Returns the last window, which
// was the active one, or null when there's no session. Tabs go into the group whose line came last, which is the
// window's active group while they open. A session from before groups has no split or group lines, and its tabs go
// into one group.
static EditorWindow *restore_session()
{
    QFile file(session_path);
    if (session_path.isEmpty() || !file.open(QIODevice::ReadOnly))
        return nullptr;
    QByteArray bytes = file.readAll();

    EditorWindow *window = nullptr;
    TabGroup *active = nullptr;
    std::vector<RestoredSplitter> splitters;
    std::vector<RestoredPreview> previews;
    SessionTab tab;
    size_t at = 0;
    std::string_view name, value;
    while (read_setting_line(byte_view(bytes), at, name, value)) {
        QString text = QString::fromUtf8(value.data(), qsizetype(value.size()));
        if (name == "window") {
            if (window)
                show_restored_window(*window, active, previews);
            window = create_window();
            window->restoreGeometry(QByteArray::fromHex(text.toLatin1()));
            delete window->active_group;
            window->active_group = nullptr;
            active = nullptr;
            splitters.clear();
            previews.clear();
        } else if (name == "split" && window) {
            QStringList words = text.split(u' ', Qt::SkipEmptyParts);
            RestoredSplitter restored;
            restored.splitter = splitters.empty() ? window->root_splitter : make_splitter(Qt::Horizontal);
            restored.splitter->setOrientation(words.value(0) == QStringLiteral("vertical") ? Qt::Vertical : Qt::Horizontal);
            for (qsizetype word = 1; word < words.size(); ++word)
                restored.sizes.append(words[word].toInt());
            if (!splitters.empty())
                splitters.back().splitter->addWidget(restored.splitter);
            splitters.push_back(restored);
        } else if (name == "end" && !splitters.empty()) {
            splitters.back().splitter->setSizes(splitters.back().sizes);
            splitters.pop_back();
        } else if (name == "group" && window) {
            window->active_group = make_group(*window);
            (splitters.empty() ? window->root_splitter : splitters.back().splitter)->addWidget(window->active_group);
            if (value == "active")
                active = window->active_group;
        } else if (name == "preview" && window) {
            RestoredPreview restored = {make_preview_pane(*window), -1};
            read_setting_int(value, restored.group_number);
            (splitters.empty() ? window->root_splitter : splitters.back().splitter)->addWidget(restored.pane);
            previews.push_back(restored);
        } else if (name == "tab") {
            if (window && !window->active_group) {
                window->active_group = make_group(*window);
                window->root_splitter->addWidget(window->active_group);
            }
            if (window)
                restore_tab(*window, tab, text);
            tab = SessionTab();
        } else if (name == "file") {
            tab.file_path = text;
        } else if (name == "draft") {
            read_setting_int(value, tab.draft_number);
        } else if (name == "modified") {
            read_setting_bool(value, tab.is_modified);
        } else if (name == "line_ending") {
            for (int ending = 0; ending < 3; ++ending) {
                if (value == LINE_ENDING_NAMES[ending])
                    tab.file_format.newline = LineEnding(ending);
            }
        } else if (name == "bom") {
            read_setting_bool(value, tab.file_format.bom);
        } else if (name == "file_time") {
            read_setting_int64(value, tab.file_stamp.write_time);
        } else if (name == "file_size") {
            read_setting_int64(value, tab.file_stamp.size);
        } else if (name == "caret") {
            read_setting_int(value, tab.caret);
        } else if (name == "anchor") {
            read_setting_int(value, tab.anchor);
        } else if (name == "top_line") {
            read_setting_int(value, tab.top_line);
        } else if (name == "current") {
            read_setting_bool(value, tab.is_current);
        } else if (name == "language") {
            for (int language = 0; language < int(Language::Count); ++language) {
                if (value == language_info(Language(language)).name)
                    tab.mode = Language(language);
            }
        }
    }

    if (window) {
        show_restored_window(*window, active, previews);
        if (active_view(*window))
            select_tab(*window, active_view(*window));
    }
    return window;
}

// The Edit menu acts on the output pane, with its own functions, while the pane has focus.
static void run_edit_menu_command(EditorWindow &window, EditCommand command)
{
    // A preview with focus copies its selected text and selects all of it.
    MarkdownPreview *preview = dynamic_cast<MarkdownPreview *>(window.focusWidget());
    if (preview) {
        if (command == EditCommand::Copy)
            copy_markdown_selection(*preview);
        else if (command == EditCommand::SelectAll)
            select_all_markdown(*preview);
        return;
    }

    QPlainTextEdit *output = qobject_cast<QPlainTextEdit *>(window.focusWidget());
    if (!output) {
        if (active_view(window))
            run_edit_command(*active_view(window), command);
        return;
    }

    switch (command) {
        case EditCommand::Undo: output->undo(); break;
        case EditCommand::Redo: output->redo(); break;
        case EditCommand::Cut: output->cut(); break;
        case EditCommand::Copy: output->copy(); break;
        case EditCommand::Paste: output->paste(); break;
        case EditCommand::SelectAll: output->selectAll(); break;
    }
}

void EditorWindow::command_chosen(QAction *action)
{
    TextView *view = active_view(*this);
    switch (action->data().toInt()) {
        case COMMAND_NEW_TAB: new_tab(*this); break;
        case COMMAND_NEW_WINDOW: new_window(); break;
        case COMMAND_OPEN: open_files(*this, QFileDialog::getOpenFileNames(this, QStringLiteral("Open Source Files"))); break;
        case COMMAND_SAVE: save_tab(*this, view, false); break;
        case COMMAND_SAVE_AS: save_tab(*this, view, true); break;
        case COMMAND_RUN: run_current_file(*this); break;
        case COMMAND_SETTINGS: show_settings_window(*this); break;
        case COMMAND_EXIT: quit_application(*this); break;

        // Close Tab in an empty group closes the group, unless it's the window's only one.
        // In a preview with focus, it closes the preview.
        case COMMAND_CLOSE_TAB:
            if (dynamic_cast<MarkdownPreview *>(focusWidget()))
                pane_of(static_cast<MarkdownPreview *>(focusWidget()))->close_requested();
            else if (view)
                close_tab(*this, view, true);
            else if (!is_last_group(*this))
                remove_group(*this, active_group);
            break;

        case COMMAND_SPLIT_RIGHT: split_active_group(*this, Qt::Horizontal); break;
        case COMMAND_SPLIT_DOWN: split_active_group(*this, Qt::Vertical); break;
        case COMMAND_MARKDOWN_PREVIEW: toggle_markdown_preview(*this); break;

        case COMMAND_UNDO: run_edit_menu_command(*this, EditCommand::Undo); break;
        case COMMAND_REDO: run_edit_menu_command(*this, EditCommand::Redo); break;
        case COMMAND_CUT: run_edit_menu_command(*this, EditCommand::Cut); break;
        case COMMAND_COPY: run_edit_menu_command(*this, EditCommand::Copy); break;
        case COMMAND_PASTE: run_edit_menu_command(*this, EditCommand::Paste); break;
        case COMMAND_SELECT_ALL: run_edit_menu_command(*this, EditCommand::SelectAll); break;

        case COMMAND_TOGGLE_COMMENT:
            if (view) {
                clear_cursors(*view);
                toggle_line_comment(*view);
            }
            break;

        case COMMAND_CURSOR_ABOVE:
        case COMMAND_CURSOR_BELOW:
            if (view && !view->vim_on)
                add_cursors_vertically(*view, action->data().toInt() == COMMAND_CURSOR_BELOW);
            break;

        case COMMAND_CURSORS_TO_LINE_ENDS:
            if (view && !view->vim_on)
                add_cursors_to_line_ends(*view);
            break;

        case COMMAND_NEXT_OCCURRENCE:
        case COMMAND_ALL_OCCURRENCES:
            if (view && !view->vim_on) {
                add_occurrences(*view, action->data().toInt() == COMMAND_ALL_OCCURRENCES);
                ensure_caret_visible(*view);
            }
            break;

        // Find in a preview with focus searches the preview.
        case COMMAND_FIND:
        case COMMAND_REPLACE:
            stop_finding_in_preview(*this);
            found_preview = dynamic_cast<MarkdownPreview *>(focusWidget());
            show_find_bar(*this, action->data().toInt() == COMMAND_REPLACE);
            break;
        case COMMAND_FIND_NEXT: find_match(*this, false); break;
        case COMMAND_FIND_PREVIOUS: find_match(*this, true); break;
        case COMMAND_REPLACE_MATCH: replace_match(*this); break;
        case COMMAND_CLOSE_FIND: hide_find_bar(*this); break;

        case COMMAND_REPLACE_ALL:
            if (view && has_find_search(*this) && !found_preview)
                replace_all_matches(*view, find_expression, view_of(replace_field->text()), regular_expression_button->isChecked());
            break;

        case COMMAND_UNDO_CURSORS:
            if (view)
                undo_cursor_change(*view);
            break;

        case COMMAND_SHOW_COMPLETIONS:
            if (view) {
                clear_cursors(*view);
                view->setFocus(Qt::ShortcutFocusReason);
                show_completions(*view, 0);
            }
            break;

        case COMMAND_ZOOM_IN: zoom(editor_settings.font_size + 1); break;
        case COMMAND_ZOOM_OUT: zoom(editor_settings.font_size - 1); break;
        case COMMAND_RESET_ZOOM: zoom(EditorSettings().font_size); break;
        case COMMAND_OUTPUT: show_output(*this); break;

        // Line numbers and Vim mode are on for every tab or none.
        case COMMAND_LINE_NUMBERS:
            editor_settings.show_line_numbers = action->isChecked();
            show_settings_in_every_window();
            save_settings();
            break;

        case COMMAND_VIM_MODE:
            editor_settings.vim_mode = action->isChecked();
            show_settings_in_every_window();
            save_settings();
            break;

    }
}

// Control+1 to 9 go to the groups in the order they're on screen, as in Visual Studio Code. A number past the last
// group splits the current tab to the right. The keys come here when the widget with focus doesn't take them, so they
// need no menu items, which cost memory in every window.
void EditorWindow::keyPressEvent(QKeyEvent *event)
{
    int number = event->key() - Qt::Key_0;
    if (event->modifiers() != Qt::ControlModifier || number < 1 || number > 9) {
        QMainWindow::keyPressEvent(event);
        return;
    }

    std::vector<TabGroup *> groups;
    collect_groups(root_splitter, groups);
    if (size_t(number) > groups.size()) {
        split_active_group(*this, Qt::Horizontal);
    } else {
        set_active_group(*this, groups[size_t(number) - 1]);
        if (active_view(*this))
            active_view(*this)->setFocus();
        else
            active_group->setFocus();
    }
    event->accept();
}

// The group with focus, or the group of the tab with focus, becomes the active group.
void EditorWindow::focus_changed(QWidget *, QWidget *now)
{
    for (QWidget *widget = now; widget; widget = widget->parentWidget()) {
        TabGroup *group = dynamic_cast<TabGroup *>(widget);
        if (group) {
            if (group->window() == this)
                set_active_group(*this, group);
            return;
        }
    }
}

// A tab coming into view, in any group, takes up the settings, which may have changed while it was hidden, and shows
// its file as it is on disk now. A group not yet in a window has nothing else to show.
void TabGroup::tab_changed()
{
    if (currentWidget())
        show_settings_in_view(*static_cast<TextView *>(currentWidget()));
    if (preview)
        follow_group(*preview);
    check_files_on_disk(false);
    EditorWindow *window = dynamic_cast<EditorWindow *>(this->window());
    if (window && window->active_group == this)
        show_active_tab(*window);
}

void TabGroup::tab_close_requested(int index)
{
    close_tab(window_of(this), static_cast<TextView *>(widget(index)), true);
}

//
// Dragging tabs.
//

static QRect rect_in_window(const QWidget *widget, const EditorWindow &window)
{
    return QRect(widget->mapTo(&window, QPoint(0, 0)), widget->size());
}

void DropOverlay::paintEvent(QPaintEvent *)
{
    QColor color = palette().color(QPalette::Highlight);
    if (!is_bar)
        color.setAlpha(100);
    QPainter painter(this);
    painter.fillRect(rect(), color);
}

static void hide_drop_indicator()
{
    if (!tab_drag.overlay_window)
        return;

    tab_drag.overlay_window->drop_overlay->hide();
    tab_drag.overlay_window = nullptr;
}

// Shows the drop indicator at a place in a window, at once.
static void show_drop_indicator(EditorWindow &window, QRect place, bool is_bar)
{
    if (tab_drag.overlay_window != &window)
        hide_drop_indicator();
    tab_drag.overlay_window = &window;

    DropOverlay *overlay = window.drop_overlay;
    if (!overlay) {
        overlay = new DropOverlay;
        overlay->setParent(&window);
        overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
        window.drop_overlay = overlay;
    }

    if (overlay->is_bar != is_bar) {
        overlay->is_bar = is_bar;
        overlay->update();
    }
    overlay->setGeometry(place);
    if (!overlay->isVisible()) {
        overlay->show();
        overlay->raise();
    }
}

// The target under the cursor, shown by the indicator. Dropping a tab where it is, next to itself in its bar or into
// its own group, has no target, and neither does splitting a group with its only tab.
static void update_tab_drag(QPoint global)
{
    tab_drag.ghost->move(global + QPoint(GHOST_OFFSET, GHOST_OFFSET));
    tab_drag.target = DROP_NONE;
    tab_drag.target_group = nullptr;

    // Outside every window the tab would go to a new window, which the ghost alone shows.
    QWidget *top = QApplication::topLevelAt(global);
    EditorWindow *window = dynamic_cast<EditorWindow *>(top);
    if (!top)
        tab_drag.target = DROP_NEW_WINDOW;
    if (!window) {
        hide_drop_indicator();
        return;
    }

    QPoint point = window->mapFromGlobal(global);
    std::vector<TabGroup *> groups;
    collect_groups(window->root_splitter, groups);
    TabGroup *group = nullptr;
    for (TabGroup *each : groups) {
        if (rect_in_window(each, *window).contains(point))
            group = each;
    }
    if (!group) {
        hide_drop_indicator();
        return;
    }

    int from = group == group_of(tab_drag.view) ? group->indexOf(tab_drag.view) : -1;
    QTabBar *bar = group->tabBar();
    QRect bar_rect = rect_in_window(bar, *window);
    QRect group_rect = rect_in_window(group, *window);

    // Over the tab bar's row: before the tab whose middle is right of the cursor, or after the last tab.
    if (point.y() <= bar_rect.bottom()) {
        int x = point.x() - bar_rect.left();
        int index = 0;
        while (index < bar->count() && x > bar->tabRect(index).center().x())
            index += 1;
        if (from >= 0 && (index == from || index == from + 1)) {
            hide_drop_indicator();
            return;
        }

        int line_x = 0;
        if (index < bar->count())
            line_x = bar->tabRect(index).left();
        else if (bar->count())
            line_x = bar->tabRect(bar->count() - 1).right() + 1;
        tab_drag.target = DROP_TAB_BAR;
        tab_drag.target_group = group;
        tab_drag.target_index = index;
        show_drop_indicator(*window, QRect(bar_rect.left() + line_x - 1, bar_rect.top(), 2, bar_rect.height()), true);
        return;
    }

    // Over a group's text, Visual Studio Code's zones: the middle third each way moves the tab into the group, and the
    // rest splits the group toward the nearest side, with left and right taking the corners. A split shows over the
    // half of the group the new one would take.
    if (from >= 0 && group->count() == 1) {
        hide_drop_indicator();
        return;
    }

    QRect content(QPoint(group_rect.left(), bar_rect.bottom() + 1), group_rect.bottomRight());
    QRect shown = content;
    int x = point.x() - content.left(), y = point.y() - content.top();
    int third_width = content.width() / 3, third_height = content.height() / 3;
    bool is_middle = x > third_width && x < content.width() - third_width && y > third_height && y < content.height() - third_height;
    if (is_middle && from >= 0) {
        hide_drop_indicator();
        return;
    }

    if (is_middle) {
        tab_drag.target = DROP_INTO_GROUP;
    } else if (x <= third_width) {
        tab_drag.target = DROP_LEFT;
        shown.setWidth(content.width() / 2);
    } else if (x >= content.width() - third_width) {
        tab_drag.target = DROP_RIGHT;
        shown.setLeft(content.left() + content.width() / 2);
    } else if (y <= third_height) {
        tab_drag.target = DROP_UP;
        shown.setHeight(content.height() / 2);
    } else {
        tab_drag.target = DROP_DOWN;
        shown.setTop(content.top() + content.height() / 2);
    }
    tab_drag.target_group = group;
    show_drop_indicator(*window, shown, false);
}

// The drag starts once the mouse is far enough from the press: the tab's picture follows the cursor, and the bar
// takes the keyboard, so Escape cancels.
static void start_tab_drag(TabGroup *group, QPoint global)
{
    QTabBar *bar = group->tabBar();
    QRect tab = bar->tabRect(group->indexOf(tab_drag.view));
    tab_drag.is_dragging = true;
    tab_drag.grab_offset = bar->mapFromGlobal(tab_drag.press_position) - tab.topLeft();
    tab_drag.ghost = new QLabel(nullptr, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
    tab_drag.ghost->setAttribute(Qt::WA_ShowWithoutActivating);
    tab_drag.ghost->setPixmap(bar->grab(tab));
    tab_drag.ghost->setWindowOpacity(0.8);
    tab_drag.ghost->adjustSize();
    tab_drag.ghost->show();
    bar->grabKeyboard();
    update_tab_drag(global);
}

static void end_tab_drag(QTabBar *bar)
{
    hide_drop_indicator();
    delete tab_drag.ghost;
    if (tab_drag.is_dragging)
        bar->releaseKeyboard();
    tab_drag = TabDragState();
}

// The tab goes where the drag showed. A new window opens with the tab under the cursor where it was dropped. A window
// a drag leaves without tabs closes, unless its output pane shows.
static void drop_tab(TextView *view, DropTarget target, TabGroup *group, int index, QPoint global, QPoint grab_offset)
{
    EditorWindow &from = window_of(view);
    switch (target) {
        case DROP_NONE:
            return;

        case DROP_TAB_BAR: move_tab(view, group, index); break;
        case DROP_INTO_GROUP: move_tab(view, group, group->count() ? group->currentIndex() + 1 : 0); break;
        case DROP_LEFT: move_tab(view, split_group(window_of(group), group, Qt::Horizontal, false), 0); break;
        case DROP_RIGHT: move_tab(view, split_group(window_of(group), group, Qt::Horizontal, true), 0); break;
        case DROP_UP: move_tab(view, split_group(window_of(group), group, Qt::Vertical, false), 0); break;
        case DROP_DOWN: move_tab(view, split_group(window_of(group), group, Qt::Vertical, true), 0); break;

        // The window's frame and its layout are known once it exists, before it shows, so it opens in place.
        case DROP_NEW_WINDOW: {
            EditorWindow *window = create_window();
            window->resize(from.size());
            move_tab(view, window->active_group, 0);
            window->winId();
            window->layout()->activate();
            QMargins frame = window->windowHandle()->frameMargins();
            QPoint tab_in_window = window->centralWidget()->pos();
            window->move(global - grab_offset - tab_in_window - QPoint(frame.left(), frame.top()));
            window->show();
            window->raise();
            window->activateWindow();
            break;
        }
    }

    bool is_from_empty = is_last_group(from) && from.active_group->count() == 0;
    if (&window_of(view) != &from && is_from_empty && !(from.run_pane && from.run_pane->isVisible())) {
        from.close_approved = true;
        from.close();
    }
}

// A press on a tab, then the mouse moving far enough with the button down, drags the tab. Without a drag, the
// release gives the tab focus, so its group becomes active. A middle click closes a tab.
bool TabGroup::eventFilter(QObject *object, QEvent *event)
{
    QTabBar *bar = tabBar();
    if (object != bar)
        return false;

    switch (event->type()) {
        case QEvent::MouseButtonPress: {
            QMouseEvent *mouse = static_cast<QMouseEvent *>(event);
            int index = bar->tabAt(mouse->position().toPoint());
            if (mouse->button() == Qt::MiddleButton) {
                if (index >= 0)
                    tab_close_requested(index);
                return true;
            }
            if (mouse->button() == Qt::LeftButton && index >= 0) {
                tab_drag.view = static_cast<TextView *>(widget(index));
                tab_drag.press_position = mouse->globalPosition().toPoint();
            }
            return false;
        }

        case QEvent::MouseMove: {
            QMouseEvent *mouse = static_cast<QMouseEvent *>(event);
            if (!tab_drag.view)
                return false;

            // The button came up where the bar couldn't hear it, as when another program took the mouse.
            if (!(mouse->buttons() & Qt::LeftButton)) {
                end_tab_drag(bar);
                return false;
            }

            QPoint global = mouse->globalPosition().toPoint();
            if (!tab_drag.is_dragging) {
                if ((global - tab_drag.press_position).manhattanLength() < QApplication::startDragDistance())
                    return false;
                start_tab_drag(this, global);
                return true;
            }
            update_tab_drag(global);
            return true;
        }

        case QEvent::MouseButtonRelease: {
            QMouseEvent *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() != Qt::LeftButton || !tab_drag.view)
                return false;

            if (!tab_drag.is_dragging) {
                end_tab_drag(bar);
                if (currentWidget())
                    currentWidget()->setFocus(Qt::MouseFocusReason);
                return false;
            }

            TextView *view = tab_drag.view;
            DropTarget target = tab_drag.target;
            TabGroup *group = tab_drag.target_group;
            int index = tab_drag.target_index;
            QPoint grab_offset = tab_drag.grab_offset;
            end_tab_drag(bar);
            drop_tab(view, target, group, index, mouse->globalPosition().toPoint(), grab_offset);
            return false;
        }

        case QEvent::KeyPress:
            if (tab_drag.is_dragging && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
                end_tab_drag(bar);
                return true;
            }
            return false;

        default:
            return false;
    }
}

void GroupSplitterHandle::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), palette().window());
    QColor tint = palette().color(QPalette::WindowText);
    tint.setAlpha(22);
    if (orientation() == Qt::Horizontal)
        painter.fillRect(QRect(width() / 2, 0, 1, height()), tint);
    else
        painter.fillRect(QRect(0, height() / 2, width(), 1), tint);
}

void GroupSplitterHandle::mouseDoubleClickEvent(QMouseEvent *)
{
    splitter()->setSizes(QList<int>(splitter()->count(), 1));
}

void EditorWindow::language_chosen(int row)
{
    TextView *view = active_view(*this);
    if (!view)
        return;

    set_language_mode(view->document, Language(language_picker->itemData(row).toInt()));
    update_language_picker(*this);
    view->setFocus();
}

// A slider moved: the appearance takes every slider's value, and the windows show it a moment later, so dragging
// doesn't restyle the text at every step.
void EditorWindow::timerEvent(QTimerEvent *event)
{
#ifdef SHOWS_MEMORY
    if (event->timerId() == memory_timer) {
        update_memory(*this);
        return;
    }
#endif

    QMainWindow::timerEvent(event);
}

// Control and the wheel over a tab zoom, a step per notch. A finer wheel adds up to notches, and the sum starts over
// when the wheel turns without Control.
bool EditorWindow::eventFilter(QObject *object, QEvent *event)
{
    // The find bar keeps to the top right of the active group as it moves and resizes.
    if ((event->type() == QEvent::Resize || event->type() == QEvent::Move) && find_bar && object == active_group)
        place_find_bar(*this);

    // In the find bar's fields, Return finds the next match, or the one before with Shift, or in the replace field
    // replaces. Escape closes the bar.
    if (event->type() == QEvent::KeyPress && find_bar && (object == find_field || object == replace_field)) {
        QKeyEvent *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape) {
            hide_find_bar(*this);
            return true;
        }
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            if (object == replace_field)
                replace_match(*this);
            else
                find_match(*this, key->modifiers() & Qt::ShiftModifier);
            return true;
        }
    }

    // A double click in a preview, but on a link, puts the caret at the start of the line there, in the tab it follows,
    // with focus, as VS Code does. The preview still gets it, and selects the word.
    if (event->type() == QEvent::MouseButtonDblClick) {
        MarkdownPreview *preview = dynamic_cast<MarkdownPreview *>(object->parent());
        TextView *view = preview ? previewed_view(*pane_of(preview)) : nullptr;
        if (view && preview->hover.link_part == UINT64_MAX) {
            float y = float(static_cast<QMouseEvent *>(event)->position().y()) + float(preview->verticalScrollBar()->value());
            uint32_t line = qMin(markdown_line_at_y(*preview, y), line_count(*view) - 1);
            set_selection(*view, line_start(*view, line), line_start(*view, line));
            select_tab(*this, view);
        }
    }

    if (event->type() != QEvent::Wheel)
        return QMainWindow::eventFilter(object, event);

    QWheelEvent *wheel = static_cast<QWheelEvent *>(event);
    int delta = wheel->angleDelta().y();
    if (wheel->modifiers() != Qt::ControlModifier || delta == 0) {
        wheel_zoom = 0;
        return QMainWindow::eventFilter(object, event);
    }

    wheel_zoom += delta;
    int steps = wheel_zoom / 120;
    wheel_zoom %= 120;
    if (steps != 0)
        zoom(editor_settings.font_size + steps);
    wheel->accept();
    return true;
}

// Closing the last window quits, and the session keeps its tabs as they are. Closing a window while others stay
// open, or quitting without a session, asks about its changed tabs, unless Exit did already.
void EditorWindow::closeEvent(QCloseEvent *event)
{
    bool is_last_window = true;
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        EditorWindow *other = dynamic_cast<EditorWindow *>(widget);
        if (other && other != this && other->isVisible())
            is_last_window = false;
    }

    bool may_close = close_approved || (is_last_window && end_session());
    if (!may_close && !confirm_close(*this, false)) {
        event->ignore();
        return;
    }

    if (run_pane)
        shut_down_run(*run_pane);
    event->accept();
}

// The local files a drag carries.
static QStringList dropped_files(const QMimeData *mime)
{
    QStringList paths;
    for (const QUrl &url : mime->urls()) {
        QString path = url.toLocalFile();
        if (!path.isEmpty() && QFileInfo(path).isFile())
            paths.append(path);
    }

    return paths;
}

void EditorWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (dropped_files(event->mimeData()).isEmpty()) {
        event->ignore();
        return;
    }

    dragMoveEvent(event);
}

// Files dragged in are copied, never moved, so the file manager leaves them where they are.
void EditorWindow::dragMoveEvent(QDragMoveEvent *event)
{
    if (!(event->possibleActions() & Qt::CopyAction)) {
        event->ignore();
        return;
    }

    event->setDropAction(Qt::CopyAction);
    event->accept();
}

// The files open after the drop is done, so the file manager isn't left waiting on a message about one that can't.
// Images dropped on a Markdown tab's text are linked where the mouse is instead.
void EditorWindow::dropEvent(QDropEvent *event)
{
    QStringList paths = dropped_files(event->mimeData());
    if (paths.isEmpty()) {
        event->ignore();
        return;
    }

    event->setDropAction(Qt::CopyAction);
    event->accept();
    QWidget *target = childAt(event->position().toPoint());
    TextView *view = target ? dynamic_cast<TextView *>(target->parentWidget()) : nullptr;
    if (view && view->document.text.language == Language::Markdown) {
        uint32_t offset = hit_test(*view, content_point(*view, view->viewport()->mapFrom(this, event->position())));
        set_selection(*view, offset, offset);
        QStringList images;
        for (qsizetype index = paths.size(); index > 0; --index) {
            if (is_image_file(paths[index - 1])) {
                images.prepend(paths[index - 1]);
                paths.removeAt(index - 1);
            }
        }
        link_images(*view, images, QImage());
        select_tab(*this, view);
    }
    dropped_paths += paths;
    QTimer::singleShot(0, this, &EditorWindow::open_dropped_files);
}

void EditorWindow::open_dropped_files()
{
    QStringList paths = dropped_paths;
    dropped_paths.clear();
    open_files(*this, paths);
}

// The arrow left of the find bar shows or hides the replace row.
void EditorWindow::replace_toggled()
{
    bool is_shown = replace_toggle->isChecked();
    replace_toggle->setArrowType(is_shown ? Qt::DownArrow : Qt::RightArrow);
    replace_field->setVisible(is_shown);
    replace_buttons->setVisible(is_shown);
    place_find_bar(*this);
}

// The query or an option changed: the expression compiles again and is counted again, and the current tab selects the
// first match from where its selection starts, so a longer query keeps the match in place.
void EditorWindow::find_query_changed()
{
    compile_search_expression(find_expression, view_of(find_field->text()), regular_expression_button->isChecked(),
                              match_case_button->isChecked(), whole_word_button->isChecked());
    counted_view = nullptr;

    TextView *view = active_view(*this);
    if (found_preview && has_find_search(*this))
        select_markdown_match(*found_preview, find_expression, false, true);
    else if (view && has_find_search(*this))
        select_match(*view, find_expression, selection_start(*view), false, find_bar_cover(*this, *view));
    show_find_matches(*this);
}

// Vim's :w, :wq, :q, :sav, :bn and :bp. They wait for the key that typed them to finish, since closing a tab deletes
// its view. :bn and :bp go through the tabs of the view's group.
void EditorWindow::run_vim_action()
{
    std::vector<TabGroup *> groups;
    collect_groups(root_splitter, groups);
    TextView *view = nullptr;
    for (TabGroup *group : groups) {
        for (int index = 0; index < group->count() && !view; ++index) {
            TextView *tab = static_cast<TextView *>(group->widget(index));
            if (tab->vim_action_waiting)
                view = tab;
        }
    }
    if (!view)
        return;

    view->vim_action_waiting = false;
    TabGroup *group = group_of(view);
    int index = group->indexOf(view), count = group->count();
    switch (view->vim_action) {
        case Vim::Action::Save: save_tab(*this, view, false); break;
        case Vim::Action::SaveAs: save_tab(*this, view, true); break;
        case Vim::Action::Close: close_tab(*this, view, !view->vim_action_force); break;
        case Vim::Action::NextWindow: group->setCurrentIndex((index + 1) % count); break;
        case Vim::Action::PreviousWindow: group->setCurrentIndex((index + count - 1) % count); break;

        case Vim::Action::SaveClose:
            if (save_tab(*this, view, false))
                close_tab(*this, view, false);
            break;

        // :w with a name writes a copy there, next to the file.
        case Vim::Action::WriteCopy: {
            QString path = QFileInfo(view->document.file_path).dir().absoluteFilePath(qstring_of(view->vim_action_text));
            QString error = write_file(*view, path);
            if (!error.isEmpty())
                show_warning(*this, QStringLiteral("Could Not Save"), QStringLiteral("%1 — %2").arg(QDir::toNativeSeparators(path), error), QString());
            break;
        }

        default:
            break;
    }
}
