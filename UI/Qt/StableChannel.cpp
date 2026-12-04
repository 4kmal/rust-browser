/*
 * Copyright (c) 2026-present, the Oxide contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Vector.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/PageCard.h>
#include <UI/Qt/StableChannel.h>

#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QTimer>

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>
#    include <objbase.h>
#    include <shobjidl.h>
#    pragma comment(lib, "ole32.lib")
#    pragma comment(lib, "shell32.lib")
#endif

namespace Ladybird::StableChannel {

#if defined(AK_OS_WINDOWS)

// What the launcher does when the browser ends with these (Fork/stable/crates/oxide/src/app.rs).
static constexpr int EXIT_RESTART = 90;
static constexpr int EXIT_RESTART_TO_UPDATE = 91;
static constexpr int EXIT_ROLL_BACK = 92;

// Marks the page cards this file shows, with what each is for.
static constexpr auto CARD_PROPERTY = "oxideCard";

static QString s_stable_directory;
static int s_requested_exit_status = 0;
static QJsonObject s_status;
static QAction* s_roll_back_action = nullptr;

static bool is_active()
{
    return !s_stable_directory.isEmpty();
}

static QString stable_path(QString const& name)
{
    return QDir(s_stable_directory).filePath(name);
}

static QJsonObject read_json_object(QString const& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    auto document = QJsonDocument::fromJson(file.readAll());
    return document.isObject() ? document.object() : QJsonObject {};
}

// The browser is prefs.json's only writer, and the launcher its reader.
static void set_pref(QString const& key, QString const& value)
{
    auto prefs = read_json_object(stable_path(QStringLiteral("prefs.json")));
    if (value.isEmpty())
        prefs.remove(key);
    else
        prefs[key] = value;
    QSaveFile file(stable_path(QStringLiteral("prefs.json")));
    if (!file.open(QIODevice::WriteOnly))
        return;
    file.write(QJsonDocument(prefs).toJson());
    file.commit();
}

static QString short_commit(QJsonObject const& release)
{
    return release[QStringLiteral("commit")].toString().left(7);
}

// "227cc75 · windows-perf · 04/12/2026 09:30"
static QString describe_build(QJsonObject const& release)
{
    auto text = QStringLiteral("%1 · %2").arg(short_commit(release), release[QStringLiteral("branch")].toString());
    auto published = QDateTime::fromString(release[QStringLiteral("publishedAt")].toString(), Qt::ISODate);
    if (published.isValid())
        text += QStringLiteral(" · ") + QLocale().toString(published.toLocalTime(), QLocale::ShortFormat);
    if (release[QStringLiteral("dirty")].toBool())
        text += QStringLiteral(" · with uncommitted changes");
    return text;
}

static QStringList notes_of(QJsonObject const& release)
{
    QStringList notes;
    for (auto const& note : release[QStringLiteral("notes")].toArray())
        notes.append(note.toString());
    return notes;
}

static BrowserWindow* window_for_dialogs()
{
    return Application::the().active_window_if_any();
}

static void show_whats_new(QJsonObject const& release, QString const& title)
{
    auto notes = notes_of(release);
    auto text = describe_build(release) + QStringLiteral("\n\n");
    if (notes.isEmpty())
        text += QStringLiteral("This build has no notes.");
    for (auto const& note : notes)
        text += QStringLiteral("• %1\n").arg(note);
    QMessageBox box(QMessageBox::Information, title, text.trimmed(), QMessageBox::Ok, window_for_dialogs());
    box.setTextFormat(Qt::PlainText);
    box.exec();
}

static Vector<BrowserWindow*> browser_windows()
{
    Vector<BrowserWindow*> windows;
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (auto* window = qobject_cast<BrowserWindow*>(widget); window && window->isVisible())
            windows.append(window);
    }
    return windows;
}

static QFrame* card_in(BrowserWindow& window)
{
    for (auto* frame : window.findChildren<QFrame*>()) {
        if (frame->property(CARD_PROPERTY).isValid())
            return frame;
    }
    return nullptr;
}

// Removes the cards whose purpose starts with the prefix ("ready:", "notice:"), or all of them for an empty one.
static void remove_cards(QString const& prefix)
{
    for (auto* window : browser_windows()) {
        for (auto* frame : window->findChildren<QFrame*>()) {
            auto purpose = frame->property(CARD_PROPERTY);
            if (purpose.isValid() && purpose.toString().startsWith(prefix)) {
                frame->setProperty(CARD_PROPERTY, QVariant {});
                frame->deleteLater();
            }
        }
    }
}

static void show_card(BrowserWindow& window, QString const& purpose, QString const& title, QString const& text, Vector<PageCard::Button> buttons)
{
    if (auto* existing = card_in(window)) {
        if (existing->property(CARD_PROPERTY).toString() == purpose)
            return;
        // The new card takes the slot of the old one, which goes.
        existing->setProperty(CARD_PROPERTY, QVariant {});
    }
    window.show_page_card(BrowserWindow::PageCardSlot::Update, title, text, move(buttons));

    // The card just made is the newest of the window's cards with this title.
    QFrame* card = nullptr;
    for (auto* frame : window.findChildren<QFrame*>()) {
        if (frame->objectName() == QStringLiteral("LadybirdPageCard") && frame->accessibleName() == title && !frame->property(CARD_PROPERTY).isValid())
            card = frame;
    }
    if (!card)
        return;
    card->setProperty(CARD_PROPERTY, purpose);
    // Release notes are commit subjects, never markup.
    if (auto* label = card->findChild<QLabel*>(QStringLiteral("LadybirdPageCardText")))
        label->setTextFormat(Qt::PlainText);
}

static void request_restart(int exit_status)
{
    s_requested_exit_status = exit_status;
    remove_cards({});
    Application::the().restart();
}

static QString card_text(QJsonObject const& release)
{
    auto text = describe_build(release);
    auto notes = notes_of(release);
    for (qsizetype i = 0; i < min<qsizetype>(notes.size(), 3); ++i)
        text += QStringLiteral("\n• %1").arg(notes[i]);
    if (notes.size() > 3)
        text += QStringLiteral("\n…and %1 more").arg(notes.size() - 3);
    return text;
}

static void show_ready_cards(QJsonObject const& ready)
{
    auto id = ready[QStringLiteral("id")].toString();
    auto version = ready[QStringLiteral("productVersion")].toString();
    auto current_version = s_status[QStringLiteral("current")].toObject()[QStringLiteral("productVersion")].toString();
    auto title = version == current_version ? QStringLiteral("A new Oxide build is ready to install") : QStringLiteral("Oxide %1 is ready to install").arg(version);
    auto text = card_text(ready);

    for (auto* window : browser_windows()) {
        Vector<PageCard::Button> buttons;
        buttons.append({ QStringLiteral("Restart to update"), PageCard::ButtonRole::Primary, [] { request_restart(EXIT_RESTART_TO_UPDATE); } });
        buttons.append({ QStringLiteral("What's new"), PageCard::ButtonRole::Secondary, [ready] { show_whats_new(ready, QStringLiteral("What's new in this update")); } });
        buttons.append({ QStringLiteral("Later"), PageCard::ButtonRole::Secondary, [id] {
                            set_pref(QStringLiteral("laterFor"), id);
                            remove_cards(QStringLiteral("ready:"));
                        } });
        show_card(*window, QStringLiteral("ready:") + id, title, text, move(buttons));
    }
}

static void show_notice(QJsonObject const& notice)
{
    auto id = notice[QStringLiteral("id")].toString();
    auto purpose = QStringLiteral("notice:") + id;
    auto windows = browser_windows();
    for (auto* window : windows) {
        if (auto* card = card_in(*window); card && card->property(CARD_PROPERTY).toString() == purpose)
            return;
    }
    auto* window = Application::the().active_window_if_any();
    if (!window || !window->isVisible())
        window = windows.is_empty() ? nullptr : windows.first();
    if (!window)
        return;

    auto kind = notice[QStringLiteral("kind")].toString();
    auto to = notice[QStringLiteral("to")].toObject();
    auto from = notice[QStringLiteral("from")].toObject();
    auto from_commit = from.isEmpty() ? QStringLiteral("unknown") : short_commit(from);
    QString title;
    QString text;
    if (kind == QStringLiteral("updated")) {
        title = QStringLiteral("Oxide restarted on a new build");
        text = QStringLiteral("Now %1. Before: %2.").arg(describe_build(to), from_commit);
    } else if (kind == QStringLiteral("rolledBack")) {
        title = QStringLiteral("Oxide went back to the previous build");
        text = QStringLiteral("Now %1. Build %2 will not be offered again.").arg(describe_build(to), from_commit);
    } else {
        title = QStringLiteral("Oxide went back to the previous build");
        text = QStringLiteral("Build %1 did not start, so Oxide went back to %2. It will not be offered again.").arg(from_commit, describe_build(to));
    }

    Vector<PageCard::Button> buttons;
    if (kind == QStringLiteral("updated")) {
        buttons.append({ QStringLiteral("What's new"), PageCard::ButtonRole::Secondary, [id, to] {
                            set_pref(QStringLiteral("seenNotice"), id);
                            show_whats_new(to, QStringLiteral("What's new in this build"));
                        } });
    }
    buttons.append({ QStringLiteral("OK"), PageCard::ButtonRole::Primary, [id] { set_pref(QStringLiteral("seenNotice"), id); } });
    show_card(*window, purpose, title, text, move(buttons));
}

static void update_menu()
{
    if (!s_roll_back_action)
        return;
    auto previous = s_status[QStringLiteral("previous")].toObject();
    s_roll_back_action->setEnabled(!previous.isEmpty());
    s_roll_back_action->setText(previous.isEmpty() ? QStringLiteral("Roll Back to Previous Build…") : QStringLiteral("Roll Back to Build %1…").arg(short_commit(previous)));
}

static void tick()
{
    auto status = read_json_object(stable_path(QStringLiteral("status.json")));
    if (status.isEmpty())
        return;
    s_status = status;
    update_menu();

    auto& application = Application::the();
    if (application.is_quit_in_progress() || application.is_finishing_quit())
        return;
    // A page or the downloads prompt canceled the quit, and with it the restart.
    s_requested_exit_status = 0;

    auto prefs = read_json_object(stable_path(QStringLiteral("prefs.json")));
    auto ready = status[QStringLiteral("ready")].toObject();
    auto ready_id = ready[QStringLiteral("id")].toString();
    if (!ready_id.isEmpty() && prefs[QStringLiteral("laterFor")].toString() != ready_id) {
        remove_cards(QStringLiteral("notice:"));
        show_ready_cards(ready);
        return;
    }
    remove_cards(QStringLiteral("ready:"));

    auto notice = status[QStringLiteral("notice")].toObject();
    auto notice_id = notice[QStringLiteral("id")].toString();
    if (notice_id.isEmpty() || prefs[QStringLiteral("seenNotice")].toString() == notice_id) {
        remove_cards(QStringLiteral("notice:"));
        return;
    }
    show_notice(notice);
}

static void check_for_updates()
{
    set_pref(QStringLiteral("laterFor"), {});
    auto event_name = qEnvironmentVariable("OXIDE_CHECK_EVENT");
    if (!event_name.isEmpty()) {
        if (auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, reinterpret_cast<LPCWSTR>(event_name.utf16()))) {
            SetEvent(event);
            CloseHandle(event);
        }
    }
    // The launcher reads the feed within moments; a release it finds shows as a card on its own.
    QTimer::singleShot(3000, QApplication::instance(), [] {
        tick();
        if (!s_status[QStringLiteral("ready")].toObject().isEmpty())
            return;
        auto state = s_status[QStringLiteral("state")].toString();
        if (state == QStringLiteral("error")) {
            QMessageBox::warning(window_for_dialogs(), QStringLiteral("Oxide"), QStringLiteral("Oxide could not check for updates.\n\n%1").arg(s_status[QStringLiteral("error")].toString()));
            return;
        }
        if (state == QStringLiteral("staging")) {
            QMessageBox::information(window_for_dialogs(), QStringLiteral("Oxide"), QStringLiteral("A new build of Oxide is being installed. Oxide tells you when it is ready."));
            return;
        }
        QMessageBox::information(window_for_dialogs(), QStringLiteral("Oxide"), QStringLiteral("You have the newest build of Oxide.\n\n%1").arg(describe_build(s_status[QStringLiteral("current")].toObject())));
    });
}

static void confirm_roll_back()
{
    auto previous = s_status[QStringLiteral("previous")].toObject();
    if (previous.isEmpty())
        return;
    auto current = s_status[QStringLiteral("current")].toObject();
    QMessageBox box(QMessageBox::Question, QStringLiteral("Roll back Oxide"),
        QStringLiteral("Go back to the previous build, %1?\n\nOxide restarts, and your windows and tabs reopen, except private ones. This build, %2, will not be offered again.")
            .arg(describe_build(previous), short_commit(current)),
        QMessageBox::Cancel, window_for_dialogs());
    box.setTextFormat(Qt::PlainText);
    auto* roll_back = box.addButton(QStringLiteral("Roll Back and Restart"), QMessageBox::AcceptRole);
    box.exec();
    if (box.clickedButton() == roll_back)
        request_restart(EXIT_ROLL_BACK);
}

static void add_menu_items()
{
    auto* menu = Application::the().help_menu();
    if (!menu)
        return;
    menu->addSeparator();
    auto* check = menu->addAction(QStringLiteral("Check for Oxide Updates"));
    QObject::connect(check, &QAction::triggered, check, [] { check_for_updates(); });
    auto* whats_new = menu->addAction(QStringLiteral("What's New in This Build"));
    QObject::connect(whats_new, &QAction::triggered, whats_new, [] {
        show_whats_new(s_status[QStringLiteral("current")].toObject(), QStringLiteral("What's new in this build"));
    });
    s_roll_back_action = menu->addAction(QStringLiteral("Roll Back to Previous Build…"));
    QObject::connect(s_roll_back_action, &QAction::triggered, s_roll_back_action, [] { confirm_roll_back(); });
}

// Everything after the program's own path in this process's command line, exactly as it was given.
static QString arguments_as_given()
{
    QString line = QString::fromWCharArray(GetCommandLineW());
    qsizetype position = 0;
    if (line.startsWith(QLatin1Char('"'))) {
        position = line.indexOf(QLatin1Char('"'), 1);
        position = position < 0 ? line.size() : position + 1;
    } else {
        while (position < line.size() && line[position] != QLatin1Char(' ') && line[position] != QLatin1Char('\t'))
            ++position;
    }
    return line.mid(position);
}

Optional<int> early_init()
{
    if (auto directory = qEnvironmentVariable("OXIDE_STABLE_DIR"); !directory.isEmpty()) {
        s_stable_directory = directory;
        // The taskbar groups the windows with the launcher's shortcut, and pins the launcher, not this build's program.
        auto app_user_model_id = qEnvironmentVariable("OXIDE_APP_USER_MODEL_ID", QStringLiteral("Oxide.Browser"));
        SetCurrentProcessExplicitAppUserModelID(reinterpret_cast<PCWSTR>(app_user_model_id.utf16()));
        return {};
    }

    // A packaged copy lives in <stable>\app\versions\<id>\bin, beside its release.json, below the launcher.
    static constexpr DWORD module_path_capacity = 32768;
    wchar_t module_path[module_path_capacity];
    auto length = GetModuleFileNameW(nullptr, module_path, module_path_capacity);
    if (length == 0 || length >= module_path_capacity)
        return {};
    QDir bin = QFileInfo(QString::fromWCharArray(module_path, length)).absoluteDir();
    auto release = QDir::cleanPath(bin.filePath(QStringLiteral("../release.json")));
    auto launcher = QDir::toNativeSeparators(QDir::cleanPath(bin.filePath(QStringLiteral("../../../Oxide.exe"))));
    if (!QFile::exists(release) || !QFile::exists(launcher))
        return {};

    auto command_line = QStringLiteral("\"%1\"").arg(launcher) + arguments_as_given();
    STARTUPINFOW startup_info {};
    startup_info.cb = sizeof(startup_info);
    PROCESS_INFORMATION process_information {};
    if (!CreateProcessW(reinterpret_cast<LPCWSTR>(launcher.utf16()), reinterpret_cast<LPWSTR>(command_line.data()), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup_info, &process_information))
        return {};
    CloseHandle(process_information.hThread);
    CloseHandle(process_information.hProcess);
    return 0;
}

void start()
{
    if (!is_active())
        return;

    // Tells the launcher that the browser is up, so that it hands over links that arrived meanwhile. The taskbar
    // identity this process has is only readable from within it, so it is reported here too.
    QJsonObject browser { { QStringLiteral("pid"), static_cast<qint64>(GetCurrentProcessId()) } };
    PWSTR app_user_model_id = nullptr;
    if (SUCCEEDED(GetCurrentProcessExplicitAppUserModelID(&app_user_model_id)) && app_user_model_id) {
        browser[QStringLiteral("appUserModelId")] = QString::fromWCharArray(app_user_model_id);
        CoTaskMemFree(app_user_model_id);
    }
    QSaveFile record(stable_path(QStringLiteral("browser.json")));
    if (record.open(QIODevice::WriteOnly)) {
        record.write(QJsonDocument(browser).toJson(QJsonDocument::Compact));
        record.commit();
    }

    add_menu_items();
    auto* timer = new QTimer(QApplication::instance());
    timer->setInterval(1500);
    QObject::connect(timer, &QTimer::timeout, timer, [] { tick(); });
    timer->start();
    QTimer::singleShot(0, QApplication::instance(), [] { tick(); });
}

Optional<int> exit_status_for_restart()
{
    if (!is_active())
        return {};
    return s_requested_exit_status != 0 ? s_requested_exit_status : EXIT_RESTART;
}

QIcon const* window_icon(bool is_private)
{
    if (!is_active())
        return nullptr;
    static QIcon icon;
    static QIcon private_icon;
    auto& cached = is_private ? private_icon : icon;
    if (cached.isNull()) {
        QPixmap pixmap;
        QDir bin(QCoreApplication::applicationDirPath());
        if (!pixmap.load(bin.filePath(is_private ? QStringLiteral("../share/Oxide/oxide-private.png") : QStringLiteral("../share/Oxide/oxide.png"))))
            return nullptr;
        cached = QIcon(pixmap);
    }
    return &cached;
}

#else

Optional<int> early_init()
{
    return {};
}

void start()
{
}

Optional<int> exit_status_for_restart()
{
    return {};
}

QIcon const* window_icon(bool)
{
    return nullptr;
}

#endif

}
