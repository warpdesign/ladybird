/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibGfx/SystemTheme.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/URL.h>
#include <LibWebView/Utilities.h>
#include <UI/PowerOS/BrowserWindow.h>
#include <UI/PowerOS/HubConnection.h>

// Last: the system's names are macros, which nothing of Ladybird's above may meet.
#include <UI/PowerOS/System.h>
#include <stdlib.h>
#include <time.h>

namespace Ladybird {

using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;
using Web::UIEvents::MouseButton;

// How often the window is looked at for what happened to it.
static constexpr auto poll_interval = AK::Duration::from_milliseconds(10);

// One notch of the wheel scrolls as far as three lines of text.
static constexpr double wheel_pixels_per_notch = 48;

static constexpr auto double_click_interval = AK::Duration::from_milliseconds(500);
static constexpr int double_click_distance_in_device_pixels = 4;

// The title bar: the font's height and this much more, so that a tab holds its icon with room round it.
static constexpr int bar_room = 15;
// Rows above the tabs that are the bar's, to drag the window by, and room beside them.
static constexpr int strip_top = 5;
static constexpr int strip_gap = 4;
// Bar left free between the + and the gadgets at the right, to drag the window by.
static constexpr int drag_room = 72;
// The page's canvas has a row above the page for the line under the toolbar.
static constexpr int page_top = 1;
// How deep the right and bottom borders are, which size the window.
static constexpr int edge_width = 4;
static constexpr int tab_maximum_width = 220;
static constexpr int tab_padding = 8;
static constexpr int tab_radius = 7;
static constexpr int icon_maximum_size = 16;
// A tab this wide shows its close box whether the pointer is over it or not.
static constexpr int tab_width_with_close = 110;

// With LADYBIRD_FRAME_STATS set, what putting the page on the screen costs, told every two seconds a frame is shown
// in: the frames, the microseconds this window spent handing each to the screen, and the pixels each changed.
struct FrameStats {
    bool on { getenv("LADYBIRD_FRAME_STATS") != nullptr };
    u64 since_us { 0 };
    u32 frames { 0 };
    u64 spent_us { 0 };
    u64 worst_us { 0 };
    u64 pixels { 0 };

    static u64 now_us()
    {
        timespec now {};
        clock_gettime(CLOCK_MONOTONIC, &now);
        return static_cast<u64>(now.tv_sec) * 1'000'000 + static_cast<u64>(now.tv_nsec) / 1000;
    }

    void add(u64 began, u64 ended, Gfx::IntRect damage)
    {
        if (since_us == 0)
            since_us = began;
        ++frames;
        auto spent = ended - began;
        spent_us += spent;
        worst_us = max(worst_us, spent);
        pixels += static_cast<u64>(damage.width()) * static_cast<u64>(max(damage.height(), 0));
        auto elapsed = ended - since_us;
        if (elapsed < 2'000'000)
            return;
        auto per_second_tenths = frames * 10'000'000ull / elapsed;
        warnln("Ladybird frames: {} in {} ms, {}.{} a second; {} us a frame handing it on, {} us at worst; {} Kpixels changed a frame",
            frames, elapsed / 1000, per_second_tenths / 10, per_second_tenths % 10, spent_us / frames, worst_us, pixels / frames / 1000);
        *this = {};
    }
};
static FrameStats s_frame_stats;
static constexpr int spinner_steps = 8;
static constexpr auto spinner_step_interval = AK::Duration::from_milliseconds(90);

// The gadgets' IDs.
enum : unsigned {
    ID_BACK = 1,
    ID_FORWARD,
    ID_RELOAD,
    ID_ADDRESS,
    ID_CANVAS,
    ID_TABS,
    ID_CLOSE,
    ID_HIDE,
    ID_ZOOM,
    ID_DEPTH,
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
    Library* utility_library { nullptr };
    // Not needed: without it, or on a screen whose windows are not composed, the page is copied into the canvas.
    Library* layers_library { nullptr };
    IntuitionBase* intuition { nullptr };
    LayersBase* layers { nullptr };
    GraphicsBase* graphics { nullptr };
    UtilityBase* utility { nullptr };
    intuition_Screen* screen { nullptr };
    DrawInfo* draw_info { nullptr };

    Object* window_object { nullptr };
    Window* window { nullptr };
    Object* canvas { nullptr };
    Object* address { nullptr };
    Object* back { nullptr };
    Object* forward { nullptr };
    Object* reload { nullptr };

    // The title bar's: the tabs' picture, and the buttons that stand for the window's own gadgets with their images.
    Object* tabs { nullptr };
    Object* buttons[4] {};
    Object* images[4] {};
    // The class of their images: the glyphs of the system's own, without the bevels a bar's gadgets have.
    intuition_Class* button_image_class { nullptr };
    // The window's edges, right and bottom, which size it: the window has no sizing gadget of intuition's, and so
    // no wide border to hold one - it has no scroll bars to go beside it.
    Object* edges[2] {};

    // The bar and what is in it, in pixels.
    int bar_height { 0 };
    int close_width { 0 };
    int button_width { 0 };
    // The buttons are as tall as a title bar of the screen's font is, as on any window, and stand in the middle of
    // the taller bar.
    int button_height { 0 };
    int button_top { 0 };

    // The window's ground: white, or black on a screen whose ground is dark - what the tab in front is too, so that
    // it shows whether the window is active or not - painted by the window's backfill hook.
    Pen ground { 0xFFFFFFFF };
    Pen ink { 0xFF000000 };
    Hook backfill {};
    // The address's edit hook, which lets the browser's shortcuts through while the address is typed in.
    Hook address_hook {};
    int strip_left { 0 };
    int strip_height { 0 };
    // The tabs' own height: the picture's last row is the line along the bar's foot, which the tab in front opens.
    int tab_height { 0 };
    int strip_width { 0 };
    int tab_width { 0 };
    int icon_size { 0 };
    u32 font_baseline { 0 };
    u32 font_height { 0 };

    // The tabs' picture is drawn here first, off the screen, and put in the bar's canvas in one copy: the canvas is
    // shown by intuition's task whenever it likes, which is never to catch the picture half drawn.
    rtg_Surface* strip_picture { nullptr };
    RastPort* strip_picture_rp { nullptr };
    int strip_picture_width { 0 };
    int strip_picture_height { 0 };

    // The pointers the page can ask for that the system has none of: a hand over a link, a beam over text.
    struct PointerPicture {
        rtg_Surface surface {};
        Vector<u32> pixels;
        Object* object { nullptr };
    };
    PointerPicture hand_pointer;
    PointerPicture text_pointer;
    // Which the window has: what update_pointer() set last.
    int pointer_shown { -1 };

    // What intuition keeps pointers to.
    char screen_title[256] { "Ladybird" };
    char address_text[4096] {};

    uintptr_t attr(u32 tag, Object* object) const
    {
        uintptr_t value = 0;
        GetAttr(intuition, tag, object, &value);
        return value;
    }

