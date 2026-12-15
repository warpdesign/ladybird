/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/OwnPtr.h>
#include <AK/Time.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/Forward.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Cursor.h>
#include <LibGfx/Point.h>
#include <LibGfx/SharedImage.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Forward.h>
#include <LibWebCommon/PixelUnits.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebView/PageBackingStores.h>
#include <UI/PowerOS/Dialog.h>

namespace Hub {

struct ViewState;

}

namespace Ladybird {

// One tab of the window: a view of the Hub's, what it shows and what is known of its page.
struct Tab {
    AK_MAKE_NONCOPYABLE(Tab);
    AK_MAKE_NONMOVABLE(Tab);

public:
    AK_ALLOC_WITH_KMALLOC;

    explicit Tab(u64 id)
        : view_id(id)
    {
    }

    u64 view_id { 0 };
    ByteString title;
    Optional<URL::URL> url;
    bool loading { false };
    bool can_navigate_back { false };
    bool can_navigate_forward { false };
    WebView::PageBackingStores backing_stores;

    // The page's icon as it gave it, and made the size the tab shows it at: unpremultiplied 0xAARRGGBB.
    RefPtr<Gfx::Bitmap> favicon;
    Vector<u32> icon;
    int icon_size { 0 };

    // The page's alert(), confirm() or prompt() while it is up.
    OwnPtr<Dialog> dialog;

    // The pointer the page asks for where the pointer is over it.
    Gfx::Cursor cursor { Gfx::StandardCursor::Arrow };

    // The page's process was lost: what the tab shows in its place until it is reloaded. Ended for the memory it
    // took, or crashed.
    bool shows_crash { false };
    bool crashed_for_memory { false };
};

// A browser window of PowerOS's own, made of the system's gadgets (<poweros/sys.h>).
//
// Its title bar is its tabs, as in other browsers today: the window has a frame of the system's own - moved by its
// bar, sized by its corner, its corners round, its shadow cast - but none of its title bar's gadgets. The window's
// own close, hide, zoom and depth gadgets are buttons standing for them (GA_SysGadget), as tall as a bar that holds
// a tab with its icon; between them is a picture of the tabs and a + for a new one, and the rest of the bar is what
// the window is dragged by.
//
// Below the bar, a toolbar - back, forward, reload or stop, and the address - over a canvas that shows the Hub's view
// of the tab in front. Each frame the Hub presents is put in the canvas; the canvas's presses and drags, the pointer
// over it, the wheel and the keys are the page's input. Sizing the window sizes the viewports; closing it, or Ctrl-Q,
// ends the browser. Ctrl-L goes to the address, Ctrl-T opens a tab, Ctrl-W closes one, Ctrl-Tab and Ctrl-1 to 9 turn
// to another.
class BrowserWindow {
    AK_MAKE_NONCOPYABLE(BrowserWindow);
    AK_MAKE_NONMOVABLE(BrowserWindow);

public:
    AK_ALLOC_WITH_KMALLOC;

    // The window, its canvas `size` unless the screen is smaller.
    static ErrorOr<NonnullOwnPtr<BrowserWindow>> create(Gfx::IntSize size);
    ~BrowserWindow();

    Gfx::IntSize viewport_size() const;

    Tab* tab_for(u64 view_id);
    Tab& active_tab() { return *m_tabs[m_active]; }

    Tab* tab_with_url(URL::URL const&);

    // A tab of a new view, at the end, loading `url`.
    Tab& open_tab(URL::URL const&, bool activate);
    // A tab of a view the Hub made already - a page's window.open() or a link to a new window - beside the one that
    // asked for it.
    void adopt_view(u64 opener_view_id, u64 view_id, Hub::ViewState const&, bool activate);
    void close_tab(Tab&);
    void activate_tab(Tab&);

    void load(URL::URL const&);
    void quit();

    void did_install_backing_stores(Tab&, u64 page_id, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage>);
    void did_add_backing_stores(Tab&, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage>);
    void did_retire_backing_stores(Tab&, ReadonlySpan<i32> bitmap_ids);
    void did_present_backing_store(Tab&, u64 page_id, i32 bitmap_id, Gfx::IntSize, double device_pixel_ratio);
    void did_accept_backing_store(Tab&, i32 bitmap_id, Gfx::IntRect damage_rect);
    // Before a tab's backing stores change other than by a presentation - kept as a backup, cleared, retired: the
    // window no longer shows one of them as its page.
    void will_change_backing_stores(Tab&);

