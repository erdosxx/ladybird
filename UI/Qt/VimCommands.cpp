/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Browser commands for keyboard navigation in the manner of Vimium C. A user script (see Services/Hub/UserScripts.h)
// handles the keys in the page and sends what only the browser can do through `ladybird.send(command, argument)`.
// Where no user script took the keys (an error page, a page whose script failed, no script at all), the keys that
// the page left unhandled are mapped to the same commands here.

#include <AK/Debug.h>
#include <LibCore/Environment.h>
#include <LibWebView/URL.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/TabBar.h>
#include <UI/Qt/WebContentView.h>

#include <QApplication>
#include <QClipboard>
#include <QKeyEvent>

namespace Ladybird {

static bool vim_debug_enabled()
{
    static bool enabled = Core::Environment::get("LADYBIRD_VIM_DEBUG"sv).has_value();
    return enabled;
}

static Optional<URL::URL> url_from_text(StringView text)
{
    auto trimmed = text.trim_whitespace();
    if (trimmed.is_empty())
        return {};
    return WebView::sanitize_url(trimmed, Application::settings().search_engine_settings().engine);
}

bool BrowserWindow::run_user_script_command(Tab& tab, StringView command, StringView argument)
{
    if (vim_debug_enabled())
        dbgln("vim: command '{}' argument '{}'", command, argument);

    auto index = tab_index(&tab);
    auto count = m_tabs_container->count();

    // Tabs.
    if (command == "nextTab"sv) {
        if (&tab == m_current_tab)
            open_next_tab();
    } else if (command == "previousTab"sv) {
        if (&tab == m_current_tab)
            open_previous_tab();
    } else if (command == "firstTab"sv) {
        if (count > 0)
            m_tabs_container->set_current_index(0);
    } else if (command == "lastTab"sv) {
        if (count > 0)
            m_tabs_container->set_current_index(count - 1);
    } else if (command == "visitPreviousTab"sv) {
        if (m_previous_tab && tab_index(m_previous_tab) != -1)
            m_tabs_container->set_current_tab(m_previous_tab);
    } else if (command == "removeTab"sv) {
        if (index != -1)
            request_to_close_tab(index);
    } else if (command == "restoreTab"sv) {
        Application::the().reopen_recently_closed_tab(this);
    } else if (command == "duplicateTab"sv) {
        duplicate_tab(tab);
    } else if (command == "createTab"sv) {
        // Vimium C's createTab opens its new tab page; with no URL, Ladybird's new tab page.
        auto url = url_from_text(argument);
        if (!url.has_value())
            url = Application::settings().new_tab_page_url();
        new_tab_from_url(*url, Web::HTML::ActivateTab::Yes, TabLocation::end());
    } else if (command == "openInNewTab"sv || command == "openInNewForegroundTab"sv) {
        if (auto url = url_from_text(argument); url.has_value()) {
            auto activate = command == "openInNewTab"sv ? Web::HTML::ActivateTab::No : Web::HTML::ActivateTab::Yes;
            new_tab_from_url(*url, activate, TabLocation::after_tab(tab));
        }
    }
    // The location bar, which is what Ladybird has of the Vomnibar.
    else if (command == "focusLocation"sv) {
        tab.focus_location_editor();
    } else if (command == "focusLocationInNewTab"sv) {
        open_new_tab();
    }
    // Bookmarks.
    else if (command == "bookmarks"sv) {
        tab.navigate(URL::URL::about("bookmarks"sv));
    } else if (command == "bookmarksInNewTab"sv) {
        new_tab_from_url(URL::URL::about("bookmarks"sv), Web::HTML::ActivateTab::Yes, TabLocation::end());
    } else if (command == "bookmarkPage"sv) {
        tab.show_bookmark_popover();
    }
    // The clipboard.
    else if (command == "copy"sv) {
        QApplication::clipboard()->setText(qstring_from_ak_string(argument));
    } else if (command == "copyCurrentUrl"sv) {
        QApplication::clipboard()->setText(qstring_from_ak_string(tab.view().url().serialize()));
    } else if (command == "openCopiedUrlInCurrentTab"sv) {
        if (auto url = url_from_text(ak_string_from_qstring(QApplication::clipboard()->text())); url.has_value())
            tab.view().load_from_user_input(*url);
    } else if (command == "openCopiedUrlInNewTab"sv) {
        if (auto url = url_from_text(ak_string_from_qstring(QApplication::clipboard()->text())); url.has_value())
            new_tab_from_url(*url, Web::HTML::ActivateTab::Yes, TabLocation::end());
    }
    // The page.
    else if (command == "reload"sv) {
        tab.view().reload();
    } else if (command == "hardReload"sv) {
        tab.view().reload(WebView::BypassCache::Yes);
    } else if (command == "goBack"sv) {
        tab.view().traverse_the_history_by_delta(-max(1, argument.to_number<int>().value_or(1)));
    } else if (command == "goForward"sv) {
        tab.view().traverse_the_history_by_delta(max(1, argument.to_number<int>().value_or(1)));
    } else if (command == "zoomIn"sv) {
        tab.view().zoom_in();
    } else if (command == "zoomOut"sv) {
        tab.view().zoom_out();
    } else if (command == "zoomReset"sv) {
        tab.view().reset_zoom();
    } else if (command == "viewSource"sv) {
        if (&tab == m_current_tab && tab.view().can_view_source())
            tab.view().view_source();
    } else if (command == "enterFindMode"sv) {
        tab.show_find_in_page();
    } else if (command == "performFind"sv || command == "performBackwardsFind"sv) {
        tab.repeat_find_in_page(command == "performBackwardsFind"sv);
    } else if (command == "log"sv) {
        dbgln("vim: {}", argument);
    } else {
        dbgln("vim: unknown command '{}'", command);
        return false;
    }
    return true;
}

// The keys of Vimium C (with the key mappings of nixos-config's vimium-c.nix for LibreWolf) that need the browser,
// for pages where no user script handles keys. Keys that type into a text field never get here: the page handled them.
bool BrowserWindow::handle_unhandled_key_press(Tab& tab, QKeyEvent const& event)
{
    auto modifiers = event.modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);