    uintptr_t window_attr(u32 tag) const
    {
        uintptr_t value = 0;
        TagItem tags[] = { { tag, reinterpret_cast<uintptr_t>(&value) }, tag_end() };
        GetWindowAttrs(intuition, window, tags);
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

    // The page: the canvas but for its first row, which is the line between the toolbar and the page.
    Gfx::IntSize page_size() const
    {
        auto size = canvas_size();
        return { size.width(), max(size.height() - page_top, 0) };
    }

    // A place on the canvas, as the page has it.
    Gfx::IntPoint page_point(Gfx::IntPoint canvas_point) const
    {
        return canvas_point.translated(0, -page_top);
    }

    // The line in the canvas's first row.
    void draw_rule(RastPort* rp) const;

    // The picture the tabs are drawn in, `width` by `height`, made again when the bar is another size; null with no
    // memory for it.
    RastPort* strip_picture_of(RastPort* shown, int width, int height);
    void free_strip_picture();

    Pen pen(unsigned which) const
    {
        if (!draw_info || which >= draw_info->num_pens)
            return 0xFF000000;
        return draw_info->pens[which];
    }

    ~System()
    {
        // The window detaches its gadgets as it closes; the border's are ours to dispose of after.
        if (window_object)
            DisposeObject(intuition, window_object);
        for (auto* picture : { &hand_pointer, &text_pointer }) {
            if (picture->object)
                DisposeObject(intuition, picture->object);
        }
        free_strip_picture();
        if (tabs)
            DisposeObject(intuition, tabs);
        for (auto* object : buttons) {
            if (object)
                DisposeObject(intuition, object);
        }
        for (auto* object : edges) {
            if (object)
                DisposeObject(intuition, object);
        }
        for (auto* object : images) {
            if (object)
                DisposeObject(intuition, object);
        }
        if (button_image_class)
            FreeClass(intuition, button_image_class);
        if (draw_info)
            FreeScreenDrawInfo(intuition, screen, draw_info);
        if (screen)
            UnlockPubScreen(intuition, nullptr, screen);
        for (auto* library : { layers_library, utility_library, canvas_library, string_library, graphics_library, intuition_library }) {
            if (library)
                CloseLibrary(SysBase, library);
        }
    }
};

static HubConnection& hub()
{
    return HubConnection::the();
}

// --- Colours ---------------------------------------------------------------------------------------------------------

static u32 channel(Pen pen, int shift)
{
    return (pen >> shift) & 0xFF;
}

// `a` with `amount` of `b` in it, out of 256: an opaque colour between two.
static Pen mix(Pen a, Pen b, u32 amount)
{
    auto part = [&](int shift) { return (channel(a, shift) * (256 - amount) + channel(b, shift) * amount) >> 8; };
    return 0xFF000000 | part(16) << 16 | part(8) << 8 | part(0);
}

static void set_pen(GraphicsBase* gb, RastPort* rp, Pen pen)
{
    TagItem tags[] = { tag(RPTAG_APen, pen), tag(RPTAG_DrMd, DRMD_JAM1), tag_end() };
    SetRPAttrs(gb, rp, tags);
}

static void fill(GraphicsBase* gb, RastPort* rp, int left, int top, int right, int bottom, Pen pen)
{
    if (right <= left || bottom <= top)
        return;
    set_pen(gb, rp, pen);
    graphics_Rect area { left, top, right, bottom };
    RectFill(gb, rp, &area);
}

static void line(GraphicsBase* gb, RastPort* rp, int x0, int y0, int x1, int y1)
{
    Move(gb, rp, x0, y0);
    Draw(gb, rp, x1, y1);
}

// A box with round corners whose curves are smooth: each pixel of a corner is the shape's colours and `under`, what
// is beneath it, in the parts of it the shape covers, sampled at four by four points. With an `outline`, the box's
// edge is a line of that colour a pixel wide round the `inside`. The bottom corners are square unless `round_bottom`.
static void fill_smooth_round(GraphicsBase* gb, RastPort* rp, int left, int top, int right, int bottom, int radius, Pen under, Pen inside, Optional<Pen> outline = {}, bool round_bottom = false)
{
    auto width = right - left;
    auto height = bottom - top;
    if (width <= 0 || height <= 0)
        return;
    radius = clamp(radius, 1, max(1, min(width / 2, round_bottom ? height / 2 : height)));
    auto straight_top = top + radius;
    auto straight_bottom = round_bottom ? bottom - radius : bottom;

    // What is not a corner.
    if (outline.has_value()) {
        fill(gb, rp, left + radius, top, right - radius, top + 1, *outline);
        fill(gb, rp, left, straight_top, left + 1, straight_bottom, *outline);
        fill(gb, rp, right - 1, straight_top, right, straight_bottom, *outline);
        fill(gb, rp, left + radius, top + 1, right - radius, straight_top, inside);
        fill(gb, rp, left + 1, straight_top, right - 1, straight_bottom, inside);
        if (round_bottom) {
            fill(gb, rp, left + radius, bottom - 1, right - radius, bottom, *outline);
            fill(gb, rp, left + radius, straight_bottom, right - radius, bottom - 1, inside);
        }
    } else {
        fill(gb, rp, left + radius, top, right - radius, straight_top, inside);
        fill(gb, rp, left, straight_top, right, straight_bottom, inside);
        if (round_bottom)
            fill(gb, rp, left + radius, straight_bottom, right - radius, bottom, inside);
    }

    // The corners, each a square of the radius about the centre of its curve.
    Vector<u32, 32 * 32> pixels;
    pixels.resize(radius * radius);
    auto outer = static_cast<float>(radius);
    auto inner = static_cast<float>(radius - 1);
    auto corner = [&](int corner_left, int corner_top, int centre_x, int centre_y) {
        for (int y = 0; y < radius; ++y) {
            for (int x = 0; x < radius; ++x) {
                u32 in_shape = 0;
                u32 in_inside = 0;
                for (int sy = 0; sy < 4; ++sy) {
                    for (int sx = 0; sx < 4; ++sx) {
                        auto dx = static_cast<float>(corner_left + x - centre_x) + (static_cast<float>(sx) + 0.5f) / 4;
                        auto dy = static_cast<float>(corner_top + y - centre_y) + (static_cast<float>(sy) + 0.5f) / 4;
                        auto distance = dx * dx + dy * dy;
                        if (distance > outer * outer)
                            continue;
                        ++in_shape;
                        if (!outline.has_value() || distance <= inner * inner)
                            ++in_inside;
                    }
                }
                auto edge = outline.value_or(inside);
                auto part = [&](int shift) { return (channel(under, shift) * (16 - in_shape) + channel(edge, shift) * (in_shape - in_inside) + channel(inside, shift) * in_inside) / 16; };
                pixels[y * radius + x] = 0xFF000000 | part(16) << 16 | part(8) << 8 | part(0);
            }
        }
        graphics_Rect area { corner_left, corner_top, corner_left + radius, corner_top + radius };
        WritePixelArray(gb, rp, reinterpret_cast<u8 const*>(pixels.data()), static_cast<u32>(radius * 4), PixelFormat_bgra32, 0, 0, &area);
    };
    corner(left, top, left + radius, top + radius);
    corner(right - radius, top, right - radius, top + radius);
    if (round_bottom) {
        corner(left, bottom - radius, left + radius, bottom - radius);
        corner(right - radius, bottom - radius, right - radius, bottom - radius);
    }
}

// The window's backfill: what is uncovered of it, and the ground its gadgets stand on, in its ground colour. Called
// from intuition's task and the layers', so it touches nothing but the RastPort it is handed, whose pen and draw mode it
// puts back.
static uintptr_t paint_ground(Hook* hook, void* object, void* message)
{
    auto const* s = static_cast<BrowserWindow::System const*>(hook->data);
    auto* rp = static_cast<RastPort*>(object);
    auto const* fill_message = static_cast<BackFillMsg const*>(message);
    if (!s || !rp || !fill_message)
        return 0;
    u32 pen = 0;
    u32 mode = 0;
    TagItem saved[] = { tag(RPTAG_APen, &pen), tag(RPTAG_DrMd, &mode), tag_end() };
    GetRPAttrs(s->graphics, rp, saved);
    set_pen(s->graphics, rp, s->ground);
    RectFill(s->graphics, rp, &fill_message->area);
    TagItem restore[] = { tag(RPTAG_APen, pen), tag(RPTAG_DrMd, mode), tag_end() };
    SetRPAttrs(s->graphics, rp, restore);
    return 0;
}

void BrowserWindow::System::draw_rule(RastPort* rp) const
{
    fill(graphics, rp, 0, 0, canvas_size().width(), page_top, mix(ground, ink, 48));
}

RastPort* BrowserWindow::System::strip_picture_of(RastPort* shown, int width, int height)
{
    if (strip_picture && strip_picture_width == width && strip_picture_height == height)
        return strip_picture_rp;
    free_strip_picture();
    if (width <= 0 || height <= 0)
        return nullptr;
    // In the canvas's own format, so that the copy is a plain one.
    TagItem bitmap_tags[] = { tag(BMTAG_Width, width), tag(BMTAG_Height, height), tag(BMTAG_Friend, shown), tag_end() };
    strip_picture = AllocBitMapTagList(graphics, bitmap_tags);
    if (!strip_picture)
        return nullptr;
    TagItem rp_tags[] = { tag(RPTAG_Surface, strip_picture), tag_end() };
    strip_picture_rp = CreateRastPortTagList(graphics, rp_tags);
    if (!strip_picture_rp) {
        free_strip_picture();
        return nullptr;
    }
    TagItem font_tags[] = { tag(RPTAG_Font, draw_info->font), tag_end() };
    SetRPAttrs(graphics, strip_picture_rp, font_tags);
    strip_picture_width = width;
    strip_picture_height = height;
    return strip_picture_rp;
}

void BrowserWindow::System::free_strip_picture()
{
    if (strip_picture_rp)
        FreeRastPort(graphics, strip_picture_rp);
    if (strip_picture)
        graphics_FreeBitMap(graphics, strip_picture);
    strip_picture_rp = nullptr;
    strip_picture = nullptr;
    strip_picture_width = 0;
    strip_picture_height = 0;
}

// What the address ends with when a shortcut of the browser's is typed in it: this and the key's letter, with this
// for Shift held.
static constexpr u32 address_shortcut = 0x100;
static constexpr u32 address_shortcut_shifted = 0x80;

// The address's edit hook, after the system's own: a key held with Ctrl or Command that is one of the browser's
// shortcuts - a tab opened, closed or turned to, the browser ended, the page reloaded - ends the field instead of
// going into it, the text as it was, with the shortcut as the field's code. Called from intuition's task: it reads
// and writes only the work it is handed.
static uintptr_t address_key(Hook*, void* object, void* message)
{
    auto* work = static_cast<SGWork*>(object);
    auto const* command = static_cast<u32 const*>(message);
    if (!work || !command || *command != SGH_KEY || !work->event)
        return 0;
    auto qualifier = work->event->qualifier;
    if (!(qualifier & (IEQUALIFIER_CONTROL | IEQUALIFIER_LCOMMAND | IEQUALIFIER_RCOMMAND)))
        return 0;
    auto key = work->code;
    // A letter with Ctrl comes as its control character.
    if (key >= 1 && key <= 26 && key != 0x09)
        key += 0x60;
    if (key >= 'A' && key <= 'Z')
        key += 0x20;
    bool shortcut = key == 'w' || key == 't' || key == 'q' || key == 'r' || key == 0x09 || (key >= '1' && key <= '9');
    if (!shortcut)
        return 0;
    work->actions = (work->actions & ~static_cast<u32>(SGA_USE | SGA_BEEP | SGA_NEXTACTIVE | SGA_PREVACTIVE)) | SGA_END;
    work->edit_op = EO_NOOP;
    work->code = address_shortcut | key | ((qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT)) ? address_shortcut_shifted : 0);
    return 1;
}

// --- The title bar's buttons -----------------------------------------------------------------------------------------

// The glyph an image of the buttons' class draws: one of sysiclass's (SYSIA_Which's values).
static constexpr u32 BUTTONIA_Glyph = TAG_USER + 0x4C420001;

// An image of the buttons' class: the system's own image of the gadget, at the size a title bar of the screen's font
// gives it, which it draws and then takes the bevel off - the ring of its edge, and the line where the bar begins or
// ends - by painting the bar's ground over it. The glyph inside is the system's, to the pixel, in every state.
struct ButtonImage {
    Object* system_image;
    // sysiclass draws the right-hand ones a column to the left, into the groove where the bar ends; these have none.
    i32 shift;
    i32 width;
    i32 height;
};

static void draw_button_image(BrowserWindow::System const& s, ButtonImage const& image, ImpDraw const& draw)
{
    if (!image.system_image || image.width < 4 || image.height < 4)
        return;
    auto* gb = s.graphics;
    auto* rp = draw.rast_port;
    auto* draw_info = draw.draw_info ? draw.draw_info : s.draw_info;
    DrawImageState(s.intuition, rp, image.system_image, draw.offset.x + image.shift, draw.offset.y, draw.state, draw_info);

    bool pressed = draw.state == IDS_SELECTED || draw.state == IDS_INACTIVESELECTED;
    bool inactive = draw.state == IDS_INACTIVENORMAL || draw.state == IDS_INACTIVESELECTED;
    auto part = inactive ? PART_TITLE_INACTIVE : PART_TITLE;
    Pen ground = GetStyleAttr(s.intuition, draw_info, nullptr, part, pressed ? STATE_PRESSED : STATE_NORMAL, STYLE_Background);

    u32 saved_pen = 0;
    u32 saved_mode = 0;
    TagItem saved[] = { tag(RPTAG_APen, &saved_pen), tag(RPTAG_DrMd, &saved_mode), tag_end() };
    GetRPAttrs(gb, rp, saved);
    auto left = draw.offset.x;
    auto top = draw.offset.y;
    auto right = left + image.width;
    auto bottom = top + image.height;
    // Two columns at each side: the edge's, and the line beside it where the bar begins or ends.
    fill(gb, rp, left, top, right, top + 1, ground);
    fill(gb, rp, left, bottom - 1, right, bottom, ground);
    fill(gb, rp, left, top, left + 2, bottom, ground);
    fill(gb, rp, right - 2, top, right, bottom, ground);
    TagItem restore[] = { tag(RPTAG_APen, saved_pen), tag(RPTAG_DrMd, saved_mode), tag_end() };
    SetRPAttrs(gb, rp, restore);
}

// The buttons' image class, a private one from imageclass. Called from intuition's task as well as ours, it touches
// only the RastPort it is handed and the system image it keeps.
static uintptr_t dispatch_button_image(Hook* hook, void* object, void* message)
{
    auto* cl = reinterpret_cast<intuition_Class*>(hook);
    auto const& s = *reinterpret_cast<BrowserWindow::System const*>(cl->user_data);
    auto* msg = static_cast<Msg*>(message);
    auto* o = static_cast<Object*>(object);
    if (!msg)
        return 0;
    auto own = [&](Object* of) { return reinterpret_cast<ButtonImage*>(reinterpret_cast<uintptr_t>(of) + cl->inst_offset); };
    switch (msg->method_id) {
    case OM_NEW: {
        auto made = SendSuperMessage(s.intuition, cl, o, msg);
        if (!made)
            return 0;
        auto const* tags = reinterpret_cast<OpSet const*>(msg)->attr_list;
        auto* image = own(reinterpret_cast<Object*>(made));
        image->width = static_cast<i32>(GetTagData(s.utility, IA_Width, 0, tags));
        image->height = static_cast<i32>(GetTagData(s.utility, IA_Height, 0, tags));
        auto which = static_cast<u32>(GetTagData(s.utility, BUTTONIA_Glyph, CLOSEIMAGE, tags));
        image->shift = which == CLOSEIMAGE ? 0 : 1;
        TagItem system_tags[] = {
            tag(SYSIA_Which, which),
            tag(SYSIA_DrawInfo, s.draw_info),
            tag(IA_Width, image->width),
            tag(IA_Height, image->height),
            tag_end(),
        };
        image->system_image = NewObjectTagList(s.intuition, nullptr, SYSICLASS, system_tags);
        if (!image->system_image) {
            Msg gone { OM_DISPOSE };
            SendSuperMessage(s.intuition, cl, reinterpret_cast<Object*>(made), &gone);
            return 0;
        }
        return made;
    }
    case OM_DISPOSE:
        if (o && own(o)->system_image) {
            DisposeObject(s.intuition, own(o)->system_image);
            own(o)->system_image = nullptr;
        }
        return SendSuperMessage(s.intuition, cl, o, msg);
    case IM_DRAW:
    case IM_DRAWFRAME:
        if (o)
            draw_button_image(s, *own(o), *reinterpret_cast<ImpDraw const*>(msg));
        return 1;
    default:
        return SendSuperMessage(s.intuition, cl, o, msg);
    }
}

// --- The pointers ----------------------------------------------------------------------------------------------------

// The pointers drawn as the system draws its own arrow (intuition's input/pointer.zig), a row to a string: `.` clear,
// `X` its grey outline, `o` white.
static constexpr char const* hand_rows[] = {
    ".....XX...........",
    "....XooX..........",
    "....XooX..........",
    "....XooX..........",
    "....XooX..........",
    "....XooXXX........",
    "....XooXooXXX.....",
    "....XooXooXooXX...",
    ".XX.XooXooXooXoX..",
    "XooXXooooooooXooX.",
    "XoooXoooooooooooX.",
    ".XooXoooooooooooX.",
    "..XoooooooooooooX.",
    "..XooooooooooooX..",
    "...XoooooooooooX..",
    "...XooooooooooX...",
    "....XoooooooooX...",
    "....XoooooooooX...",
    "....XXXXXXXXXXX...",
};
// Its point the tip of the finger.
static constexpr int hand_hot_x = 5;
static constexpr int hand_hot_y = 0;

static constexpr char const* text_rows[] = {
    "XXXX.XXXX",
    "XoooXoooX",
    "XXXXoXXXX",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "...XoX...",
    "XXXXoXXXX",
    "XoooXoooX",
    "XXXX.XXXX",
};
// Its point the middle of the beam.
static constexpr int text_hot_x = 4;
static constexpr int text_hot_y = 8;

// A pointer object of a picture drawn in rows; none with no memory for it.
template<size_t row_count>
static void make_pointer(BrowserWindow::System& s, BrowserWindow::System::PointerPicture& picture, char const* const (&rows)[row_count], int hot_x, int hot_y)
{
    auto width = __builtin_strlen(rows[0]);
    auto height = row_count;
    picture.pixels.resize(width * height);
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
            u32 pixel = 0;
            switch (rows[y][x]) {
            case 'X':
                pixel = 0xFF575757;
                break;
            case 'o':
                pixel = 0xFFFFFFFF;
                break;
            default:
                break;
            }
            // In memory as rgba32 is: red, green, blue and coverage, a byte each.
            auto* bytes = reinterpret_cast<u8*>(&picture.pixels[y * width + x]);
            bytes[0] = static_cast<u8>(pixel >> 16);
            bytes[1] = static_cast<u8>(pixel >> 8);
            bytes[2] = static_cast<u8>(pixel);
            bytes[3] = static_cast<u8>(pixel >> 24);
        }
    }
    picture.surface.pixels = reinterpret_cast<u8*>(picture.pixels.data());
    picture.surface.width = static_cast<u32>(width);
    picture.surface.height = static_cast<u32>(height);
    picture.surface.pitch = static_cast<u32>(width * 4);
    picture.surface.size_bytes = width * height * 4;
    picture.surface.format = PixelFormat_rgba32;
    TagItem tags[] = {
        tag(POINTERA_BitMap, &picture.surface),
        tag(POINTERA_XOffset, -hot_x),
        tag(POINTERA_YOffset, -hot_y),
        tag_end(),
    };
    picture.object = NewObjectTagList(s.intuition, nullptr, POINTERCLASS, tags);
}

