// Retina Code, Qt frontend (Windows and Linux).
//
// This is the only file the Qt build compiles. It includes the shared editor code from source/
// and the Qt platform layer from source/qt/, so the whole program is one translation unit.

// Shared editor code.
#include "Languages.cpp"
#include "Lexer.cpp"
#include "TextBuffer.cpp"
#include "Typing.cpp"
#include "Vim.cpp"
#include "VimMulti.cpp"
#include "Cursors.cpp"
#include "RunText.cpp"
#include "Files.cpp"
#include "Run.cpp"
#include "Search.cpp"
#include "Settings.cpp"

// Qt platform layer.
#include "qt/RunPane.cpp"
#include "qt/TextView.cpp"
#include "qt/Window.cpp"

#include <QLockFile>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Retina Code"));
    use_dark_widgets(app);

    // The settings and the session live in the program's data folder: %APPDATA%\Retina Code on Windows.
    QString data_folder = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    settings_path = fs_path(data_folder) / "settings.ini";
    load_editor_settings();

    // One process at a time keeps the session, written a second after text stops changing and as the program quits.
    // Another one, started while it runs, asks about changed tabs as it quits. Every process checks its tabs' files
    // each second while it's in front, and as it comes to the front.
    QDir().mkpath(data_folder);
    QLockFile session_lock(data_folder + QStringLiteral("/session.lock"));
    session_lock.setStaleLockTime(0);
    if (session_lock.tryLock(0))
        start_session(data_folder);
    QTimer second_timer;
    QObject::connect(&second_timer, &QTimer::timeout, check_files_and_write_session);
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, application_state_changed);
    second_timer.start(1000);

    // The session's windows, or the sample files the first time. Files named on the command line open in the active
    // window, beside the session's tabs.
    QStringList files = app.arguments().mid(1);
    EditorWindow *window = restore_session();
    if (!window) {
        window = create_window();
        window->show();
        if (files.isEmpty())
            load_samples(*window);
    }
    open_files(*window, files);

    return app.exec();
}
