/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/URL.h>
#include <UI/PowerOS/BrowserWindow.h>
#include <UI/PowerOS/HubConnection.h>

// Last: the system's names are macros, which nothing of Ladybird's above may meet.
#include <poweros/sys.h>

namespace Ladybird {

using namespace poweros;
using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;
using Web::UIEvents::MouseButton;

// How often the window is looked at for what happened to it.
static constexpr auto poll_interval = AK::Duration::from_milliseconds(10);

// One notch of the wheel scrolls as far as three lines of text.
static constexpr double wheel_pixels_per_notch = 48;

static constexpr auto double_click_interval = AK::Duration::from_milliseconds(500);
static constexpr int double_click_distance_in_device_pixels = 4;

// The gadgets' IDs.
enum : unsigned {
    ID_BACK = 1,
    ID_FORWARD,
    ID_RELOAD,
    ID_ADDRESS,
    ID_CANVAS,
};

// The raw keys that type no character (sdk/devices/keyboard.zig); the rest come as the characters they type.
static constexpr unsigned rawkey_insert = 0x47;
static constexpr unsigned rawkey_page_up = 0x48;
static constexpr unsigned rawkey_page_down = 0x49;
static constexpr unsigned rawkey_f11 = 0x4B;
static constexpr unsigned rawkey_up = 0x4C;
static constexpr unsigned rawkey_down = 0x4D;
static constexpr unsigned rawkey_right = 0x4E;
static constexpr unsigned rawkey_left = 0x4F;
static constexpr unsigned rawkey_f1 = 0x50;
static constexpr unsigned rawkey_f10 = 0x59;
static constexpr unsigned rawkey_f12 = 0x6F;
static constexpr unsigned rawkey_home = 0x70;
static constexpr unsigned rawkey_end = 0x71;
static constexpr unsigned rawkey_up_prefix = 0x80;

// The qualifiers (sdk/devices/inputevent.zig).
static constexpr unsigned qualifier_shift = 0x0003;
static constexpr unsigned qualifier_control = 0x0008;
static constexpr unsigned qualifier_alt = 0x0030;
static constexpr unsigned qualifier_command = 0x00C0;

struct BrowserWindow::System {
    AK_ALLOC_WITH_KMALLOC;

    Library* intuition_library { nullptr };
    Library* graphics_library { nullptr };
    Library* string_library { nullptr };
    Library* canvas_library { nullptr };
    IntuitionBase* intuition { nullptr };
    GraphicsBase* graphics { nullptr };

    Object* window_object { nullptr };
    Window* window { nullptr };
    Object* canvas { nullptr };
    Object* address { nullptr };
    Object* back { nullptr };
    Object* forward { nullptr };
    Object* reload { nullptr };

    // What intuition keeps pointers to.
    char title[256] { "Ladybird" };
    char address_text[4096] {};

    uintptr_t attr(u32 tag, Object* object) const
    {
        uintptr_t value = 0;
        GetAttr(intuition, tag, object, &value);
        return value;
    }

    Gfx::IntSize canvas_size() const
    {
        return { static_cast<int>(attr(CANVAS_Width, canvas)), static_cast<int>(attr(CANVAS_Height, canvas)) };
    }

    Gfx::IntPoint canvas_place() const
    {
        auto* box = reinterpret_cast<Gadget const*>(canvas);
        return { box->left, box->top };
    }