// --- The window ------------------------------------------------------------------------------------------------------

ErrorOr<NonnullOwnPtr<BrowserWindow>> BrowserWindow::create(Gfx::IntSize size)
{
    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto system_theme = TRY(Gfx::load_system_theme(theme_path.string()));

    auto system = make<System>();
    auto& s = *system;
    s.intuition_library = OpenLibrary(SysBase, INTUITIONNAME, 0);
    s.graphics_library = OpenLibrary(SysBase, GRAPHICSNAME, 0);
    s.string_library = OpenLibrary(SysBase, STRING_LIBRARY, 0);
    s.canvas_library = OpenLibrary(SysBase, CANVAS_LIBRARY, 0);
    s.utility_library = OpenLibrary(SysBase, UTILITYNAME, 0);
    if (!s.intuition_library || !s.graphics_library || !s.string_library || !s.canvas_library || !s.utility_library)
        return Error::from_string_literal("The window wants intuition.library, graphics.library, string.gadget and canvas.gadget");
    s.intuition = reinterpret_cast<IntuitionBase*>(s.intuition_library);
    s.graphics = reinterpret_cast<GraphicsBase*>(s.graphics_library);
    s.utility = reinterpret_cast<UtilityBase*>(s.utility_library);
    s.layers_library = OpenLibrary(SysBase, LAYERSNAME, 0);
    s.layers = reinterpret_cast<LayersBase*>(s.layers_library);
    auto* ib = s.intuition;
    auto* gb = s.graphics;

    // The screen the window goes on, kept for as long as the window is: its pens and its font make the bar.
    s.screen = LockPubScreen(ib, nullptr);
    if (!s.screen)
        return Error::from_string_literal("There is no screen to open the window on");
    s.draw_info = GetScreenDrawInfo(ib, s.screen);
    if (!s.draw_info)
        return Error::from_string_literal("The screen has no DrawInfo");
    if (auto* measure = CreateRastPortTagList(gb, nullptr)) {
        TagItem font_tags[] = { tag(RPTAG_Font, s.draw_info->font), tag_end() };
        SetRPAttrs(gb, measure, font_tags);
        TagItem metric_tags[] = { tag(RPTAG_FontHeight, &s.font_height), tag(RPTAG_FontBaseline, &s.font_baseline), tag_end() };
        GetRPAttrs(gb, measure, metric_tags);
        FreeRastPort(gb, measure);
    }
    if (s.font_height == 0) {
        s.font_height = 13;
        s.font_baseline = 10;
    }
    u32 wide = 0;
    TagItem prefs_tags[] = { tag(IPREFS_WideGadgets, &wide), tag_end() };
    GetPrefs(ib, prefs_tags);

    // The bar's gadgets keep the shapes intuition gives its own (window/_window.zig), at the bar's height.
    s.bar_height = static_cast<int>(s.font_height) + bar_room;
    s.button_height = static_cast<int>(s.font_height) + 3;
    s.button_top = (s.bar_height - s.button_height) / 2;
    s.close_width = s.button_height * (wide ? 20 : 15) / 11;
    s.button_width = s.button_height * (wide ? 24 : 18) / 11;

    // The page as large as asked, or smaller where the screen is: the whole window on it - the screen's title, the
    // tab bar, the toolbar and the edges besides the page - with a margin round it.
    size_t screen_width = 0;
    size_t screen_height = 0;
    TagItem screen_tags[] = { tag(SA_Width, &screen_width), tag(SA_Height, &screen_height), tag_end() };
    GetScreenAttrs(ib, s.screen, screen_tags);
    if (screen_width > 0 && screen_height > 0) {
        auto const margin = 32;
        auto const around_width = edge_width * 2 + margin;
        auto const around_height = s.bar_height + 2 * static_cast<int>(s.font_height) + 16 + edge_width + margin;
        size = {
            clamp(static_cast<int>(screen_width) - around_width, 320, size.width()),
            clamp(static_cast<int>(screen_height) - around_height, 240, size.height()),
        };
    }

    // Light or dark, as the screen's own ground is.
    auto screen_ground = s.pen(BACKGROUNDPEN);
    auto luminance = (channel(screen_ground, 16) * 299 + channel(screen_ground, 8) * 587 + channel(screen_ground, 0) * 114) / 1000;
    bool dark = luminance < 128;
    s.ground = dark ? 0xFF000000 : 0xFFFFFFFF;
    s.ink = dark ? 0xFFFFFFFF : 0xFF000000;
    s.backfill.entry = paint_ground;
    s.backfill.data = &s;
    s.strip_left = 1 + s.close_width + strip_gap;
    s.strip_height = s.bar_height - strip_top;
    s.tab_height = s.strip_height - 1;
    s.strip_width = s.strip_height + 8;
    s.icon_size = min(icon_maximum_size, s.tab_height - 6);

    // The close button at the left, the hide, zoom and depth buttons at the right, as intuition puts its own, and the
    // tabs between: each lives in the top border, which is made deep enough for them, inside the frame's outer line.
    struct Button {
        unsigned id;
        u32 image;
        u32 system_type;
        int width;
        int left;
        bool from_right;
    };
    Button const buttons[] = {
        { ID_CLOSE, CLOSEIMAGE, GTYP_CLOSE, s.close_width, 1, false },
        { ID_HIDE, HIDEIMAGE, GTYP_WHIDE, s.button_width, -3 * s.button_width, true },
        { ID_ZOOM, ZOOMIMAGE, GTYP_WZOOM, s.button_width, -2 * s.button_width, true },
        { ID_DEPTH, DEPTHIMAGE, GTYP_WDEPTH, s.button_width, -s.button_width, true },
    };
    s.button_image_class = MakeClass(ib, nullptr, IMAGECLASS, nullptr, sizeof(ButtonImage));
    if (!s.button_image_class)
        return Error::from_string_literal("The title bar's image class could not be made");
    s.button_image_class->dispatcher.entry = dispatch_button_image;
    s.button_image_class->user_data = reinterpret_cast<uintptr_t>(&s);
    Object* previous = nullptr;
    for (size_t i = 0; i < array_size(buttons); ++i) {
        auto const& button = buttons[i];
        TagItem image_tags[] = {
            tag(BUTTONIA_Glyph, button.image),
            tag(IA_Width, button.width),
            tag(IA_Height, s.button_height),
            tag_end(),
        };
        s.images[i] = NewObjectTagList(ib, s.button_image_class, nullptr, image_tags);
        if (!s.images[i])
            return Error::from_string_literal("The title bar's images could not be made");
        TagItem button_tags[] = {
            tag(GA_ID, button.id),
            tag(button.from_right ? GA_RelRight : GA_Left, button.left),
            tag(GA_Top, s.button_top),
            tag(GA_Width, button.width),
            tag(GA_Height, s.button_height),
            tag(GA_TopBorder, 1),
            tag(GA_SysGadget, 1),
            tag(GA_SysGType, button.system_type),
            tag(GA_Image, s.images[i]),
            tag(previous ? GA_Previous : TAG_IGNORE, previous),
            tag_end(),
        };
        s.buttons[i] = NewObjectTagList(ib, nullptr, BUTTONGCLASS, button_tags);
        if (!s.buttons[i])
            return Error::from_string_literal("The title bar's gadgets could not be made");
        previous = s.buttons[i];
    }
    TagItem tabs_tags[] = {
        tag(GA_ID, ID_TABS),
        tag(GA_Left, s.strip_left),
        tag(GA_Top, strip_top),
        tag(GA_Width, s.strip_width),
        tag(GA_Height, s.strip_height),
        tag(GA_TopBorder, 1),
        tag(GA_RelVerify, 1),
        tag(ICA_TARGET, ICTARGET_IDCMP),
        tag(GA_Previous, previous),
        tag_end(),
    };
    s.tabs = NewObjectTagList(ib, nullptr, CANVAS_CLASS, tabs_tags);

    // Each edge a button with nothing to draw standing for the window's sizing gadget: pressed and dragged, it sizes
    // the window as that gadget would. Each is as deep as the border it lives in, which is made that deep for it.
    TagItem right_tags[] = {
        tag(GA_RelRight, 1 - edge_width),
        tag(GA_Top, s.bar_height),
        tag(GA_Width, edge_width),
        tag(GA_RelHeight, -s.bar_height),
        tag(GA_RightBorder, 1),
        tag(GA_SysGadget, 1),
        tag(GA_SysGType, GTYP_SIZING),
        tag(GA_Previous, s.tabs),
        tag_end(),
    };
    s.edges[0] = NewObjectTagList(ib, nullptr, BUTTONGCLASS, right_tags);
    TagItem bottom_tags[] = {
        tag(GA_Left, 0),
        tag(GA_RelBottom, 1 - edge_width),
        tag(GA_RelWidth, 0),
        tag(GA_Height, edge_width),
        tag(GA_BottomBorder, 1),
        tag(GA_SysGadget, 1),
        tag(GA_SysGType, GTYP_SIZING),
        tag(GA_Previous, s.edges[0]),
        tag_end(),
    };
    s.edges[1] = NewObjectTagList(ib, nullptr, BUTTONGCLASS, bottom_tags);
    if (!s.tabs || !s.edges[0] || !s.edges[1])
        return Error::from_string_literal("The title bar's gadgets could not be made");

    auto button = [&](char const* label, unsigned id) {
        TagItem tags[] = { tag(GA_Text, label), tag(GA_ID, id), tag(GA_RelVerify, 1), tag_end() };
        return NewObjectTagList(ib, nullptr, FRBUTTONCLASS, tags);
    };

    TagItem address_tags[] = {
        tag(GA_ID, ID_ADDRESS),
        tag(GA_RelVerify, 1),
        tag(STRINGA_MaxChars, sizeof(s.address_text) - 1),
        tag(STRINGA_TextVal, s.address_text),
        tag(STRINGA_EditHook, &s.address_hook),
        tag_end(),
    };
    s.address_hook.entry = address_key;
    s.address = NewObjectTagList(ib, nullptr, STRING_CLASS, address_tags);
    s.back = button(" < ", ID_BACK);
    s.forward = button(" > ", ID_FORWARD);
    // Made as "Reload", so that "Stop", shorter, fits the box it keeps.
    s.reload = button("Reload", ID_RELOAD);

    TagItem bar_tags[] = {
        tag(LAYOUTA_Orientation, LORIENT_HORIZ),
        tag(LAYOUTA_Margin, 4),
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
        tag(CANVAS_Height, size.height() + page_top),
        tag(ICA_TARGET, ICTARGET_IDCMP),
        tag_end(),
    };
    s.canvas = NewObjectTagList(ib, nullptr, CANVAS_CLASS, canvas_tags);
    // The toolbar with room round it, and the page below it from edge to edge.
    TagItem layout_tags[] = {
        tag(LAYOUTA_Orientation, LORIENT_VERT),
        tag(LAYOUTA_Margin, 0),
        tag(LAYOUTA_Spacing, 0),
        tag(LAYOUTA_AddChild, NewObjectTagList(ib, nullptr, LAYOUTGCLASS, bar_tags)),
        tag(CHILDA_WeightHeight, 0),
        tag(LAYOUTA_AddChild, s.canvas),
        tag_end(),
    };
    auto* layout = NewObjectTagList(ib, nullptr, LAYOUTGCLASS, layout_tags);
    if (!s.address || !s.back || !s.forward || !s.reload || !s.canvas || !layout)
        return Error::from_string_literal("The window's gadgets could not be made");
    // No title: the tabs are what the bar shows. No close or depth gadget of intuition's: the buttons stand for them.
    TagItem window_tags[] = {
        tag(WA_PubScreen, s.screen),
        tag(WA_BackFill, &s.backfill),
        tag(WA_DragBar, 1),
        tag(WA_HideGadget, 0),
        tag(WA_Activate, 1),
        tag(WA_ReportMouse, 1),
        tag(WA_Gadgets, s.buttons[0]),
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

    // The tabs are drawn in the screen's font, as the bar's title would be.
    auto* tabs_rp = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.tabs));
    if (tabs_rp) {
        TagItem font_tags[] = { tag(RPTAG_Font, s.draw_info->font), tag_end() };
        SetRPAttrs(gb, tabs_rp, font_tags);
    }

    make_pointer(s, s.hand_pointer, hand_rows, hand_hot_x, hand_hot_y);
    make_pointer(s, s.text_pointer, text_rows, text_hot_x, text_hot_y);

    return adopt_own(*new BrowserWindow(move(system), move(system_theme)));
}

