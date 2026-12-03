/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/StringView.h>

namespace Ladybird {

// A page's alert(), confirm() or prompt(): a requester of the system's gadgets - the message, the field prompt()
// answers in, and the buttons - in a window of its own. The browser goes on while it is up: the window is looked at
// as the browser's is (poll()), and the answer is handed to its callback once, when OK or Cancel is pressed, Return or
// Escape typed, the window closed, or the page's driver accepts or dismisses it.
class Dialog {
    AK_MAKE_NONCOPYABLE(Dialog);
    AK_MAKE_NONMOVABLE(Dialog);

public:
    AK_ALLOC_WITH_KMALLOC;

    enum class Kind {
        Alert,
        Confirm,
        Prompt,
    };

    // Accepted: OK rather than Cancel. The text is prompt()'s, when it was accepted.
    using OnAnswer = Function<void(bool accepted, Optional<ByteString> text)>;

    static ErrorOr<NonnullOwnPtr<Dialog>> create(Kind, StringView title, StringView message, StringView default_text, OnAnswer);
    ~Dialog();

    // What happened to the window since it was last looked at. False once the dialog has been answered: it can go.
    bool poll();

    void accept();
    void dismiss();
    void set_text(StringView);

    // The system's objects, as <poweros/sys.h> names them; opaque here so that only Dialog.cpp sees its names.
    struct System;

private:
    Dialog(Kind, NonnullOwnPtr<System>, OnAnswer);

    void answer(bool accepted);

    Kind m_kind;
    NonnullOwnPtr<System> m_system;
    OnAnswer m_on_answer;
    bool m_answered { false };
};

}
