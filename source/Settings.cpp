// The user's settings file, for both frontends. See Settings.hpp.

#include "Settings.hpp"

#include <charconv>
#include <cstdio>
#include <fstream>

static std::string_view trim_spaces(std::string_view text)
{
    size_t first = 0, last = text.size();
    while (first < last && (text[first] == ' ' || text[first] == '\t'))
        first += 1;
    while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t' || text[last - 1] == '\r'))
        last -= 1;
    return text.substr(first, last - first);
}

// Leaves value as it was when the text isn't a whole number.
static void read_setting_int(std::string_view text, int &value)
{
    int number;
    std::from_chars_result result = std::from_chars(text.data(), text.data() + text.size(), number);
    if (result.ec == std::errc() && result.ptr == text.data() + text.size())
        value = number;
}

static void read_setting_int64(std::string_view text, int64_t &value)
{
    int64_t number;
    std::from_chars_result result = std::from_chars(text.data(), text.data() + text.size(), number);
    if (result.ec == std::errc() && result.ptr == text.data() + text.size())
        value = number;
}

static void read_setting_bool(std::string_view text, bool &value)
{
    if (text == "true")
        value = true;
    else if (text == "false")
        value = false;
}

// The next "name = value" line from at on, which moves past it. Lines without '=' are skipped. False at the end.
static bool read_setting_line(std::string_view bytes, size_t &at, std::string_view &name, std::string_view &value)
{
    while (at < bytes.size()) {
        size_t line_end = bytes.find('\n', at);
        if (line_end == std::string_view::npos)
            line_end = bytes.size();
        std::string_view line = bytes.substr(at, line_end - at);
        at = line_end + 1;

        size_t equals = line.find('=');
        if (equals != std::string_view::npos) {
            name = trim_spaces(line.substr(0, equals));
            value = trim_spaces(line.substr(equals + 1));
            return true;
        }
    }

    return false;
}

void read_settings(const fs::path &path, EditorSettings &settings)
{
    std::string bytes;
    if (!read_file(path, bytes))
        return;

    size_t at = 0;
    std::string_view name, value;
    while (read_setting_line(bytes, at, name, value)) {
        if (name == "theme")
            settings.theme_name.assign(value);
        else if (name == "font")
            settings.font_name.assign(value);
        else if (name == "font_size")
            read_setting_int(value, settings.font_size);
        else if (name == "line_height")
            read_setting_int(value, settings.line_height);
        else if (name == "show_line_numbers")
            read_setting_bool(value, settings.show_line_numbers);
        else if (name == "vim_mode")
            read_setting_bool(value, settings.vim_mode);
        else if (name == "vim_control_keys")
            settings.vim.control_keys.assign(value);
        else if (name == "vim_ignore_case")
            read_setting_bool(value, settings.vim.ignore_case);
        else if (name == "vim_smart_case")
            read_setting_bool(value, settings.vim.smart_case);
        else if (name == "vim_highlight_search")
            read_setting_bool(value, settings.vim.highlight_search);
        else if (name == "vim_incremental_search")
            read_setting_bool(value, settings.vim.incremental_search);
        else if (name == "vim_system_clipboard")
            read_setting_bool(value, settings.vim.system_clipboard);
        else if (name == "vim_flash_yank")
            read_setting_bool(value, settings.vim.flash_yank);
        else if (name == "vim_relative_line_numbers")
            read_setting_bool(value, settings.vim.relative_line_numbers);
        else if (name == "text_stroke")
            read_setting_int(value, settings.text_appearance.stroke);
        else if (name == "text_saturation")
            read_setting_int(value, settings.text_appearance.saturation);
        else if (name == "text_brightness")
            read_setting_int(value, settings.text_appearance.brightness);
        else if (name == "text_contrast")
            read_setting_int(value, settings.text_appearance.contrast);
    }
}

bool write_settings(const fs::path &path, const EditorSettings &settings)
{
    // Theme and font names are short; a longer one, which no theme or font family has, is cut, and so is a longer list
    // of Control keys than Vim has.
    const TextAppearance &text = settings.text_appearance;
    const VimSettings &vim = settings.vim;
    char bytes[1024];
    int length = std::snprintf(bytes, sizeof bytes,
                               "theme = %.100s\nfont = %.100s\nfont_size = %d\nline_height = %d\nshow_line_numbers = %s\n"
                               "vim_mode = %s\nvim_control_keys = %.30s\nvim_ignore_case = %s\nvim_smart_case = %s\n"
                               "vim_highlight_search = %s\nvim_incremental_search = %s\nvim_system_clipboard = %s\n"
                               "vim_flash_yank = %s\nvim_relative_line_numbers = %s\n"
                               "text_stroke = %d\ntext_saturation = %d\ntext_brightness = %d\ntext_contrast = %d\n",
                               settings.theme_name.c_str(), settings.font_name.c_str(), settings.font_size, settings.line_height,
                               settings.show_line_numbers ? "true" : "false", settings.vim_mode ? "true" : "false",
                               vim.control_keys.c_str(), vim.ignore_case ? "true" : "false", vim.smart_case ? "true" : "false",
                               vim.highlight_search ? "true" : "false", vim.incremental_search ? "true" : "false",
                               vim.system_clipboard ? "true" : "false", vim.flash_yank ? "true" : "false",
                               vim.relative_line_numbers ? "true" : "false", text.stroke, text.saturation, text.brightness, text.contrast);

    // Written beside the file, then renamed over it.
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    fs::path temporary = path;
    temporary += ".new";
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file.write(bytes, length);
    file.close();
    if (!file)
        return false;

    fs::rename(temporary, path, error);
    return !error;
}