// The page as the window shows it from the front backing store (flush_frame).
struct BrowserWindow::PagePicture {
    AK_ALLOC_WITH_KMALLOC;

    // What layers.library is given: the one shown, and the next.
    rtg_Surface surfaces[2] {};
    int shown { -1 };
    // Where in the window's layer.
    graphics_Rect area {};
    // Whose front backing store it is.
    Tab const* tab { nullptr };
    Optional<i32> bitmap_id;
    // Refused once - a screen not composed, a display in other pixels: the canvas from then on.
    bool refused { false };
};

BrowserWindow::BrowserWindow(NonnullOwnPtr<System> system, Core::AnonymousBuffer system_theme)
    : m_system(move(system))
    , m_system_theme(move(system_theme))
    , m_page_picture(make<PagePicture>())
{
    m_poll_timer = Core::Timer::create_repeating(poll_interval, [this] { poll_window(); });
    m_poll_timer->start();
}

BrowserWindow::~BrowserWindow()
{
    if (m_poll_timer)
        m_poll_timer->stop();
    // The backing stores go with the tabs, before the window: it shows none of them any longer.
    stop_page_picture(false);
    release_after_flush();
    // The dialogs' windows go before the window they belong with.
    for (auto& tab : m_tabs)
        tab->dialog = nullptr;
}

// The canvas as the layout made it: the window may have been fitted to the screen.
Gfx::IntSize BrowserWindow::viewport_size() const
{
    return m_system->page_size();
}

void BrowserWindow::quit()
{
    if (m_poll_timer)
        m_poll_timer->stop();
    Core::EventLoop::current().quit(0);
}

// --- Tabs ------------------------------------------------------------------------------------------------------------

Tab* BrowserWindow::tab_for(u64 view_id)
{
    for (auto& tab : m_tabs) {
        if (tab->view_id == view_id)
            return tab.ptr();
    }
    return nullptr;
}

size_t BrowserWindow::index_of(Tab const& tab) const
{
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].ptr() == &tab)
            return i;
    }
    VERIFY_NOT_REACHED();
}