    ~System()
    {
        if (window_object)
            DisposeObject(intuition, window_object);
        for (auto* library : { canvas_library, string_library, graphics_library, intuition_library }) {
            if (library)
                CloseLibrary(SysBase, library);
        }
    }
};

// A tag and its data: a number, or a pointer as a number.
template<typename T>
static TagItem tag(u32 tag, T data)
{
    if constexpr (IsPointer<T>)
        return { tag, reinterpret_cast<uintptr_t>(data) };
    else
        return { tag, static_cast<uintptr_t>(data) };
}

static TagItem tag_end()
{
    return { TAG_DONE, 0 };
}

static HubConnection& hub()
{
    return HubConnection::the();
}

ErrorOr<NonnullOwnPtr<BrowserWindow>> BrowserWindow::create(Gfx::IntSize size)
{
    auto system = make<System>();
    auto& s = *system;
    s.intuition_library = OpenLibrary(SysBase, INTUITIONNAME, 0);
    s.graphics_library = OpenLibrary(SysBase, GRAPHICSNAME, 0);
    s.string_library = OpenLibrary(SysBase, STRING_LIBRARY, 0);
    s.canvas_library = OpenLibrary(SysBase, CANVAS_LIBRARY, 0);
    if (!s.intuition_library || !s.graphics_library || !s.string_library || !s.canvas_library)
        return Error::from_string_literal("The window wants intuition.library, graphics.library, string.gadget and canvas.gadget");
    s.intuition = reinterpret_cast<IntuitionBase*>(s.intuition_library);
    s.graphics = reinterpret_cast<GraphicsBase*>(s.graphics_library);
    auto* ib = s.intuition;

    auto button = [&](char const* label, unsigned id) {
        TagItem tags[] = { tag(GA_Text, label), tag(GA_ID, id), tag(GA_RelVerify, 1), tag_end() };
        return NewObjectTagList(ib, nullptr, FRBUTTONCLASS, tags);
    };

    TagItem address_tags[] = {
        tag(GA_ID, ID_ADDRESS),
        tag(GA_RelVerify, 1),
        tag(STRINGA_MaxChars, sizeof(s.address_text) - 1),
        tag(STRINGA_TextVal, s.address_text),
        tag_end(),
    };
    s.address = NewObjectTagList(ib, nullptr, STRING_CLASS, address_tags);
    s.back = button(" < ", ID_BACK);
    s.forward = button(" > ", ID_FORWARD);
    // Made as "Reload", so that "Stop", shorter, fits the box it keeps.
    s.reload = button("Reload", ID_RELOAD);

    TagItem bar_tags[] = {
        tag(LAYOUTA_Orientation, LORIENT_HORIZ),
        tag(LAYOUTA_Spacing, 4),
        tag(LAYOUTA_AddChild, s.back),
        tag(CHILDA_WeightWidth, 0),
        tag(LAYOUTA_AddChild, s.forward),
        tag(CHILDA_WeightWidth, 0),
        tag(LAYOUTA_AddChild, s.reload),
        tag(CHILDA_WeightWidth, 0),
        tag(LAYOUTA_AddChild, s.address),
        tag_end(),
    };
    TagItem canvas_tags[] = {
        tag(GA_ID, ID_CANVAS),
        tag(GA_RelVerify, 1),
        tag(GA_MenuButton, 1),
        tag(CANVAS_Width, size.width()),
        tag(CANVAS_Height, size.height()),
        tag(ICA_TARGET, ICTARGET_IDCMP),
        tag_end(),
    };
    s.canvas = NewObjectTagList(ib, nullptr, CANVAS_CLASS, canvas_tags);
    TagItem layout_tags[] = {
        tag(LAYOUTA_Orientation, LORIENT_VERT),
        tag(LAYOUTA_Margin, 4),
        tag(LAYOUTA_Spacing, 4),
        tag(LAYOUTA_AddChild, NewObjectTagList(ib, nullptr, LAYOUTGCLASS, bar_tags)),
        tag(CHILDA_WeightHeight, 0),
        tag(LAYOUTA_AddChild, s.canvas),
        tag_end(),
    };
    auto* layout = NewObjectTagList(ib, nullptr, LAYOUTGCLASS, layout_tags);
    if (!s.address || !s.back || !s.forward || !s.reload || !s.canvas || !layout)
        return Error::from_string_literal("The window's gadgets could not be made");
    TagItem window_tags[] = {
        tag(WA_Title, s.title),
        tag(WA_DragBar, 1),
        tag(WA_DepthGadget, 1),
        tag(WA_CloseGadget, 1),
        tag(WA_SizeGadget, 1),
        tag(WA_Activate, 1),
        tag(WA_ReportMouse, 1),
        tag(WA_IDCMP, IDCMP_NEWSIZE | IDCMP_MOUSEMOVE | IDCMP_MOUSEWHEEL | IDCMP_RAWKEY | IDCMP_IDCMPUPDATE | IDCMP_ACTIVEWINDOW | IDCMP_INACTIVEWINDOW),
        tag(WINDOWA_Layout, layout),
        tag_end(),
    };
    s.window_object = NewObjectTagList(ib, nullptr, WINDOWCLASS, window_tags);
    if (!s.window_object) {
        DisposeObject(ib, layout);
        return Error::from_string_literal("The window could not be made");
    }
    WmOpen open { WM_OPEN };
    s.window = reinterpret_cast<Window*>(intuition_SendMessage(ib, s.window_object, reinterpret_cast<Msg*>(&open)));
    if (!s.window)
        return Error::from_string_literal("No window could be opened on the screen");

    return adopt_own(*new BrowserWindow(move(system)));
}

BrowserWindow::BrowserWindow(NonnullOwnPtr<System> system)
    : m_system(move(system))
{
    m_poll_timer = Core::Timer::create_repeating(poll_interval, [this] { poll_window(); });
    m_poll_timer->start();
}

BrowserWindow::~BrowserWindow()
{
    if (m_poll_timer)
        m_poll_timer->stop();
}

// The canvas as the layout made it: the window may have been fitted to the screen.
Gfx::IntSize BrowserWindow::viewport_size() const
{
    return m_system->canvas_size();
}

void BrowserWindow::attach_view(u64 view_id)
{
    m_view_id = view_id;
    auto size = viewport_size();
    hub().async_view_set_presents_from_cpu_memory(view_id, true);
    hub().async_view_set_viewport(view_id, Web::DevicePixelSize { size.width(), size.height() }, 1.0);
    hub().async_view_set_window_size(view_id, size);
    hub().async_view_set_system_visibility_state(view_id, Web::HTML::VisibilityState::Visible);
    hub().async_view_set_has_system_focus(view_id, true);
    // The one tab of its window, which is the one shown: a tab that is not is not painted.
    hub().async_view_set_current_tab_of_window(view_id, true);
    hub().async_active_view_changed(view_id);
}

void BrowserWindow::load(URL::URL const& url)
{
    hub().async_view_load(m_view_id, url, Web::Bindings::NavigationHistoryBehavior::Auto);
}

void BrowserWindow::reload()
{
    hub().async_view_reload(m_view_id, WebView::BypassCache::No);
}

void BrowserWindow::traverse_the_history_by_delta(int delta)
{
    hub().async_view_traverse_the_history_by_delta(m_view_id, delta);
}

void BrowserWindow::quit()
{
    if (m_poll_timer)
        m_poll_timer->stop();
    Core::EventLoop::current().quit(0);
}

void BrowserWindow::did_change_title(Utf16String const& title)
{
    auto& s = *m_system;
    // Pages name the site in their titles already, Ladybird's own pages too.
    auto page_title = title.to_utf8().to_byte_string();
    auto text = page_title.is_empty() ? "Ladybird"sv : page_title.view();
    auto length = min(text.length(), sizeof(s.title) - 1);
    __builtin_memcpy(s.title, text.characters_without_null_termination(), length);
    s.title[length] = 0;
    SetWindowTitles(s.intuition, s.window, s.title, TITLE_UNCHANGED);
}

void BrowserWindow::did_change_url(URL::URL const& url)
{
    auto& s = *m_system;
    auto text = url.serialize().to_byte_string();
    auto length = min(text.length(), sizeof(s.address_text) - 1);
    __builtin_memcpy(s.address_text, text.characters(), length);
    s.address_text[length] = 0;
    TagItem tags[] = { tag(STRINGA_TextVal, s.address_text), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.address, s.window, tags);
}

void BrowserWindow::did_change_loading_state(bool loading)
{
    auto& s = *m_system;
    if (m_loading == loading)
        return;
    m_loading = loading;
    TagItem tags[] = { tag(GA_Text, loading ? "Stop" : "Reload"), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.reload, s.window, tags);
}

void BrowserWindow::did_change_state(Hub::ViewState const& state)
{
    auto& s = *m_system;
    TagItem back_tags[] = { tag(GA_Disabled, !state.can_navigate_back), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.back, s.window, back_tags);
    TagItem forward_tags[] = { tag(GA_Disabled, !state.can_navigate_forward), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.forward, s.window, forward_tags);
    did_change_loading_state(state.is_loading);
}

void BrowserWindow::go_to_address()
{
    auto& s = *m_system;
    auto const* typed = reinterpret_cast<char const*>(s.attr(STRINGA_TextVal, s.address));
    if (!typed || !*typed)
        return;
    if (auto url = WebView::sanitize_url(StringView { typed, __builtin_strlen(typed) }); url.has_value())
        load(*url);
}

// --- Frames ----------------------------------------------------------------------------------------------------------

void BrowserWindow::release_backing_store(u64 page_id, i32 bitmap_id)
{
    if (bitmap_id >= 0)
        hub().async_release_backing_store(page_id, bitmap_id);
}

void BrowserWindow::did_install_backing_stores(u64 page_id, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage> backing_stores)
{
    // Backing stores that can't be imported are refused, and the front one goes straight back.
    auto front_bitmap_id = bitmap_ids.first();
    if (auto result = m_backing_stores.install(move(bitmap_ids), move(backing_stores)); result.is_error()) {
        warnln("Could not install backing stores for page {}: {}", page_id, result.error());
        release_backing_store(page_id, front_bitmap_id);
    }
}

void BrowserWindow::did_add_backing_stores(Vector<i32> bitmap_ids, Vector<Gfx::SharedImage> backing_stores)
{
    if (auto result = m_backing_stores.add(move(bitmap_ids), move(backing_stores)); result.is_error())
        warnln("Could not add backing stores: {}", result.error());
}

void BrowserWindow::did_retire_backing_stores(ReadonlySpan<i32> bitmap_ids)
{
    m_backing_stores.retire(bitmap_ids);
}

void BrowserWindow::did_present_backing_store(u64 page_id, i32 bitmap_id, Gfx::IntSize size, double device_pixel_ratio)
{
    // The new front store is shown once the Hub says it is accepted; the one it replaced is read no more.
    auto result = m_backing_stores.present(bitmap_id, size, device_pixel_ratio);
    release_backing_store(page_id, result.bitmap_id_to_release);
}

void BrowserWindow::did_accept_backing_store(i32, Gfx::IntRect)
{
    schedule_frame_flush();
}

void BrowserWindow::schedule_frame_flush()
{
    if (m_frame_flush_scheduled)
        return;
    m_frame_flush_scheduled = true;
    Core::deferred_invoke([this] {
        m_frame_flush_scheduled = false;
        flush_frame();
    });
}

void BrowserWindow::flush_frame()
{
    auto& s = *m_system;
    auto frame = m_backing_stores.displayed_frame();
    if (!frame.has_value() || !frame->shared_image_buffer)
        return;
    auto bitmap = frame->shared_image_buffer->bitmap_if_present();
    if (!bitmap)
        return;

    PixelFormat format;
    switch (bitmap->format()) {
    case Gfx::BitmapFormat::BGRA8888:
    case Gfx::BitmapFormat::BGRx8888:
        format = PixelFormat_bgra32;
        break;
    case Gfx::BitmapFormat::RGBA8888:
    case Gfx::BitmapFormat::RGBx8888:
        format = PixelFormat_rgba32;
        break;
    default:
        dbgln("BrowserWindow: a frame in a format the canvas cannot take ({})", to_underlying(bitmap->format()));
        return;
    }

    // A frame painted for the size before a resize is put down as far as it goes.
    auto size = frame->size.is_empty() ? bitmap->size() : frame->size;
    auto canvas = s.canvas_size();
    graphics_Rect area { 0, 0, min(min(size.width(), bitmap->width()), canvas.width()), min(min(size.height(), bitmap->height()), canvas.height()) };
    auto* rp = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.canvas));
    if (!rp || area.max_x <= 0 || area.max_y <= 0)
        return;
    WritePixelArray(s.graphics, rp, bitmap->scanline_u8(0), static_cast<u32>(bitmap->pitch()), format, 0, 0, &area);
    QueueGadgetRefresh(s.intuition, s.canvas);
}

