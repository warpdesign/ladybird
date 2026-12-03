/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/NonnullOwnPtr.h>
#include <AK/Time.h>
#include <AK/Utf16String.h>
#include <LibCore/Forward.h>
#include <LibGfx/Point.h>
#include <LibGfx/SharedImage.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Forward.h>
#include <LibWebCommon/PixelUnits.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebView/PageBackingStores.h>

namespace Hub {

struct ViewState;

}

namespace Ladybird {

// A browser window of PowerOS's own, made of the system's gadgets (<poweros/sys.h>): a toolbar - back, forward,
// reload or stop, and the address - over a canvas that shows the Hub's view of the page. Each frame the Hub presents
// is put in the canvas; the canvas's presses and drags, the pointer over it, the wheel and the keys are the page's
// input. Sizing the window sizes the viewport; closing it, or Ctrl-Q, ends the browser. Ctrl-L goes to the address.
class BrowserWindow {
    AK_MAKE_NONCOPYABLE(BrowserWindow);
    AK_MAKE_NONMOVABLE(BrowserWindow);

public:
    AK_ALLOC_WITH_KMALLOC;

    // The window, its canvas `size` unless the screen is smaller.
    static ErrorOr<NonnullOwnPtr<BrowserWindow>> create(Gfx::IntSize size);
    ~BrowserWindow();

    // The view the Hub made for the window: from now on the window shows it.
    void attach_view(u64 view_id);
    u64 view_id() const { return m_view_id; }
    Gfx::IntSize viewport_size() const;

    void load(URL::URL const&);
    void quit();

    WebView::PageBackingStores& backing_stores() { return m_backing_stores; }
    void did_install_backing_stores(u64 page_id, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage>);
    void did_add_backing_stores(Vector<i32> bitmap_ids, Vector<Gfx::SharedImage>);
    void did_retire_backing_stores(ReadonlySpan<i32> bitmap_ids);
    void did_present_backing_store(u64 page_id, i32 bitmap_id, Gfx::IntSize, double device_pixel_ratio);
    void did_accept_backing_store(i32 bitmap_id, Gfx::IntRect damage_rect);

    void did_change_title(Utf16String const&);
    void did_change_url(URL::URL const&);
    void did_change_loading_state(bool);
    void did_change_state(Hub::ViewState const&);

    // The system's objects, as <poweros/sys.h> names them; opaque here so that only BrowserWindow.cpp sees its
    // names.
    struct System;

private:
    explicit BrowserWindow(NonnullOwnPtr<System>);

    void release_backing_store(u64 page_id, i32 bitmap_id);
    void schedule_frame_flush();
    void flush_frame();

    void poll_window();
    void handle_input(uintptr_t word, u32 code);
    void handle_gadget_up(unsigned id);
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

    Web::UIEvents::KeyModifier modifiers() const;

    NonnullOwnPtr<System> m_system;
    u64 m_view_id { 0 };
    u64 m_next_input_id { 1 };
    WebView::PageBackingStores m_backing_stores;
    RefPtr<Core::Timer> m_poll_timer;
    bool m_frame_flush_scheduled { false };
    bool m_loading { false };

    Gfx::IntPoint m_pointer;
    bool m_canvas_pressed { false };
    Web::UIEvents::MouseButton m_held_mouse_buttons { Web::UIEvents::MouseButton::None };
    Web::UIEvents::MouseButton m_last_pressed_mouse_button { Web::UIEvents::MouseButton::None };
    Gfx::IntPoint m_last_press_position;
    MonotonicTime m_last_press_time { MonotonicTime::now_coarse() };
    int m_click_count { 0 };
};

}