// What the Hub is to know of a view to show it in this window: shown or not, it is told the size it would be.
void BrowserWindow::attach_view(Tab& tab, bool shown)
{
    auto size = viewport_size();
    auto id = tab.view_id;
    hub().async_view_set_presents_from_cpu_memory(id, true);
    hub().async_view_set_viewport(id, Web::DevicePixelSize { size.width(), size.height() }, 1.0);
    hub().async_view_set_window_size(id, size);
    // A tab that is not the one in front is not painted.
    hub().async_view_set_system_visibility_state(id, shown ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
    hub().async_view_set_has_system_focus(id, shown && m_window_active);
    hub().async_view_set_current_tab_of_window(id, shown);
    if (shown)
        hub().async_active_view_changed(id);
}

Tab& BrowserWindow::add_tab(u64 view_id, size_t at, bool activate)
{
    at = min(at, m_tabs.size());
    m_tabs.insert(at, make<Tab>(view_id));
    auto& tab = *m_tabs[at];
    if (m_tabs.size() == 1) {
        m_active = 0;
        attach_view(tab, true);
        show_tab_state();
    } else {
        if (at <= m_active)
            ++m_active;
        attach_view(tab, false);
        if (activate)
            activate_tab(tab);
    }
    layout_tabs();
    return tab;
}

Tab* BrowserWindow::tab_with_url(URL::URL const& url)
{
    for (auto& tab : m_tabs) {
        if (tab->url.has_value() && *tab->url == url)
            return tab.ptr();
    }
    return nullptr;
}

Tab& BrowserWindow::open_tab(URL::URL const& url, bool activate)
{
    auto size = viewport_size();
    auto view = hub().create_view({
        .is_private = WebView::IsPrivate::No,
        .device_pixel_ratio = 1.0,
        .maximum_frames_per_second = 60,
        .display_id = {},
        .high_dynamic_range_headroom = {},
        .system_theme = m_system_theme,
        .screen_rects = WebView::ViewImplementation::ScreenRects { .rects = { { 0, 0, size.width(), size.height() } }, .available_rects = { { 0, 0, size.width(), size.height() } }, .main_screen_index = 0 },
        .owner_view_id = {},
        .websites_prefer_dark = false,
        .is_tab = true,
    });
    auto& tab = add_tab(view.view_id(), m_tabs.size(), activate);
    tab.url = url;
    if (is_active(tab))
        show_tab_state();
    hub().async_view_load(tab.view_id, url, Web::Bindings::NavigationHistoryBehavior::Auto);
    return tab;
}

void BrowserWindow::adopt_view(u64 opener_view_id, u64 view_id, Hub::ViewState const& state, bool activate)
{
    auto at = m_tabs.size();
    if (auto* opener = tab_for(opener_view_id))
        at = index_of(*opener) + 1;
    auto& tab = add_tab(view_id, at, activate);
    did_change_state(tab, state);
    did_change_title(tab, state.title);
    did_change_url(tab, state.url);
}

void BrowserWindow::activate_tab(Tab& tab)
{
    auto index = index_of(tab);
    if (index == m_active)
        return;
    auto& old = active_tab();
    hub().async_view_set_system_visibility_state(old.view_id, Web::HTML::VisibilityState::Hidden);
    hub().async_view_set_has_system_focus(old.view_id, false);
    hub().async_view_set_current_tab_of_window(old.view_id, false);
    m_active = index;
    hub().async_view_set_system_visibility_state(tab.view_id, Web::HTML::VisibilityState::Visible);
    hub().async_view_set_has_system_focus(tab.view_id, m_window_active);
    hub().async_view_set_current_tab_of_window(tab.view_id, true);
    hub().async_active_view_changed(tab.view_id);
    // A press held on the page that was in front is no longer the page's.
    m_canvas_pressed = false;
    m_held_mouse_buttons = MouseButton::None;
    show_tab_state();
    draw_tabs();
}

void BrowserWindow::close_tab(Tab& tab)
{
    auto index = index_of(tab);
    bool was_active = index == m_active;
    // Its dialog goes with it, unanswered: the page it would answer is gone.
    tab.dialog = nullptr;
    hub().async_destroy_view(tab.view_id);
    if (m_page_picture->tab == &tab) {
        stop_page_picture();
        release_after_flush();
    }
    m_tabs.remove(index);
    if (m_tabs.is_empty()) {
        quit();
        return;
    }
    if (index < m_active || m_active >= m_tabs.size())
        --m_active;
    if (was_active) {
        auto& shown = active_tab();
        hub().async_view_set_system_visibility_state(shown.view_id, Web::HTML::VisibilityState::Visible);
        hub().async_view_set_has_system_focus(shown.view_id, m_window_active);
        hub().async_view_set_current_tab_of_window(shown.view_id, true);
        hub().async_active_view_changed(shown.view_id);
        m_canvas_pressed = false;
        m_held_mouse_buttons = MouseButton::None;
        show_tab_state();
    }
    m_strip_hover = {};
    layout_tabs();
}

void BrowserWindow::cycle_tabs(int delta)
{
    auto count = static_cast<int>(m_tabs.size());
    auto next = ((static_cast<int>(m_active) + delta) % count + count) % count;
    activate_tab(*m_tabs[next]);
}

// What the address shows of a URL: the new tab page's is left empty, to be typed in.
static ByteString address_text_of(URL::URL const& url)
{
    if (url == URL::URL::about("newtab"sv))
        return {};
    return url.serialize().to_byte_string();
}

// What the window shows of the tab in front: its address, its buttons, its title on the screen's bar, its page.
void BrowserWindow::show_tab_state()
{
    auto& s = *m_system;
    auto& tab = active_tab();

    auto text = tab.url.has_value() ? address_text_of(*tab.url) : ByteString {};
    auto length = min(text.length(), sizeof(s.address_text) - 1);
    __builtin_memcpy(s.address_text, text.characters(), length);
    s.address_text[length] = 0;
    TagItem address_tags[] = { tag(STRINGA_TextVal, s.address_text), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.address, s.window, address_tags);

    TagItem back_tags[] = { tag(GA_Disabled, !tab.can_navigate_back), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.back, s.window, back_tags);
    TagItem forward_tags[] = { tag(GA_Disabled, !tab.can_navigate_forward), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.forward, s.window, forward_tags);
    TagItem reload_tags[] = { tag(GA_Text, tab.loading ? "Stop" : "Reload"), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.reload, s.window, reload_tags);

    // The page's title alone: pages name their site in it already, Ladybird's own pages too.
    auto title = tab.title.is_empty() ? ByteString("Ladybird"sv) : tab.title;
    auto title_length = min(title.length(), sizeof(s.screen_title) - 1);
    __builtin_memcpy(s.screen_title, title.characters(), title_length);
    s.screen_title[title_length] = 0;
    SetWindowTitles(s.intuition, s.window, TITLE_UNCHANGED, s.screen_title);

    // What the page's lost process left, its last frame, or nothing until it has one - in the canvas, where the
    // window shows it from rather than from a backing store; a frame all of it.
    m_damage_everywhere = true;
    if (tab.shows_crash || !tab.backing_stores.displayed_frame().has_value()) {
        stop_page_picture(false);
        release_after_flush();
    }
    if (tab.shows_crash) {
        draw_crash_page();
    } else if (tab.backing_stores.displayed_frame().has_value()) {
        flush_frame();
    } else if (auto* rp = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.canvas))) {
        auto size = s.canvas_size();
        fill(s.graphics, rp, 0, page_top, size.width(), size.height(), s.ground);
        s.draw_rule(rp);
        QueueGadgetRefresh(s.intuition, s.canvas);
    }
    update_pointer();
}

// --- The tabs' picture -----------------------------------------------------------------------------------------------

// The tabs share what of the bar is not the gadgets' and the room to drag by, each as wide as a title wants up to
// a point, and no narrower than its icon; the picture is as wide as they are with the +.
void BrowserWindow::layout_tabs()
{
    auto& s = *m_system;
    auto window_width = static_cast<int>(s.window_attr(WA_Width));
    auto plus_width = s.tab_height + 4;
    auto room = window_width - s.strip_left - 3 * s.button_width - 1 - drag_room - plus_width;
    auto count = max(static_cast<int>(m_tabs.size()), 1);
    auto narrowest = s.icon_size + 2 * tab_padding;
    s.tab_width = clamp(room / count, narrowest, tab_maximum_width);
    auto width = max(static_cast<int>(m_tabs.size()) * s.tab_width + plus_width, 1);
    if (width != s.strip_width) {
        s.strip_width = width;
        // The picture follows its box; the bar is drawn again where it grew or gave room back.
        TagItem tags[] = { tag(GA_Width, width), tag(CANVAS_Width, 0), tag(CANVAS_Height, 0), tag_end() };
        SetGadgetAttrsTagList(s.intuition, s.tabs, s.window, tags);
        auto* rp = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.tabs));
        if (rp) {
            TagItem font_tags[] = { tag(RPTAG_Font, s.draw_info->font), tag_end() };
            SetRPAttrs(s.graphics, rp, font_tags);
        }
        draw_tabs();
        RefreshWindowFrame(s.intuition, s.window);
        return;
    }
    draw_tabs();
}

BrowserWindow::StripTarget BrowserWindow::strip_target_at(Gfx::IntPoint point) const
{
    auto const& s = *m_system;
    if (point.y() < 0 || point.y() >= s.strip_height || point.x() < 0)
        return {};
    auto tabs_end = static_cast<int>(m_tabs.size()) * s.tab_width;
    if (point.x() < tabs_end) {
        auto index = static_cast<size_t>(point.x() / s.tab_width);
        auto close_size = min(s.tab_height - 8, 14);
        auto close_left = static_cast<int>(index + 1) * s.tab_width - tab_padding - close_size;
        auto close_top = (s.tab_height - close_size) / 2;
        if (point.x() >= close_left - 3 && point.x() < close_left + close_size + 3 && point.y() >= close_top - 3 && point.y() < close_top + close_size + 3)
            return { StripTarget::Kind::Close, index };
        return { StripTarget::Kind::Tab, index };
    }
    if (point.x() < tabs_end + s.tab_height + 4)
        return { StripTarget::Kind::NewTab, 0 };
    return {};
}

// A tab's icon at the size the tab shows it: each pixel the mean of the page's pixels it covers, kept unpremultiplied.
void BrowserWindow::make_icon(Tab& tab)
{
    auto size = m_system->icon_size;
    tab.icon.clear();
    tab.icon_size = 0;
    if (!tab.favicon || size <= 0)
        return;
    auto const& bitmap = *tab.favicon;
    auto source_width = bitmap.width();
    auto source_height = bitmap.height();
    if (source_width <= 0 || source_height <= 0)
        return;
    bool premultiplied = bitmap.alpha_type() == Gfx::AlphaType::Premultiplied;
    tab.icon.resize(size * size);
    for (int y = 0; y < size; ++y) {
        auto y0 = y * source_height / size;
        auto y1 = max(y0 + 1, (y + 1) * source_height / size);
        for (int x = 0; x < size; ++x) {
            auto x0 = x * source_width / size;
            auto x1 = max(x0 + 1, (x + 1) * source_width / size);
            u32 a = 0, r = 0, g = 0, b = 0, n = 0;
            for (int sy = y0; sy < y1; ++sy) {
                for (int sx = x0; sx < x1; ++sx) {
                    auto color = bitmap.get_pixel(sx, sy);
                    u32 alpha = color.alpha();
                    a += alpha;
                    // Summed premultiplied, so that a clear pixel's colour counts for nothing.
                    r += premultiplied ? color.red() : color.red() * alpha / 255;
                    g += premultiplied ? color.green() : color.green() * alpha / 255;
                    b += premultiplied ? color.blue() : color.blue() * alpha / 255;
                    ++n;
                }
            }
            u32 pixel = 0;
            if (a > 0) {
                auto unpremultiply = [&](u32 c) { return min(255u, c * 255 / a); };
                pixel = (a / n) << 24 | unpremultiply(r) << 16 | unpremultiply(g) << 8 | unpremultiply(b);
            }
            tab.icon[y * size + x] = pixel;
        }
    }
    tab.icon_size = size;
}