// --- Input -----------------------------------------------------------------------------------------------------------

void BrowserWindow::poll_window()
{
    auto& s = *m_system;
    u32 code = 0;
    WmHandleInput handle { WM_HANDLEINPUT, &code };
    // A few at a time: a burst of pointer moves does not hold up the page.
    for (int i = 0; i < 64; ++i) {
        auto word = intuition_SendMessage(s.intuition, s.window_object, reinterpret_cast<Msg*>(&handle));
        if (word == WMHI_LASTMSG)
            return;
        handle_input(word, code);
        if (!m_poll_timer->is_active())
            return;
    }
}

KeyModifier BrowserWindow::modifiers() const
{
    auto qualifier = m_system->attr(WINDOWA_Qualifier, m_system->window_object);
    unsigned modifiers = KeyModifier::Mod_None;
    if (qualifier & qualifier_shift)
        modifiers |= KeyModifier::Mod_Shift;
    if (qualifier & qualifier_control)
        modifiers |= KeyModifier::Mod_Ctrl;
    if (qualifier & qualifier_alt)
        modifiers |= KeyModifier::Mod_Alt;
    if (qualifier & qualifier_command)
        modifiers |= KeyModifier::Mod_Super;
    return static_cast<KeyModifier>(modifiers);
}

static Web::MouseEvent mouse_event(Web::MouseEvent::Type type, Gfx::IntPoint position, MouseButton button, MouseButton buttons, KeyModifier modifiers)
{
    Web::MouseEvent event {};
    event.type = type;
    event.position = position.to_type<Web::DevicePixels>();
    event.screen_position = event.position;
    event.button = button;
    event.buttons = buttons;
    event.modifiers = modifiers;
    return event;
}