    // Like Vimium C's keyLayout "ignore non-ASCII layouts": an input method that produced something other than ASCII
    // (Hangul, for instance) still maps the physical key.
    char key = 0;
    auto text = event.text();
    if (text.size() == 1 && text[0].unicode() > 0x20 && text[0].unicode() < 0x7f)
        key = static_cast<char>(text[0].unicode());
    else if (event.key() >= Qt::Key_A && event.key() <= Qt::Key_Z)
        key = static_cast<char>((modifiers & Qt::ShiftModifier ? 'A' : 'a') + (event.key() - Qt::Key_A));
    else if (event.key() == Qt::Key_0)
        key = '0';
    if (key == 0)
        return false;

    StringView command;
    if (modifiers == Qt::ControlModifier) {
        switch (key) {
        case 'k':
            command = "zoomIn"sv;
            break;
        case 'j':
            command = "zoomOut"sv;
            break;
        case '0':
            command = "zoomReset"sv;
            break;
        default:
            return false;
        }
    } else if ((modifiers & ~Qt::ShiftModifier) == 0) {
        switch (key) {
        case 'J':
            command = "nextTab"sv;
            break;
        case 'K':
            command = "previousTab"sv;
            break;
        case 'x':
            command = "removeTab"sv;
            break;
        case 'X':
            command = "restoreTab"sv;
            break;
        case 't':
            command = "createTab"sv;
            break;
        case 'o':
            command = "focusLocation"sv;
            break;
        case 'O':
            command = "focusLocationInNewTab"sv;
            break;
        case 'b':
            command = "bookmarks"sv;
            break;
        case 'B':
            command = "bookmarksInNewTab"sv;
            break;
        case 'p':
            command = "openCopiedUrlInCurrentTab"sv;
            break;
        case 'P':
            command = "openCopiedUrlInNewTab"sv;
            break;
        case 'r':
            command = "reload"sv;
            break;
        case 'H':
            command = "goBack"sv;
            break;
        case 'L':
            command = "goForward"sv;
            break;
        default:
            return false;
        }
    } else {
        return false;
    }

    if (vim_debug_enabled())
        dbgln("vim: unhandled key '{}' without a user script", key);
    // The URL of Vimium C's newTabUrl, which the user script otherwise passes along.
    auto argument = command == "createTab"sv ? Core::Environment::get("LADYBIRD_VIM_NEW_TAB_URL"sv).value_or({}) : StringView {};
    return run_user_script_command(tab, command, argument);
}

}