void BrowserWindow::draw_tabs()
{
    auto& s = *m_system;
    auto* gb = s.graphics;
    auto* shown = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.tabs));
    if (!shown)
        return;
    // Drawn aside and copied in at once; in place only without the memory for that.
    auto* rp = s.strip_picture_of(shown, s.strip_width, s.tab_height + 1);
    if (!rp)
        rp = shown;
    BeginDraw(gb, rp);

    auto part = m_window_active ? PART_TITLE : PART_TITLE_INACTIVE;
    Pen bar_ground = GetStyleAttr(s.intuition, s.draw_info, nullptr, part, STATE_NORMAL, STYLE_Background);
    Pen bar_ink = GetStyleAttr(s.intuition, s.draw_info, nullptr, part, STATE_NORMAL, STYLE_TextPen);
    Pen page_ground = s.ground;
    Pen page_ink = s.ink;
    Pen hover_ground = mix(bar_ground, page_ground, 128);
    // The line the frame draws along the foot of the bar, which the tab in front stands on and opens.
    Pen edge = s.pen(SHADOWPEN);

    auto height = s.tab_height;
    auto width = s.strip_width;
    fill(gb, rp, 0, 0, width, height, bar_ground);
    fill(gb, rp, 0, height, width, height + 1, edge);

    auto close_size = min(height - 8, 14);
    auto baseline = (height - static_cast<int>(s.font_height)) / 2 + static_cast<int>(s.font_baseline);
    auto count = m_tabs.size();
    for (size_t i = 0; i < count; ++i) {
        auto& tab = *m_tabs[i];
        auto left = static_cast<int>(i) * s.tab_width;
        auto right = left + s.tab_width;
        bool active = i == m_active;
        bool hovered = (m_strip_hover.kind == StripTarget::Kind::Tab || m_strip_hover.kind == StripTarget::Kind::Close) && m_strip_hover.index == i;
        Pen ground = active ? page_ground : (hovered ? hover_ground : bar_ground);
        Pen ink = active ? page_ink : bar_ink;

        // The tab in front stands up out of the window, its top corners round; the others are parted by a line.
        if (active) {
            // Outlined in the frame's line, which it opens at its foot: the tab is one with the window below it.
            // A soft shadow down its right side, from where its corner's curve ends.
            fill(gb, rp, right, tab_radius + 1, right + 1, height, mix(bar_ground, edge, 72));
            fill_smooth_round(gb, rp, left, 0, right, height + 1, tab_radius + 1, bar_ground, ground, edge);
        } else if (hovered) {
            fill_smooth_round(gb, rp, left + 1, 1, right - 1, height, tab_radius, bar_ground, ground);
        } else if (i + 1 < count && i + 1 != m_active && !(m_strip_hover.index == i + 1 && m_strip_hover.kind != StripTarget::Kind::None && m_strip_hover.kind != StripTarget::Kind::NewTab)) {
            fill(gb, rp, right - 1, 6, right, height - 5, mix(bar_ground, bar_ink, 80));
        }

        // The icon: a spinner while the page loads, then the page's own, or a sheet for a page without one.
        auto icon_left = left + tab_padding;
        auto icon_top = (height - s.icon_size) / 2;
        if (tab.loading) {
            // The dots of a ring, the newest darkest.
            static constexpr int ring[spinner_steps][2] = { { 0, -6 }, { 4, -4 }, { 6, 0 }, { 4, 4 }, { 0, 6 }, { -4, 4 }, { -6, 0 }, { -4, -4 } };
            auto centre_x = icon_left + s.icon_size / 2;
            auto centre_y = icon_top + s.icon_size / 2;
            auto scale = s.icon_size;
            for (int k = 0; k < spinner_steps; ++k) {
                auto age = (max(m_spinner_step, 0) - k + spinner_steps) % spinner_steps;
                auto dot_x = centre_x + ring[k][0] * scale / 16;
                auto dot_y = centre_y + ring[k][1] * scale / 16;
                fill(gb, rp, dot_x - 1, dot_y - 1, dot_x + 2, dot_y + 2, mix(ink, ground, static_cast<u32>(age * 256 / spinner_steps)));
            }
        } else if (tab.icon_size == s.icon_size && !tab.icon.is_empty()) {
            Vector<u32, icon_maximum_size * icon_maximum_size> pixels;
            pixels.resize(tab.icon.size());
            for (size_t p = 0; p < tab.icon.size(); ++p) {
                auto pixel = tab.icon[p];
                auto alpha = pixel >> 24;
                auto blend = [&](int shift) { return (channel(pixel, shift) * alpha + channel(ground, shift) * (255 - alpha)) / 255; };
                pixels[p] = 0xFF000000 | blend(16) << 16 | blend(8) << 8 | blend(0);
            }
            graphics_Rect area { icon_left, icon_top, icon_left + s.icon_size, icon_top + s.icon_size };
            WritePixelArray(gb, rp, reinterpret_cast<u8 const*>(pixels.data()), static_cast<u32>(s.icon_size * 4), PixelFormat_bgra32, 0, 0, &area);
        } else {
            auto sheet = mix(ground, ink, 150);
            auto sheet_left = icon_left + s.icon_size / 6;
            auto sheet_right = icon_left + s.icon_size - s.icon_size / 6;
            fill(gb, rp, sheet_left, icon_top, sheet_right, icon_top + 1, sheet);
            fill(gb, rp, sheet_left, icon_top + s.icon_size - 1, sheet_right, icon_top + s.icon_size, sheet);
            fill(gb, rp, sheet_left, icon_top, sheet_left + 1, icon_top + s.icon_size, sheet);
            fill(gb, rp, sheet_right - 1, icon_top, sheet_right, icon_top + s.icon_size, sheet);
        }

        // The close box, on the tab in front, the one under the pointer, and any wide enough to have room for it.
        bool shows_close = active || hovered || s.tab_width >= tab_width_with_close;
        auto close_left = right - tab_padding - close_size;
        auto close_top = (height - close_size) / 2;
        auto text_left = icon_left + s.icon_size + 6;
        auto text_right = shows_close ? close_left - 4 : right - tab_padding;
        if (text_right - text_left > 6) {
            auto title = tab.title.is_empty() ? (tab.url.has_value() ? tab.url->serialize().to_byte_string() : ByteString("New Tab"sv)) : tab.title;
            set_pen(gb, rp, ink);
            Move(gb, rp, text_left, baseline);
            TextFitted(gb, rp, reinterpret_cast<u8 const*>(title.characters()), static_cast<u32>(title.length()), text_right - text_left);
        }
        if (shows_close) {
            if (m_strip_hover.kind == StripTarget::Kind::Close && m_strip_hover.index == i)
                fill_smooth_round(gb, rp, close_left - 2, close_top - 2, close_left + close_size + 2, close_top + close_size + 2, (close_size + 4) / 2, ground, mix(ground, ink, 48), {}, true);
            set_pen(gb, rp, mix(ground, ink, 200));
            auto inset = close_size / 4;
            auto x0 = close_left + inset;
            auto y0 = close_top + inset;
            auto x1 = close_left + close_size - 1 - inset;
            auto y1 = close_top + close_size - 1 - inset;
            line(gb, rp, x0, y0, x1, y1);
            line(gb, rp, x0 + 1, y0, x1 + 1, y1);
            line(gb, rp, x1, y0, x0, y1);
            line(gb, rp, x1 + 1, y0, x0 + 1, y1);
        }
    }

    // The +, for a new tab.
    auto plus_left = static_cast<int>(count) * s.tab_width;
    auto plus_width = height + 4;
    if (m_strip_hover.kind == StripTarget::Kind::NewTab)
        fill_smooth_round(gb, rp, plus_left + 3, 2, plus_left + plus_width - 3, height - 1, tab_radius, bar_ground, hover_ground, {}, true);
    auto centre_x = plus_left + plus_width / 2;
    auto centre_y = height / 2;
    auto arm = max(3, height / 4);
    // Two pixels thick, its middle between centre - 1 and centre: each arm reaches as far from there.
    fill(gb, rp, centre_x - 1 - arm, centre_y - 1, centre_x + 1 + arm, centre_y + 1, bar_ink);
    fill(gb, rp, centre_x - 1, centre_y - 1 - arm, centre_x + 1, centre_y + 1 + arm, bar_ink);

    EndDraw(gb, rp);
    if (rp != shown)
        BltBitMapRastPort(gb, s.strip_picture, 0, 0, shown, 0, 0, s.strip_width, s.tab_height + 1);
    QueueGadgetRefresh(s.intuition, s.tabs);
}

// The tabs' picture told where it is held: its first word is the press, the rest the drag.
void BrowserWindow::handle_strip_update()
{
    auto& s = *m_system;
    if (m_strip_pressed)
        return;
    m_strip_pressed = true;
    Gfx::IntPoint point { static_cast<int>(static_cast<intptr_t>(s.attr(CANVAS_X, s.tabs))), static_cast<int>(static_cast<intptr_t>(s.attr(CANVAS_Y, s.tabs))) };
    m_strip_press = strip_target_at(point);
    // A tab comes to the front as it is pressed; a close box and the + do what they do when let go over.
    if (m_strip_press.kind == StripTarget::Kind::Tab && m_strip_press.index < m_tabs.size())
        activate_tab(*m_tabs[m_strip_press.index]);
}

void BrowserWindow::handle_strip_release()
{
    auto& s = *m_system;
    if (!m_strip_pressed)
        return;
    m_strip_pressed = false;
    Gfx::IntPoint point { static_cast<int>(static_cast<intptr_t>(s.attr(CANVAS_X, s.tabs))), static_cast<int>(static_cast<intptr_t>(s.attr(CANVAS_Y, s.tabs))) };
    auto released = strip_target_at(point);
    if (released != m_strip_press)
        return;
    switch (released.kind) {
    case StripTarget::Kind::Close:
        if (released.index < m_tabs.size())
            close_tab(*m_tabs[released.index]);
        return;
    case StripTarget::Kind::NewTab:
        open_tab(URL::URL::about("newtab"sv), true);
        ActivateGadget(s.intuition, s.address, s.window, nullptr);
        return;
    default:
        return;
    }
}

// --- What the Hub tells of a tab -------------------------------------------------------------------------------------

void BrowserWindow::load(URL::URL const& url)
{
    hub().async_view_load(active_tab().view_id, url, Web::Bindings::NavigationHistoryBehavior::Auto);
}

void BrowserWindow::reload()
{
    hub().async_view_reload(active_tab().view_id, WebView::BypassCache::No);
}

void BrowserWindow::traverse_the_history_by_delta(int delta)
{
    hub().async_view_traverse_the_history_by_delta(active_tab().view_id, delta);
}

void BrowserWindow::did_change_title(Tab& tab, Utf16String const& title)
{
    tab.title = title.to_utf8().to_byte_string();
    if (is_active(tab))
        show_tab_state();
    draw_tabs();
}

void BrowserWindow::did_change_url(Tab& tab, URL::URL const& url)
{
    tab.url = url;
    if (is_active(tab)) {
        auto& s = *m_system;
        auto text = address_text_of(url);
        auto length = min(text.length(), sizeof(s.address_text) - 1);
        __builtin_memcpy(s.address_text, text.characters(), length);
        s.address_text[length] = 0;
        TagItem tags[] = { tag(STRINGA_TextVal, s.address_text), tag_end() };
        SetGadgetAttrsTagList(s.intuition, s.address, s.window, tags);
    }
    if (tab.title.is_empty())
        draw_tabs();
}

void BrowserWindow::did_change_loading_state(Tab& tab, bool loading)
{
    if (tab.loading == loading)
        return;
    tab.loading = loading;
    if (is_active(tab)) {
        auto& s = *m_system;
        TagItem tags[] = { tag(GA_Text, loading ? "Stop" : "Reload"), tag_end() };
        SetGadgetAttrsTagList(s.intuition, s.reload, s.window, tags);
    }
    draw_tabs();
}

void BrowserWindow::did_change_state(Tab& tab, Hub::ViewState const& state)
{
    bool changed = tab.can_navigate_back != state.can_navigate_back || tab.can_navigate_forward != state.can_navigate_forward;
    tab.can_navigate_back = state.can_navigate_back;
    tab.can_navigate_forward = state.can_navigate_forward;
    if (changed && is_active(tab)) {
        auto& s = *m_system;
        TagItem back_tags[] = { tag(GA_Disabled, !tab.can_navigate_back), tag_end() };
        SetGadgetAttrsTagList(s.intuition, s.back, s.window, back_tags);
        TagItem forward_tags[] = { tag(GA_Disabled, !tab.can_navigate_forward), tag_end() };
        SetGadgetAttrsTagList(s.intuition, s.forward, s.window, forward_tags);
    }
    did_change_loading_state(tab, state.is_loading);
}

void BrowserWindow::did_change_favicon(Tab& tab, RefPtr<Gfx::Bitmap> favicon)
{
    tab.favicon = move(favicon);
    make_icon(tab);
    draw_tabs();
}

void BrowserWindow::did_change_cursor(Tab& tab, Gfx::Cursor const& cursor)
{
    tab.cursor = cursor;
    if (is_active(tab))
        update_pointer();
}

