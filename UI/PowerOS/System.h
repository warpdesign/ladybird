/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// The system's interface (<poweros/sys.h>), for the PowerOS UI's sources: the last thing each of them includes, since
// the system's names are macros, which nothing of Ladybird's may meet.
#include <AK/StdLibExtras.h>
#include <AK/Types.h>
#include <poweros/sys.h>

namespace Ladybird {

using namespace poweros;

// A tag and its data: a number, or a pointer as a number.
template<typename T>
static inline TagItem tag(u32 tag, T data)
{
    if constexpr (IsPointer<T>)
        return { tag, reinterpret_cast<uintptr_t>(data) };
    else
        return { tag, static_cast<uintptr_t>(data) };
}

static inline TagItem tag_end()
{
    return { TAG_DONE, 0 };
}

// How a string gadget was left, from the code its IDCMP_GADGETUP carries: the key that ended it, as the raw key it
// was (sdk/devices/keyboard.zig) or as the character a key typed.
static inline bool string_ended_by_return(u32 code)
{
    return code == 0x0D || code == 0x0A || code == 0x43 || code == 0x44;
}

static inline bool string_ended_by_escape(u32 code)
{
    return code == 0x1B || code == 0x45;
}

}
