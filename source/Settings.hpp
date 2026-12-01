#pragma once

// The user's settings, for both frontends. They live in one small text file in the program's data folder, a line for
// each setting: "name = value". Reading keeps the defaults for settings the file doesn't have and skips lines it
// doesn't know; writing writes every setting.

#include "Files.hpp"

#include <string>

// How the editor's text is drawn, in percent. 100 changes nothing; stroke adds weight from 0.
struct TextAppearance {
    int stroke = 0;
    int saturation = 100;
    int brightness = 100;
    int contrast = 100;
};

struct EditorSettings {
    std::string theme_name;               // empty for the frontend's default theme
    int font_size = 12;                   // in logical pixels, which are points on macOS
    bool show_line_numbers = true;
    bool vim_mode = false;
    TextAppearance text_appearance;
};

// Fills settings from the file, leaving what it doesn't find as it was. A missing file leaves them all.
void read_settings(const fs::path &path, EditorSettings &settings);

// Writes the whole file, making its folder if needed. The file is replaced in one step, so a crash leaves the old one.
bool write_settings(const fs::path &path, const EditorSettings &settings);