void BrowserWindow::send_mouse(Web::MouseEvent event)
{
    hub().async_view_enqueue_mouse_event(m_view_id, m_next_input_id++, move(event));
}

static Gfx::IntPoint point_of(uintptr_t x, uintptr_t y)
{
    return { static_cast<int>(static_cast<intptr_t>(x)), static_cast<int>(static_cast<intptr_t>(y)) };
}

void BrowserWindow::handle_input(uintptr_t word, u32 code)
{
    auto& s = *m_system;
    switch (word & WMHI_CLASSMASK) {
    case WMHI_CLOSEWINDOW:
        quit();
        return;
    case WMHI_GADGETUP:
        handle_gadget_up(word & WMHI_GADGETMASK);
        return;
    case WMHI_IDCMPUPDATE:
        if (s.attr(WINDOWA_GadgetID, s.window_object) == ID_CANVAS)
            handle_canvas_update();
        return;
    case WMHI_MOUSEMOVE:
        handle_pointer_over(point_of(s.attr(WINDOWA_MouseX, s.window_object), s.attr(WINDOWA_MouseY, s.window_object)));
        return;
    case WMHI_MOUSEWHEEL: {
        // The notches down in the low half of the code, right in the high one.
        auto down = static_cast<i16>(code & 0xFFFF);
        auto across = static_cast<i16>(code >> 16);
        auto wheel = mouse_event(Web::MouseEvent::Type::MouseWheel, m_pointer, MouseButton::None, m_held_mouse_buttons, modifiers());
        wheel.wheel_delta_x = across * wheel_pixels_per_notch;
        wheel.wheel_delta_y = down * wheel_pixels_per_notch;
        wheel.wheel_tick_120ths_x = Web::wheel_tick_120ths_from_pixel_delta(wheel.wheel_delta_x, Web::WheelDeltaPrecision::Discrete);
        wheel.wheel_tick_120ths_y = Web::wheel_tick_120ths_from_pixel_delta(wheel.wheel_delta_y, Web::WheelDeltaPrecision::Discrete);
        wheel.wheel_delta_precision = Web::WheelDeltaPrecision::Discrete;
        send_mouse(move(wheel));
        return;
    }
    case WMHI_VANILLAKEY:
        handle_character(static_cast<u32>(word & WMHI_KEYMASK), modifiers());
        return;
    case WMHI_RAWKEY:
        handle_raw_key(static_cast<unsigned>(word & WMHI_KEYMASK), modifiers());
        return;
    case WMHI_NEWSIZE:
        handle_resize();
        return;
    case WMHI_ACTIVE:
        hub().async_view_set_has_system_focus(m_view_id, true);
        return;
    case WMHI_INACTIVE:
        hub().async_view_set_has_system_focus(m_view_id, false);
        return;
    default:
        return;
    }
}