    void did_change_title(Tab&, Utf16String const&);
    void did_change_url(Tab&, URL::URL const&);
    void did_change_loading_state(Tab&, bool);
    void did_change_state(Tab&, Hub::ViewState const&);
    void did_change_favicon(Tab&, RefPtr<Gfx::Bitmap>);
    void did_change_cursor(Tab&, Gfx::Cursor const&);
    void did_crash(Tab&, bool for_memory);
    void did_change_crash_overlay(Tab&, bool active);

    void show_dialog(Tab&, Dialog::Kind, Utf16String const& message, Utf16String const& default_text);
    void accept_dialog(Tab&);
    void dismiss_dialog(Tab&);
    void set_dialog_text(Tab&, Utf16String const&);

    // The system's objects, as <poweros/sys.h> names them; opaque here so that only BrowserWindow.cpp sees its
    // names.
    struct System;

private:
    explicit BrowserWindow(NonnullOwnPtr<System>, Core::AnonymousBuffer system_theme);

    // What a press or the pointer is over in the tabs' picture.
    struct StripTarget {
        enum class Kind {
            None,
            Tab,
            Close,
            NewTab,
        };
        Kind kind { Kind::None };
        size_t index { 0 };
        bool operator==(StripTarget const&) const = default;
    };

    Tab& add_tab(u64 view_id, size_t at, bool activate);
    void attach_view(Tab&, bool shown);
    void show_tab_state();
    size_t index_of(Tab const&) const;
    bool is_active(Tab const& tab) const { return m_tabs[m_active].ptr() == &tab; }

    void layout_tabs();
    void draw_tabs();
    StripTarget strip_target_at(Gfx::IntPoint) const;
    void handle_strip_update();
    void handle_strip_release();
    void make_icon(Tab&);

    void draw_crash_page();
    void update_pointer();

    void release_backing_store(u64 page_id, i32 bitmap_id);
    void schedule_frame_flush();
    void flush_frame();
    bool show_page_picture(Gfx::Bitmap const&, u32 format, Gfx::IntSize, Gfx::IntRect damage);
    void stop_page_picture(bool keep_in_canvas = true);
    void release_after_flush();

    void poll_window();
    void poll_dialogs();
    void handle_input(uintptr_t word, u32 code);
    void handle_gadget_up(unsigned id, u32 code);
    void handle_canvas_update();
    void handle_pointer_over(Gfx::IntPoint window_position);
    void handle_resize();
    void handle_character(u32 character, Web::UIEvents::KeyModifier);
    void handle_raw_key(unsigned code, Web::UIEvents::KeyModifier);
    void send_key(Web::UIEvents::KeyCode, u32 code_point, Web::UIEvents::KeyModifier, bool types_text);
    void send_mouse(Web::MouseEvent);
    void go_to_address();
    void reload();
    void traverse_the_history_by_delta(int delta);
    void cycle_tabs(int delta);

    Web::UIEvents::KeyModifier modifiers() const;

    NonnullOwnPtr<System> m_system;
    Core::AnonymousBuffer m_system_theme;
    Vector<NonnullOwnPtr<Tab>> m_tabs;
    size_t m_active { 0 };
    u64 m_next_input_id { 1 };
    RefPtr<Core::Timer> m_poll_timer;
    bool m_frame_flush_scheduled { false };

    // What of the page has changed since it was last put in the window: the frames' damage, in the page's pixels,
    // or all of it.
    Gfx::IntRect m_damage;
    bool m_damage_everywhere { true };
    // The page shown from the front backing store itself, on a screen whose windows are composed
    // (ShowLayerPicture): two descriptions that take turns, the one shown and the next, since layers.library reads
    // the one shown whenever it shows the window. Where it is not, the frame is copied into the canvas.
    struct PagePicture;
    OwnPtr<PagePicture> m_page_picture;
    // The backing stores the Compositor gets back once the window no longer shows them.
    Vector<u64> m_release_pages;
    Vector<i32> m_release_bitmaps;
    bool m_window_active { true };

    // The tabs' picture: what the pointer is over, what was pressed, and the step the loading tabs' spinners are at.
    StripTarget m_strip_hover;
    StripTarget m_strip_press;
    bool m_strip_pressed { false };
    int m_spinner_step { -1 };

    Gfx::IntPoint m_pointer;
    // Whether the pointer is over the page, which shows the pointer the page asks for; elsewhere it is the system's.
    bool m_pointer_over_page { false };
    bool m_canvas_pressed { false };
    Web::UIEvents::MouseButton m_held_mouse_buttons { Web::UIEvents::MouseButton::None };
    Web::UIEvents::MouseButton m_last_pressed_mouse_button { Web::UIEvents::MouseButton::None };
    Gfx::IntPoint m_last_press_position;
    MonotonicTime m_last_press_time { MonotonicTime::now_coarse() };
    int m_click_count { 0 };
};

}