void BrowserWindow::did_crash(Tab& tab, bool for_memory)
{
    tab.crashed_for_memory = for_memory;
    tab.cursor = Gfx::StandardCursor::Arrow;
    tab.dialog = nullptr;
}

void BrowserWindow::did_change_crash_overlay(Tab& tab, bool active)
{
    if (tab.shows_crash == active)
        return;
    tab.shows_crash = active;
    if (is_active(tab))
        show_tab_state();
    draw_tabs();
}

// What the page is the system's pointer, or the one it asks for, which the system may have - busy, none - or this
// window draws itself - a hand over a link, a beam over text. The rest are the system's arrow.
void BrowserWindow::update_pointer()
{
    auto& s = *m_system;
    enum : int {
        Arrow,
        Hand,
        Text,
        Busy,
        Hidden,
    };
    int which = Arrow;
    auto const& tab = active_tab();
    if (m_pointer_over_page && !tab.shows_crash && tab.cursor.has<Gfx::StandardCursor>()) {
        switch (tab.cursor.get<Gfx::StandardCursor>()) {
        case Gfx::StandardCursor::Hand:
            which = s.hand_pointer.object ? Hand : Arrow;
            break;
        case Gfx::StandardCursor::IBeam:
            which = s.text_pointer.object ? Text : Arrow;
            break;
        case Gfx::StandardCursor::Wait:
            which = Busy;
            break;
        case Gfx::StandardCursor::Hidden:
            which = Hidden;
            break;
        default:
            break;
        }
    }
    if (which == s.pointer_shown)
        return;
    s.pointer_shown = which;
    switch (which) {
    case Hand: {
        TagItem tags[] = { tag(WA_Pointer, s.hand_pointer.object), tag_end() };
        SetWindowPointerA(s.intuition, s.window, tags);
        break;
    }
    case Text: {
        TagItem tags[] = { tag(WA_Pointer, s.text_pointer.object), tag_end() };
        SetWindowPointerA(s.intuition, s.window, tags);
        break;
    }
    case Busy: {
        TagItem tags[] = { tag(WA_BusyPointer, 1), tag_end() };
        SetWindowPointerA(s.intuition, s.window, tags);
        break;
    }
    case Hidden: {
        TagItem tags[] = { tag(WA_HidePointer, 1), tag_end() };
        SetWindowPointerA(s.intuition, s.window, tags);
        break;
    }
    default:
        SetWindowPointerA(s.intuition, s.window, nullptr);
        break;
    }
}

// What a tab whose page's process was lost shows in its place, as other browsers do: what happened, and that
// reloading brings the page back.
void BrowserWindow::draw_crash_page()
{
    auto& s = *m_system;
    auto* gb = s.graphics;
    auto* rp = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.canvas));
    if (!rp)
        return;
    auto const& tab = active_tab();
    auto size = s.canvas_size();
    BeginDraw(gb, rp);
    fill(gb, rp, 0, page_top, size.width(), size.height(), s.ground);
    s.draw_rule(rp);

    ByteString title = tab.crashed_for_memory ? "This tab ran out of memory"sv : "This tab crashed"sv;
    ByteString message = tab.crashed_for_memory ? "This page used too much memory, so it was stopped."sv : "The process showing this page stopped unexpectedly."sv;
    auto address = tab.url.has_value() ? tab.url->serialize().to_byte_string() : ByteString {};
    ByteString hint = "Reload to try again (Ctrl-R)."sv;

    auto line_height = static_cast<int>(s.font_height) + 6;
    auto lines = address.is_empty() ? 3 : 4;
    auto top = page_top + max(0, (size.height() - page_top - lines * line_height) / 2 - line_height);
    auto margin = 24;
    auto room = max(0, size.width() - 2 * margin);
    auto write = [&](ByteString const& text, Pen pen, bool bold) {
        TagItem tags[] = { tag(RPTAG_Font, s.draw_info->font), tag(RPTAG_APen, pen), tag(RPTAG_DrMd, DRMD_JAM1), tag(RPTAG_TextStyle, bold ? FSF_BOLD : FS_NORMAL), tag_end() };
        SetRPAttrs(gb, rp, tags);
        auto width = static_cast<int>(TextLength(gb, rp, reinterpret_cast<u8 const*>(text.characters()), static_cast<u32>(text.length())));
        auto left = margin + max(0, (room - width) / 2);
        Move(gb, rp, left, top + static_cast<int>(s.font_baseline));
        TextFitted(gb, rp, reinterpret_cast<u8 const*>(text.characters()), static_cast<u32>(text.length()), room);
        top += line_height;
    };
    auto quiet = mix(s.ground, s.ink, 150);
    write(title, s.ink, true);
    top += line_height / 2;
    write(message, quiet, false);
    if (!address.is_empty())
        write(address, quiet, false);
    write(hint, quiet, false);
    TagItem plain[] = { tag(RPTAG_TextStyle, FS_NORMAL), tag_end() };
    SetRPAttrs(gb, rp, plain);
    EndDraw(gb, rp);
    QueueGadgetRefresh(s.intuition, s.canvas);
}

// --- Dialogs ---------------------------------------------------------------------------------------------------------

void BrowserWindow::show_dialog(Tab& tab, Dialog::Kind kind, Utf16String const& message, Utf16String const& default_text)
{
    auto view_id = tab.view_id;
    auto answer = [view_id, kind](bool accepted, Optional<ByteString> text) {
        switch (kind) {
        case Dialog::Kind::Alert:
            hub().async_view_alert_closed(view_id);
            break;
        case Dialog::Kind::Confirm:
            hub().async_view_confirm_closed(view_id, accepted);
            break;
        case Dialog::Kind::Prompt:
            if (accepted && text.has_value())
                hub().async_view_prompt_closed(view_id, Utf16String::from_utf8(text->view()));
            else
                hub().async_view_prompt_closed(view_id, {});
            break;
        }
    };
    // One at a time: a page waits for its dialog's answer before it can ask again.
    tab.dialog = nullptr;

    // Who is asking, as other browsers say it: the page's site, or the page.
    ByteString title = "This page says"sv;
    if (tab.url.has_value() && !tab.url->serialized_host().is_empty())
        title = ByteString::formatted("{} says", tab.url->serialized_host());

    auto dialog = Dialog::create(kind, title, message.to_utf8().to_byte_string(), default_text.to_utf8().to_byte_string(), move(answer));
    if (dialog.is_error()) {
        warnln("A dialog could not be shown: {}", dialog.error());
        // Answered at once, as declined, so that the page does not wait for ever.
        switch (kind) {
        case Dialog::Kind::Alert:
            hub().async_view_alert_closed(view_id);
            break;
        case Dialog::Kind::Confirm:
            hub().async_view_confirm_closed(view_id, false);
            break;
        case Dialog::Kind::Prompt:
            hub().async_view_prompt_closed(view_id, {});
            break;
        }
        return;
    }
    tab.dialog = dialog.release_value();
    // Its tab comes to the front with it, as the page's question is about what the tab shows.
    activate_tab(tab);
}

void BrowserWindow::accept_dialog(Tab& tab)
{
    if (tab.dialog)
        tab.dialog->accept();
    tab.dialog = nullptr;
}

void BrowserWindow::dismiss_dialog(Tab& tab)
{
    if (tab.dialog)
        tab.dialog->dismiss();
    tab.dialog = nullptr;
}

void BrowserWindow::set_dialog_text(Tab& tab, Utf16String const& text)
{
    if (tab.dialog)
        tab.dialog->set_text(text.to_utf8().to_byte_string());
}

void BrowserWindow::poll_dialogs()
{
    for (auto& tab : m_tabs) {
        if (tab->dialog && !tab->dialog->poll())
            tab->dialog = nullptr;
    }
}

// --- Frames ----------------------------------------------------------------------------------------------------------

void BrowserWindow::release_backing_store(u64 page_id, i32 bitmap_id)
{
    if (bitmap_id >= 0)
        hub().async_release_backing_store(page_id, bitmap_id);
}

void BrowserWindow::did_install_backing_stores(Tab& tab, u64 page_id, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage> backing_stores)
{
    will_change_backing_stores(tab);
    // Backing stores that can't be imported are refused, and the front one goes straight back.
    auto front_bitmap_id = bitmap_ids.first();
    if (auto result = tab.backing_stores.install(move(bitmap_ids), move(backing_stores)); result.is_error()) {
        warnln("Could not install backing stores for page {}: {}", page_id, result.error());
        release_backing_store(page_id, front_bitmap_id);
    }
}

void BrowserWindow::did_add_backing_stores(Tab& tab, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage> backing_stores)
{
    if (auto result = tab.backing_stores.add(move(bitmap_ids), move(backing_stores)); result.is_error())
        warnln("Could not add backing stores: {}", result.error());
}

void BrowserWindow::did_retire_backing_stores(Tab& tab, ReadonlySpan<i32> bitmap_ids)
{
    will_change_backing_stores(tab);
    tab.backing_stores.retire(bitmap_ids);
}

void BrowserWindow::will_change_backing_stores(Tab& tab)
{
    if (m_page_picture->tab != &tab)
        return;
    stop_page_picture();
    release_after_flush();
    if (is_active(tab))
        schedule_frame_flush();
}

void BrowserWindow::did_present_backing_store(Tab& tab, u64 page_id, i32 bitmap_id, Gfx::IntSize size, double device_pixel_ratio)
{
    // The new front store is shown once the Hub says it is accepted; the one it replaced is read no more - but where
    // the window shows it as it is, only once the new one has taken its place.
    auto result = tab.backing_stores.present(bitmap_id, size, device_pixel_ratio);
    auto const& picture = *m_page_picture;
    if (result.did_swap && picture.tab == &tab && picture.bitmap_id == result.bitmap_id_to_release) {
        m_release_pages.append(page_id);
        m_release_bitmaps.append(result.bitmap_id_to_release);
        schedule_frame_flush();
        return;
    }
    release_backing_store(page_id, result.bitmap_id_to_release);
}

