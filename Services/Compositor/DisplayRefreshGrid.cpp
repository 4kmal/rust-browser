/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Math.h>
#include <AK/QuickSort.h>
#include <AK/StdLibExtras.h>
#include <AK/Vector.h>
#include <Compositor/DisplayRefreshGrid.h>

namespace Compositor {

// NB: A blank that was heard later than this was heard by a thread that was kept from running. It says little of when
//     the display refreshes, and is left out of the line.
static bool is_off_the_line(double off_by_ns, double interval_ns)
{
    return AK::fabs(off_by_ns) > interval_ns / 8;
}

void DisplayRefreshGrid::set_nominal_interval(AK::Duration interval)
{
    auto interval_ns = interval.to_nanoseconds();
    if (interval_ns == m_nominal_interval_ns)
        return;
    m_nominal_interval_ns = interval_ns;
    forget();
}

void DisplayRefreshGrid::forget()
{
    m_blank_count = 0;
    m_next_blank = 0;
    m_last_blank = {};
    m_blanks_off_the_line = 0;
    m_line = {};
}

void DisplayRefreshGrid::begin_with(i64 time_ns)
{
    forget();
    keep({ .number = 0, .time_ns = time_ns });
}

void DisplayRefreshGrid::keep(Blank blank)
{
    m_blanks[m_next_blank] = blank;
    m_next_blank = (m_next_blank + 1) % blanks_kept;
    m_blank_count = min(m_blank_count + 1, blanks_kept);
    m_last_blank = blank;
}

void DisplayRefreshGrid::blank_was_heard_at(MonotonicTime time)
{
    if (m_nominal_interval_ns <= 0)
        return;
    auto time_ns = time.nanoseconds();
    if (!m_last_blank.has_value()) {
        begin_with(time_ns);
        return;
    }
    // NB: After a pause, the blanks between can no longer be counted to the one.
    auto since_last_ns = time_ns - m_last_blank->time_ns;
    if (since_last_ns < 0 || since_last_ns > longest_time_since_a_blank_ns) {
        begin_with(time_ns);
        return;
    }

    if (!m_line.has_value()) {
        auto blanks_since = static_cast<i64>(AK::round(static_cast<double>(since_last_ns) / static_cast<double>(m_nominal_interval_ns)));
        // A wait that ended at once, with no blank between.
        if (blanks_since <= 0)
            return;
        keep({ .number = m_last_blank->number + blanks_since, .time_ns = time_ns });
        draw_the_line();
        return;
    }

    auto since_line_ns = static_cast<double>(time_ns - m_line->time_ns);
    auto blanks_since_line = AK::round(since_line_ns / m_line->interval_ns);
    auto number = m_line->number + static_cast<i64>(blanks_since_line);
    if (number <= m_last_blank->number)
        return;
    auto off_by_ns = since_line_ns - blanks_since_line * m_line->interval_ns;
    if (is_off_the_line(off_by_ns, m_line->interval_ns)) {
        if (++m_blanks_off_the_line >= blanks_off_the_line_that_begin_anew)
            begin_with(time_ns);
        return;
    }
    m_blanks_off_the_line = 0;
    keep({ .number = number, .time_ns = time_ns });
    draw_the_line();
}

void DisplayRefreshGrid::draw_the_line()
{
    if (m_blank_count < blanks_needed)
        return;
    auto line = line_through_blanks({});
    if (!line.has_value())
        return;
    // NB: The first blanks are all kept, the late ones too, since there is no line yet to tell them by. A line through
    //     all of them tells them well enough to draw it again without them.
    if (auto line_without_late_blanks = line_through_blanks(line); line_without_late_blanks.has_value())
        line = line_without_late_blanks;

    // NB: The mode of a display says its refresh rate to within a part in a thousand. A line that is not near it went
    //     through blanks that were counted wrong, or the display is in another mode than the one that was told.
    auto nominal_interval_ns = static_cast<double>(m_nominal_interval_ns);
    if (AK::fabs(line->interval_ns - nominal_interval_ns) > nominal_interval_ns / 50) {
        forget();
        return;
    }
    m_line = line;
}

Optional<DisplayRefreshGrid::Line> DisplayRefreshGrid::line_through_blanks(Optional<Line> const& leaving_out_those_off) const
{
    // Least squares, with the numbers and the times counted from the last blank, so that the sums stay small.
    auto last = *m_last_blank;
    double count = 0;
    double sum_n = 0;
    double sum_t = 0;
    double sum_nn = 0;
    double sum_nt = 0;
    for (size_t i = 0; i < m_blank_count; ++i) {
        auto const& blank = m_blanks[i];
        auto n = static_cast<double>(blank.number - last.number);
        auto t = static_cast<double>(blank.time_ns - last.time_ns);
        if (leaving_out_those_off.has_value()) {
            auto off_by_ns = t - leaving_out_those_off->time_from_ns(last.time_ns, blank.number);
            if (is_off_the_line(off_by_ns, leaving_out_those_off->interval_ns))
                continue;
        }
        count += 1;
        sum_n += n;
        sum_t += t;
        sum_nn += n * n;
        sum_nt += n * t;
    }
    if (count < static_cast<double>(blanks_needed / 2))
        return {};
    auto spread = count * sum_nn - sum_n * sum_n;
    if (spread <= 0)
        return {};
    auto interval_ns = (count * sum_nt - sum_n * sum_t) / spread;
    auto time_of_last_ns = (sum_t - interval_ns * sum_n) / count;
    return Line {
        .number = last.number,
        .time_ns = last.time_ns + static_cast<i64>(AK::round(time_of_last_ns)),
        .interval_ns = interval_ns,
    };
}

Optional<DisplayRefreshTimes> DisplayRefreshGrid::times_at(MonotonicTime now) const
{
    if (!m_line.has_value() || !m_last_blank.has_value())
        return {};
    // NB: `now` may be from before the last blank was heard: another thread hears them.
    if (now.nanoseconds() - m_last_blank->time_ns > longest_time_since_a_blank_ns)
        return {};
    return DisplayRefreshTimes {
        .refresh_time = MonotonicTime {} + AK::Duration::from_nanoseconds(m_line->time_ns),
        .interval = AK::Duration::from_nanoseconds(static_cast<i64>(AK::round(m_line->interval_ns))),
    };
}

void FrameLeads::a_frame_began_before_its_refresh_by(AK::Duration lead, MonotonicTime now)
{
    m_leads_ns[m_next_lead] = lead.to_nanoseconds();
    m_next_lead = (m_next_lead + 1) % leads_kept;
    m_lead_count = min(m_lead_count + 1, leads_kept);
    m_last_frame_heard_of_at = now;
}

Optional<UsualFrameLeads> FrameLeads::usual_at(MonotonicTime now) const
{
    if (m_lead_count < leads_needed || !m_last_frame_heard_of_at.has_value())
        return {};
    if ((now - *m_last_frame_heard_of_at).to_nanoseconds() > longest_time_since_a_frame_ns)
        return {};
    Vector<i64, leads_kept> leads_ns;
    leads_ns.append(m_leads_ns.data(), m_lead_count);
    quick_sort(leads_ns);
    auto left_out = m_lead_count / part_of_the_leads_left_out_at_either_end;
    return UsualFrameLeads {
        .shortest = AK::Duration::from_nanoseconds(leads_ns[left_out]),
        .longest = AK::Duration::from_nanoseconds(leads_ns[m_lead_count - 1 - left_out]),
    };
}

void FrameLeads::forget()
{
    m_lead_count = 0;
    m_next_lead = 0;
    m_last_frame_heard_of_at = {};
}

}
