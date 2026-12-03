/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <UI/PowerOS/Dialog.h>

// Last: the system's names are macros, which nothing of Ladybird's above may meet.
#include <UI/PowerOS/System.h>

namespace Ladybird {

// The gadgets' IDs.
enum : unsigned {
    ID_OK = 1,
    ID_CANCEL,
    ID_FIELD,
};

// How wide the message is, wrapped at its spaces.
static constexpr int message_width = 420;

// The characters the window hears typed, with no gadget active.
static constexpr u32 key_return = 0x0D;
static constexpr u32 key_line_feed = 0x0A;
static constexpr u32 key_escape = 0x1B;

struct Dialog::System {
    AK_ALLOC_WITH_KMALLOC;

    Library* intuition_library { nullptr };
    Library* string_library { nullptr };
    Library* text_library { nullptr };
    IntuitionBase* intuition { nullptr };

    Object* window_object { nullptr };
    Window* window { nullptr };
    Object* field { nullptr };

    // What intuition keeps pointers to.
    ByteString title;
    ByteString message;
    char text[4096] {};

    void close()
    {
        if (window_object)
            DisposeObject(intuition, window_object);
        window_object = nullptr;
        window = nullptr;
        field = nullptr;
    }

    ~System()
    {
        close();
        for (auto* library : { text_library, string_library, intuition_library }) {
            if (library)
                CloseLibrary(SysBase, library);
        }
    }
};

static void copy_text(char* into, size_t room, StringView text)
{
    auto length = min(text.length(), room - 1);
    __builtin_memcpy(into, text.characters_without_null_termination(), length);
    into[length] = 0;
}

ErrorOr<NonnullOwnPtr<Dialog>> Dialog::create(Kind kind, StringView title, StringView message, StringView default_text, OnAnswer on_answer)
{
    auto system = make<System>();
    auto& s = *system;
    s.intuition_library = OpenLibrary(SysBase, INTUITIONNAME, 0);
    s.string_library = OpenLibrary(SysBase, STRING_LIBRARY, 0);
    s.text_library = OpenLibrary(SysBase, gadgets_TEXT_LIBRARY, 0);
    if (!s.intuition_library || !s.string_library || !s.text_library)
        return Error::from_string_literal("A dialog wants intuition.library, string.gadget and text.gadget");
    s.intuition = reinterpret_cast<IntuitionBase*>(s.intuition_library);
    auto* ib = s.intuition;

    s.title = title;
    // As markup, so that the page's line breaks are kept while the lines wrap at the window's width: < is written <<,
    // a line break <br>. An empty message is still a line, so that the window keeps its shape.
    StringBuilder marked;
    for (auto c : message) {
        if (c == '<')
            marked.append("<<"sv);
        else if (c == '\n')
            marked.append("<br>"sv);
        else if (c != '\r')
            marked.append(c);
    }
    s.message = marked.is_empty() ? ByteString(" "sv) : marked.to_byte_string();
    copy_text(s.text, sizeof(s.text), default_text);

    TagItem message_tags[] = {
        tag(TEXT_Text, s.message.characters()),
        tag(TEXT_Markup, 1),
        tag(TEXT_Wrap, 1),
        tag(GA_Width, message_width),
        tag_end(),
    };
    auto* text = NewObjectTagList(ib, nullptr, TEXT_CLASS, message_tags);

    if (kind == Kind::Prompt) {
        TagItem field_tags[] = {
            tag(GA_ID, ID_FIELD),
            tag(GA_RelVerify, 1),
            tag(STRINGA_MaxChars, sizeof(s.text) - 1),
            tag(STRINGA_TextVal, s.text),
            tag_end(),
        };
        s.field = NewObjectTagList(ib, nullptr, STRING_CLASS, field_tags);
    }

    auto button = [&](char const* label, unsigned id) {
        TagItem tags[] = { tag(GA_Text, label), tag(GA_ID, id), tag(GA_RelVerify, 1), tag_end() };
        return NewObjectTagList(ib, nullptr, FRBUTTONCLASS, tags);
    };
    auto* ok = button("   OK   ", ID_OK);
    auto* cancel = kind == Kind::Alert ? nullptr : button(" Cancel ", ID_CANCEL);

    // The buttons at the right, OK first, as the system's requesters have them.
    TagItem row_tags[] = {
        tag(LAYOUTA_Orientation, LORIENT_HORIZ),
        tag(LAYOUTA_Spacing, 6),
        tag(LAYOUTA_AddSpace, 0),
        tag(LAYOUTA_AddChild, ok),
        tag(CHILDA_WeightWidth, 0),
        tag(cancel ? LAYOUTA_AddChild : TAG_IGNORE, cancel),
        tag(CHILDA_WeightWidth, 0),
        tag_end(),
    };
    auto* row = NewObjectTagList(ib, nullptr, LAYOUTGCLASS, row_tags);

    TagItem layout_tags[] = {
        tag(LAYOUTA_Orientation, LORIENT_VERT),
        tag(LAYOUTA_Margin, 10),
        tag(LAYOUTA_Spacing, 10),
        tag(LAYOUTA_AddChild, text),
        tag(CHILDA_WeightHeight, 0),
        tag(s.field ? LAYOUTA_AddChild : TAG_IGNORE, s.field),
        tag(CHILDA_WeightHeight, 0),
        tag(LAYOUTA_AddChild, row),
        tag(CHILDA_WeightHeight, 0),
        tag_end(),
    };
    auto* layout = NewObjectTagList(ib, nullptr, LAYOUTGCLASS, layout_tags);
    if (!text || !ok || (kind != Kind::Alert && !cancel) || (kind == Kind::Prompt && !s.field) || !row || !layout)
        return Error::from_string_literal("The dialog's gadgets could not be made");

    TagItem window_tags[] = {
        tag(WA_Title, s.title.characters()),
        tag(WA_DragBar, 1),
        tag(WA_DepthGadget, 1),
        tag(WA_CloseGadget, 1),
        tag(WA_HideGadget, 0),
        tag(WA_Activate, 1),
        tag(WA_IDCMP, IDCMP_VANILLAKEY | IDCMP_GADGETUP),
        tag(WINDOWA_Layout, layout),
        tag_end(),
    };
    s.window_object = NewObjectTagList(ib, nullptr, WINDOWCLASS, window_tags);
    if (!s.window_object) {
        DisposeObject(ib, layout);
        return Error::from_string_literal("The dialog's window could not be made");
    }
    WmOpen open { WM_OPEN };
    s.window = reinterpret_cast<Window*>(intuition_SendMessage(ib, s.window_object, reinterpret_cast<Msg*>(&open)));
    if (!s.window)
        return Error::from_string_literal("No dialog could be opened on the screen");
    // The keys go to the field at once: what prompt() asks for is typed.
    if (s.field)
        ActivateGadget(ib, s.field, s.window, nullptr);

    return adopt_own(*new Dialog(kind, move(system), move(on_answer)));
}

Dialog::Dialog(Kind kind, NonnullOwnPtr<System> system, OnAnswer on_answer)
    : m_kind(kind)
    , m_system(move(system))
    , m_on_answer(move(on_answer))
{
}

Dialog::~Dialog()
{
    // Gone unanswered - its page went with it: there is nobody left to tell.
}

bool Dialog::poll()
{
    auto& s = *m_system;
    if (m_answered || !s.window_object)
        return false;
    u32 code = 0;
    WmHandleInput handle { WM_HANDLEINPUT, &code };
    for (int i = 0; i < 64 && !m_answered; ++i) {
        auto word = intuition_SendMessage(s.intuition, s.window_object, reinterpret_cast<Msg*>(&handle));
        if (word == WMHI_LASTMSG)
            break;
        switch (word & WMHI_CLASSMASK) {
        case WMHI_CLOSEWINDOW:
            answer(false);
            break;
        case WMHI_GADGETUP:
            switch (word & WMHI_GADGETMASK) {
            case ID_OK:
                answer(true);
                break;
            case ID_CANCEL:
                answer(false);
                break;
            case ID_FIELD:
                // Return answers; Escape gives up. Tab only moves on.
                if (string_ended_by_return(code))
                    answer(true);
                else if (string_ended_by_escape(code))
                    answer(false);
                break;
            default:
                break;
            }
            break;
        case WMHI_VANILLAKEY: {
            auto key = static_cast<u32>(word & WMHI_KEYMASK);
            if (key == key_return || key == key_line_feed)
                answer(true);
            else if (key == key_escape)
                answer(m_kind == Kind::Alert);
            break;
        }
        default:
            break;
        }
    }
    return !m_answered;
}

void Dialog::accept()
{
    if (!m_answered)
        answer(true);
}

void Dialog::dismiss()
{
    if (!m_answered)
        answer(false);
}

void Dialog::set_text(StringView text)
{
    auto& s = *m_system;
    if (!s.field)
        return;
    copy_text(s.text, sizeof(s.text), text);
    TagItem tags[] = { tag(STRINGA_TextVal, s.text), tag_end() };
    SetGadgetAttrsTagList(s.intuition, s.field, s.window, tags);
}

void Dialog::answer(bool accepted)
{
    auto& s = *m_system;
    m_answered = true;
    Optional<ByteString> text;
    if (m_kind == Kind::Prompt && accepted) {
        uintptr_t value = 0;
        GetAttr(s.intuition, STRINGA_TextVal, s.field, &value);
        auto const* typed = reinterpret_cast<char const*>(value);
        text = ByteString(typed ? StringView { typed, __builtin_strlen(typed) } : ""sv);
    }
    // The window goes before the page hears: what it does next may be another dialog.
    s.close();
    if (auto on_answer = move(m_on_answer))
        on_answer(accepted, move(text));
}

}
