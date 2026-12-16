/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Format.h>
#include <AK/Platform.h>
#include <AK/StringBuilder.h>
#include <AK/StringView.h>
#include <AK/Time.h>
#include <stdlib.h>

namespace Core {

// With LADYBIRD_FRAME_STATS set, how long a process spends in each of a few stages of putting a frame on the screen,
// told on the standard error every two seconds that any of them ran: how often each ran, the milliseconds it took
// all told and at worst. Built on PowerOS alone, where Ladybird is measured over a serial line; elsewhere it is
// nothing. One per process, used from one thread.
template<size_t stage_count>
class FrameStats {
public:
    FrameStats(StringView process, StringView const (&names)[stage_count])
        : m_process(process)
    {
        for (size_t i = 0; i < stage_count; ++i)
            m_stages[i].name = names[i];
#ifdef AK_OS_POWEROS
        m_on = getenv("LADYBIRD_FRAME_STATS") != nullptr;
#endif
    }

    bool on() const { return m_on; }

    // The time now, for a stage's start, or 0 when nothing is measured.
    i64 begin() const { return m_on ? MonotonicTime::now().nanoseconds() : 0; }

    // Stage `stage`, begun at `began`, ended now.
    void end(size_t stage, i64 began)
    {
        if (!m_on)
            return;
        add(stage, MonotonicTime::now().nanoseconds() - began);
    }

    // Stage `stage` ran, taking `spent` nanoseconds, and has just ended.
    void add(size_t stage, i64 spent)
    {
        if (!m_on)
            return;
        auto now = MonotonicTime::now().nanoseconds();
        if (m_since == 0)
            m_since = now - spent;
        auto& one = m_stages[stage];
        ++one.count;
        one.total += spent;
        one.worst = max(one.worst, spent);
        tell_if_due(now);
    }

    // Something that happens once a frame, counted.
    void count(size_t stage)
    {
        if (!m_on)
            return;
        auto now = MonotonicTime::now().nanoseconds();
        if (m_since == 0)
            m_since = now;
        ++m_stages[stage].count;
        tell_if_due(now);
    }

private:
    struct Stage {
        StringView name;
        u64 count { 0 };
        i64 total { 0 };
        i64 worst { 0 };
    };

    void tell_if_due(i64 now)
    {
        auto elapsed = now - m_since;
        if (elapsed < 2'000'000'000)
            return;
        StringBuilder builder;
        builder.appendff("Ladybird {}: in {} ms", m_process, elapsed / 1'000'000);
        for (auto& one : m_stages) {
            if (one.total == 0)
                builder.appendff("; {} {}", one.count, one.name);
            else
                builder.appendff("; {} {} {}.{} ms (worst {}.{})", one.count, one.name, one.total / 1'000'000, one.total / 100'000 % 10, one.worst / 1'000'000, one.worst / 100'000 % 10);
            one = { .name = one.name };
        }
        warnln("{}", builder.string_view());
        m_since = 0;
    }

    StringView m_process;
    Stage m_stages[stage_count];
    i64 m_since { 0 };
    bool m_on { false };
};

}