void BrowserWindow::handle_gadget_up(unsigned id)
{
    auto& s = *m_system;
    switch (id) {
    case ID_BACK:
        traverse_the_history_by_delta(-1);
        return;
    case ID_FORWARD:
        traverse_the_history_by_delta(1);
        return;
    case ID_RELOAD:
        if (m_loading)
            hub().async_view_stop_loading(m_view_id);
        else
            reload();
        return;
    case ID_ADDRESS:
        go_to_address();
        return;
    case ID_CANVAS: {
        // Let go: where the canvas last told.
        if (!m_canvas_pressed)
            return;
        m_canvas_pressed = false;
        auto button = m_last_pressed_mouse_button;
        m_pointer = point_of(s.attr(CANVAS_X, s.canvas), s.attr(CANVAS_Y, s.canvas));
        m_held_mouse_buttons &= ~button;
        auto event = mouse_event(Web::MouseEvent::Type::MouseUp, m_pointer, button, m_held_mouse_buttons, modifiers());
        event.click_count = m_click_count;
        send_mouse(move(event));
        return;
    }
    default:
        return;
    }
}

// The canvas told where it is held: its first word is the press, the rest the drag.
void BrowserWindow::handle_canvas_update()
{
    auto& s = *m_system;
    auto position = point_of(s.attr(CANVAS_X, s.canvas), s.attr(CANVAS_Y, s.canvas));
    auto viewport = viewport_size();
    position = { clamp(position.x(), 0, max(0, viewport.width() - 1)), clamp(position.y(), 0, max(0, viewport.height() - 1)) };

    if (m_canvas_pressed) {
        if (position == m_pointer)
            return;
        m_pointer = position;
        send_mouse(mouse_event(Web::MouseEvent::Type::MouseMove, position, MouseButton::None, m_held_mouse_buttons, modifiers()));
        return;
    }

    m_canvas_pressed = true;
    auto button = s.attr(CANVAS_Button, s.canvas) == CANVAS_MENU ? MouseButton::Secondary : MouseButton::Primary;
    auto now = MonotonicTime::now();
    auto distance = max(abs(position.x() - m_last_press_position.x()), abs(position.y() - m_last_press_position.y()));
    if (button == m_last_pressed_mouse_button && now - m_last_press_time < double_click_interval && distance <= double_click_distance_in_device_pixels)
        ++m_click_count;
    else
        m_click_count = 1;
    m_last_pressed_mouse_button = button;
    m_last_press_position = position;
    m_last_press_time = now;
    m_pointer = position;

    m_held_mouse_buttons |= button;
    auto event = mouse_event(Web::MouseEvent::Type::MouseDown, position, button, m_held_mouse_buttons, modifiers());
    event.click_count = m_click_count;
    send_mouse(move(event));
}