void BrowserWindow::did_accept_backing_store(Tab& tab, i32, Gfx::IntRect damage_rect)
{
    if (!is_active(tab))
        return;
    m_damage = m_damage.is_empty() ? damage_rect : m_damage.united(damage_rect);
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

void BrowserWindow::release_after_flush()
{
    for (size_t i = 0; i < m_release_bitmaps.size(); ++i)
        release_backing_store(m_release_pages[i], m_release_bitmaps[i]);
    m_release_pages.clear();
    m_release_bitmaps.clear();
}

// The page put in the window: of the frame in the front backing store, what changed since the last one was put
// there. On a screen whose windows are composed it is shown from the backing store as it is - layers.library copies
// it on to the display, what changed, and all of it whenever the window is shown again - rather than copied into the
// canvas, which intuition copies into the window, which layers.library copies on to the display.
void BrowserWindow::flush_frame()
{
    ScopeGuard released = [this] { release_after_flush(); };
    auto& s = *m_system;
    if (active_tab().shows_crash)
        return;
    auto frame = active_tab().backing_stores.displayed_frame();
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
    auto page = s.page_size();
    Gfx::IntSize shown { min(min(size.width(), bitmap->width()), page.width()), min(min(size.height(), bitmap->height()), page.height()) };
    if (shown.is_empty())
        return;
    Gfx::IntRect whole { {}, shown };
    auto damage = m_damage_everywhere ? whole : m_damage.intersected(whole);
    m_damage = {};
    m_damage_everywhere = false;

    auto began = s_frame_stats.on ? FrameStats::now_us() : 0;
    ScopeGuard counted = [&] {
        if (s_frame_stats.on && !damage.is_empty())
            s_frame_stats.add(began, FrameStats::now_us(), damage);
    };

    auto& picture = *m_page_picture;
    if (show_page_picture(*bitmap, format, shown, damage)) {
        picture.tab = &active_tab();
        picture.bitmap_id = frame->bitmap_id;
        return;
    }
    // The canvas has the page from here: all of it, the first time.
    if (picture.shown >= 0)
        stop_page_picture();
    if (m_damage_everywhere) {
        damage = whole;
        m_damage_everywhere = false;
    }

    auto* rp = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.canvas));
    if (!rp || damage.is_empty())
        return;
    graphics_Rect area { damage.left(), page_top + damage.top(), damage.right(), page_top + damage.bottom() };
    WritePixelArray(s.graphics, rp, bitmap->scanline_u8(0), static_cast<u32>(bitmap->pitch()), format, damage.left(), damage.top(), &area);
    s.draw_rule(rp);
    QueueGadgetRefresh(s.intuition, s.canvas);
}

// The front backing store shown in the window as it is, of which `damage` changed since the frame before: true when
// it is. False where it cannot be - no layers.library, a window not composed, a display in other pixels - which is
// found once, and the canvas has the page from then on.
bool BrowserWindow::show_page_picture(Gfx::Bitmap const& bitmap, u32 format, Gfx::IntSize shown, Gfx::IntRect damage)
{
    auto& s = *m_system;
    auto& picture = *m_page_picture;
    if (picture.refused || !s.layers)
        return false;
    auto* layer = reinterpret_cast<layers_Layer*>(s.window_attr(WA_Layer));
    if (!layer)
        return false;
    auto place = s.canvas_place();
    graphics_Rect area { place.x(), place.y() + page_top, place.x() + shown.width(), place.y() + page_top + shown.height() };

    auto next = picture.shown == 0 ? 1 : 0;
    auto& surface = picture.surfaces[next];
    surface = {};
    surface.pixels = const_cast<u8*>(bitmap.scanline_u8(0));
    surface.width = static_cast<u32>(bitmap.width());
    surface.height = static_cast<u32>(bitmap.height());
    surface.pitch = static_cast<u32>(bitmap.pitch());
    surface.size_bytes = bitmap.size_in_bytes();
    surface.format = format;

    // The same place: only what changed copied (layers 0.22).
    bool same_place = picture.shown >= 0 && area.min_x == picture.area.min_x && area.min_y == picture.area.min_y && area.max_x == picture.area.max_x && area.max_y == picture.area.max_y;
    if (same_place && s.layers_library->revision >= 22) {
        graphics_Rect changed { area.min_x + damage.left(), area.min_y + damage.top(), area.min_x + damage.right(), area.min_y + damage.bottom() };
        if (ChangeLayerPicture(s.layers, layer, &surface, damage.is_empty() ? nullptr : &changed)) {
            picture.shown = next;
            return true;
        }
    }
    if (ShowLayerPicture(s.layers, layer, &surface, &area)) {
        picture.shown = next;
        picture.area = area;
        return true;
    }
    dbgln("BrowserWindow: the page is copied into the window, which does not show it as it is (not composed, or another pixel format)");
    picture.refused = true;
    m_damage_everywhere = true;
    return false;
}

// The window shows the page from the canvas again: what it showed put in the canvas first, when `keep_in_canvas`,
// then left in the window's layer.
void BrowserWindow::stop_page_picture(bool keep_in_canvas)
{
    auto& s = *m_system;
    auto& picture = *m_page_picture;
    if (picture.shown < 0)
        return;
    auto const& surface = picture.surfaces[picture.shown];
    auto* rp = reinterpret_cast<RastPort*>(s.attr(CANVAS_RastPort, s.canvas));
    if (keep_in_canvas && rp) {
        graphics_Rect area { 0, page_top, picture.area.max_x - picture.area.min_x, page_top + picture.area.max_y - picture.area.min_y };
        WritePixelArray(s.graphics, rp, surface.pixels, surface.pitch, surface.format, 0, 0, &area);
    }
    if (auto* layer = reinterpret_cast<layers_Layer*>(s.window_attr(WA_Layer)))
        ShowLayerPicture(s.layers, layer, nullptr, nullptr);
    picture.shown = -1;
    picture.tab = nullptr;
    picture.bitmap_id = {};
    m_damage_everywhere = true;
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
            break;
        handle_input(word, code);
        if (!m_poll_timer->is_active())
            return;
    }
    poll_dialogs();

    // The loading tabs' spinners turn.
    bool any_loading = any_of(m_tabs, [](auto const& tab) { return tab->loading; });
    if (any_loading) {
        auto step = static_cast<int>((MonotonicTime::now_coarse().milliseconds() / spinner_step_interval.to_milliseconds()) % spinner_steps);
        if (step != m_spinner_step) {
            m_spinner_step = step;
            draw_tabs();
        }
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
    hub().async_view_enqueue_mouse_event(active_tab().view_id, m_next_input_id++, move(event));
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
        handle_gadget_up(word & WMHI_GADGETMASK, code);
        return;
    case WMHI_IDCMPUPDATE: {
        auto id = s.attr(WINDOWA_GadgetID, s.window_object);
        if (id == ID_CANVAS)
            handle_canvas_update();
        else if (id == ID_TABS)
            handle_strip_update();
        return;
    }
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
        m_window_active = true;
        hub().async_view_set_has_system_focus(active_tab().view_id, true);
        draw_tabs();
        return;
    case WMHI_INACTIVE:
        m_window_active = false;
        m_strip_hover = {};
        hub().async_view_set_has_system_focus(active_tab().view_id, false);
        draw_tabs();
        return;
    default:
        return;
    }
}

void BrowserWindow::handle_gadget_up(unsigned id, u32 code)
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
        if (active_tab().loading)
            hub().async_view_stop_loading(active_tab().view_id);
        else
            reload();
        return;
    case ID_ADDRESS:
        // A shortcut typed in it is the browser's.
        if ((code & ~0xFFu) == address_shortcut) {
            auto shifted = (code & address_shortcut_shifted) != 0;
            auto modifiers = static_cast<KeyModifier>(KeyModifier::Mod_Ctrl | (shifted ? KeyModifier::Mod_Shift : KeyModifier::Mod_None));
            handle_character(code & 0x7F, modifiers);
            return;
        }
        // Return goes; Escape has put back what was there, and Tab only moves on.
        if (string_ended_by_return(code))
            go_to_address();
        return;
    case ID_TABS:
        handle_strip_release();
        return;
    case ID_CANVAS: {
        // Let go: where the canvas last told.
        if (!m_canvas_pressed)
            return;
        m_canvas_pressed = false;
        auto button = m_last_pressed_mouse_button;
        m_pointer = s.page_point(point_of(s.attr(CANVAS_X, s.canvas), s.attr(CANVAS_Y, s.canvas)));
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

void BrowserWindow::go_to_address()
{
    auto& s = *m_system;
    auto const* typed = reinterpret_cast<char const*>(s.attr(STRINGA_TextVal, s.address));
    if (!typed || !*typed)
        return;
    if (auto url = WebView::sanitize_url(StringView { typed, __builtin_strlen(typed) }); url.has_value())
        load(*url);
}

// The canvas told where it is held: its first word is the press, the rest the drag.
void BrowserWindow::handle_canvas_update()
{
    auto& s = *m_system;
    auto position = s.page_point(point_of(s.attr(CANVAS_X, s.canvas), s.attr(CANVAS_Y, s.canvas)));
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

// The pointer moved with nothing held: over a tab, the tab shows it; over the page, a hover.
void BrowserWindow::handle_pointer_over(Gfx::IntPoint window_position)
{
    auto& s = *m_system;
    auto hover = m_strip_pressed ? m_strip_hover : strip_target_at(window_position - Gfx::IntPoint { s.strip_left, strip_top });
    if (hover != m_strip_hover) {
        m_strip_hover = hover;
        draw_tabs();
    }

    if (m_canvas_pressed)
        return;
    auto position = s.page_point(window_position - s.canvas_place());
    auto viewport = viewport_size();
    auto over_page = position.x() >= 0 && position.y() >= 0 && position.x() < viewport.width() && position.y() < viewport.height();
    if (over_page != m_pointer_over_page) {
        m_pointer_over_page = over_page;
        update_pointer();
    }
    if (!over_page)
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
    auto size = s.page_size();
    if (size.width() > 0 && size.height() > 0) {
        // Every tab's page is laid out for the window it would be shown in.
        for (auto& tab : m_tabs) {
            hub().async_view_set_viewport(tab->view_id, Web::DevicePixelSize { size.width(), size.height() }, 1.0);
            hub().async_view_set_window_size(tab->view_id, size);
        }
    }
    layout_tabs();
    // The last frame, until one of the new size comes: all of it, in a page of another size.
    m_damage_everywhere = true;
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
    auto view_id = active_tab().view_id;
    hub().async_view_enqueue_key_event(view_id, m_next_input_id++, key_event(Web::KeyEvent::Type::KeyDown));
    hub().async_view_enqueue_key_event(view_id, m_next_input_id++, key_event(Web::KeyEvent::Type::KeyUp));
}

void BrowserWindow::handle_character(u32 character, KeyModifier modifiers)
{
    auto is_shortcut = (modifiers & (KeyModifier::Mod_Ctrl | KeyModifier::Mod_Super)) != 0;

    // Ctrl-Tab and Ctrl-Shift-Tab turn the tabs.
    if (is_shortcut && character == 0x09) {
        cycle_tabs((modifiers & KeyModifier::Mod_Shift) ? -1 : 1);
        return;
    }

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
    if (is_shortcut) {
        switch (key) {
        case KeyCode::Key_Q:
            quit();
            return;
        case KeyCode::Key_W:
            close_tab(active_tab());
            return;
        case KeyCode::Key_T:
            open_tab(URL::URL::about("newtab"sv), true);
            ActivateGadget(m_system->intuition, m_system->address, m_system->window, nullptr);
            return;
        case KeyCode::Key_R:
            reload();
            return;
        case KeyCode::Key_L:
            ActivateGadget(m_system->intuition, m_system->address, m_system->window, nullptr);
            return;
        default:
            break;
        }
        // Ctrl-1 to Ctrl-8 the tab of that number, Ctrl-9 the last.
        if (character >= '1' && character <= '9') {
            auto index = character == '9' ? m_tabs.size() - 1 : min<size_t>(character - '1', m_tabs.size() - 1);
            activate_tab(*m_tabs[index]);
            return;
        }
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
        if (modifiers & KeyModifier::Mod_Ctrl) {
            cycle_tabs(-1);
            return;
        }
        key = KeyCode::Key_PageUp;
        break;
    case rawkey_page_down:
        if (modifiers & KeyModifier::Mod_Ctrl) {
            cycle_tabs(1);
            return;
        }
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