// The pointer moved with nothing held: over the page, a hover.
void BrowserWindow::handle_pointer_over(Gfx::IntPoint window_position)
{
    if (m_canvas_pressed)
        return;
    auto position = window_position - m_system->canvas_place();
    auto viewport = viewport_size();
    if (position.x() < 0 || position.y() < 0 || position.x() >= viewport.width() || position.y() >= viewport.height())
        return;
    if (position == m_pointer)
        return;
    m_pointer = position;
    send_mouse(mouse_event(Web::MouseEvent::Type::MouseMove, position, MouseButton::None, m_held_mouse_buttons, modifiers()));
}

void BrowserWindow::handle_resize()
{
    auto& s = *m_system;
    // The canvas's picture made anew at its box's size.
    TagItem tags[] = { tag(CANVAS_Width, 0), tag(CANVAS_Height, 0), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.canvas, s.window, tags);
    auto size = s.canvas_size();
    if (size.width() > 0 && size.height() > 0) {
        hub().async_view_set_viewport(m_view_id, Web::DevicePixelSize { size.width(), size.height() }, 1.0);
        hub().async_view_set_window_size(m_view_id, size);
    }
    // The last frame, until one of the new size comes.
    flush_frame();
}

void BrowserWindow::send_key(KeyCode key, u32 code_point, KeyModifier modifiers, bool types_text)
{
    auto key_event = [&](Web::KeyEvent::Type type) {
        Web::KeyEvent event {};
        event.type = type;
        event.key = key;
        event.modifiers = modifiers;
        event.code_point = code_point;
        event.repeat = false;
        event.should_insert_text = type == Web::KeyEvent::Type::KeyDown && types_text;
        return event;
    };
    // The window says when a key that types goes down only: it goes up with it.
    hub().async_view_enqueue_key_event(m_view_id, m_next_input_id++, key_event(Web::KeyEvent::Type::KeyDown));
    hub().async_view_enqueue_key_event(m_view_id, m_next_input_id++, key_event(Web::KeyEvent::Type::KeyUp));
}

void BrowserWindow::handle_character(u32 character, KeyModifier modifiers)
{
    // The keys whose characters are control characters.
    switch (character) {
    case 0x08:
        send_key(KeyCode::Key_Backspace, 0, modifiers, false);
        return;
    case 0x09:
        send_key(KeyCode::Key_Tab, '\t', modifiers, false);
        return;
    case 0x0A:
    case 0x0D:
        send_key(KeyCode::Key_Return, '\n', modifiers, false);
        return;
    case 0x1B:
        send_key(KeyCode::Key_Escape, 0, modifiers, false);
        return;
    case 0x7F:
        send_key(KeyCode::Key_Delete, 0, modifiers, false);
        return;
    default:
        break;
    }

    // Ctrl with a letter types the letter's control character: the letter is what the page is told of.
    if ((modifiers & KeyModifier::Mod_Ctrl) && character < 0x20)
        character += 0x60;

    auto key = Web::UIEvents::code_point_to_key_code(character);
    auto is_shortcut = (modifiers & (KeyModifier::Mod_Ctrl | KeyModifier::Mod_Super)) != 0;
    if (is_shortcut && (key == KeyCode::Key_Q || key == KeyCode::Key_W)) {
        quit();
        return;
    }
    if (is_shortcut && key == KeyCode::Key_R) {
        reload();
        return;
    }
    if (is_shortcut && key == KeyCode::Key_L) {
        ActivateGadget(m_system->intuition, m_system->address, m_system->window, nullptr);
        return;
    }
    send_key(key, character, modifiers, !is_shortcut && character >= ' ');
}

void BrowserWindow::handle_raw_key(unsigned code, KeyModifier modifiers)
{
    // A key going up: the press was sent with its release already.
    if (code & rawkey_up_prefix)
        return;

    KeyCode key = KeyCode::Key_Invalid;
    switch (code) {
    case rawkey_up:
        key = KeyCode::Key_Up;
        break;
    case rawkey_down:
        key = KeyCode::Key_Down;
        break;
    case rawkey_left:
        if (modifiers & KeyModifier::Mod_Alt) {
            traverse_the_history_by_delta(-1);
            return;
        }
        key = KeyCode::Key_Left;
        break;
    case rawkey_right:
        if (modifiers & KeyModifier::Mod_Alt) {
            traverse_the_history_by_delta(1);
            return;
        }
        key = KeyCode::Key_Right;
        break;
    case rawkey_page_up:
        key = KeyCode::Key_PageUp;
        break;
    case rawkey_page_down:
        key = KeyCode::Key_PageDown;
        break;
    case rawkey_home:
        key = KeyCode::Key_Home;
        break;
    case rawkey_end:
        key = KeyCode::Key_End;
        break;
    case rawkey_insert:
        key = KeyCode::Key_Insert;
        break;
    case rawkey_f11:
        key = KeyCode::Key_F11;
        break;
    case rawkey_f12:
        key = KeyCode::Key_F12;
        break;
    default:
        if (code >= rawkey_f1 && code <= rawkey_f10) {
            if (code == rawkey_f1 + 4) {
                reload();
                return;
            }
            key = static_cast<KeyCode>(to_underlying(KeyCode::Key_F1) + (code - rawkey_f1));
            break;
        }
        return;
    }
    send_key(key, 0, modifiers, false);
}

}
