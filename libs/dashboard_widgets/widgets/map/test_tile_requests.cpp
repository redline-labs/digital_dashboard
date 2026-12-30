// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the map asks for, and when it asks again after a failure. Every time
// here is made up: nothing waits, so nothing depends on the machine.

#include "map/tile_requests.h"

#include <spdlog/spdlog.h>

#include <memory>
#include <string>
#include <vector>

namespace
{

using map_render::TileId;
using map_widget::planRequest;
using map_widget::TileBackoff;
using map_widget::TileIdSet;
using std::chrono::milliseconds;

int failures = 0;

void check(bool condition, const std::string& what)
{
    if (!condition)
    {
        SPDLOG_ERROR("FAIL: {}", what);
        ++failures;
    }
}

constexpr map_widget::TimePoint kStart { std::chrono::hours(1) };

std::vector<TileId> row(unsigned count)
{
    std::vector<TileId> out;
    for (unsigned x = 0; x < count; ++x)
    {
        out.push_back(TileId { 14, x, 0 });
    }
    return out;
}

void test_a_failed_tile_waits_and_is_then_asked_for_again()
{
    const map_render::TileCache cache;
    const auto wanted = row(3);
    TileBackoff backoff;
    TileIdSet in_flight;

    check(planRequest(wanted, cache, backoff, in_flight, kStart).ask == wanted,
          "everything missing is asked for, in order");
    check(planRequest(wanted, cache, backoff, in_flight, kStart).ask.empty(),
          "and not again while it is in flight");

    in_flight.clear();
    for (const TileId& id : wanted)
    {
        backoff.failed(id, kStart);
    }
    check(planRequest(wanted, cache, backoff, in_flight, kStart + milliseconds(499)).ask.empty(),
          "nothing is asked for while the backoff holds");
    check(planRequest(wanted, cache, backoff, in_flight, kStart + milliseconds(500)).ask == wanted,
          "and all of it once the backoff expires");
}

void test_the_wait_doubles_up_to_a_ceiling_and_an_arrival_resets_it()
{
    const TileId id { 14, 1, 1 };
    TileBackoff backoff;
    for (const int wait : { 500, 1000, 2000, 4000, 8000, 16000, 30000, 30000 })
    {
        backoff.failed(id, kStart);
        check(backoff.waiting(id, kStart + milliseconds(wait - 1)) &&
                  !backoff.waiting(id, kStart + milliseconds(wait)),
              "the wait is " + std::to_string(wait) + " ms");
    }

    backoff.arrived(id);
    check(backoff.size() == 0 && !backoff.waiting(id, kStart), "an arrival clears it");
    backoff.failed(id, kStart);
    check(!backoff.waiting(id, kStart + milliseconds(500)), "and the next failure starts over");
}

void test_deferred_counts_only_tiles_that_would_have_been_asked()
{
    // The deferred count is how a viewport too big for one request shows up in
    // status(). Charging the cap with tiles that were skipped anyway made it
    // read as permanently too big when the map was filling in normally.
    map_render::TileCache cache;
    const auto wanted = row(200);
    TileBackoff backoff;
    TileIdSet in_flight;

    const auto first = planRequest(wanted, cache, backoff, in_flight, kStart);
    check(first.ask.size() == 64 && first.deferred == 136, "the first round fills one request");

    const auto second = planRequest(wanted, cache, backoff, in_flight, kStart);
    check(second.ask.size() == 64 && second.deferred == 72, "tiles in flight are not charged");

    // The same with the skipped ones behind the cap, where the count is made.
    in_flight.clear();
    for (std::size_t i = 100; i < 110; ++i)
    {
        backoff.failed(wanted[i], kStart);
        in_flight.insert(wanted[i + 20]);
        cache.insert(wanted[i + 40],
                     map_render::CachedTile { std::make_shared<const map_render::LabelSet>(),
                                              std::make_shared<const map_render::TileGeometry>() });
    }
    const auto third = planRequest(wanted, cache, backoff, in_flight, kStart);
    check(third.ask.size() == 64 && third.deferred == 106,
          "nor are tiles backing off, in flight or cached, got " + std::to_string(third.deferred));
}

void test_the_wake_up_is_the_earliest_retry_still_ahead()
{
    const TileId early { 14, 1, 0 };
    const TileId late { 14, 2, 0 };
    TileBackoff backoff;
    check(!backoff.nextRetryAt(kStart, {}).has_value(), "nothing failed, nothing to wake for");

    backoff.failed(early, kStart);
    backoff.failed(late, kStart + milliseconds(100));
    check(backoff.nextRetryAt(kStart, {}) == kStart + milliseconds(500), "the earliest first");
    check(backoff.nextRetryAt(kStart, { early }) == kStart + milliseconds(600),
          "but not one already asked again: its reply is the wake-up");
    check(backoff.nextRetryAt(kStart + milliseconds(500), {}) == kStart + milliseconds(600),
          "nor one that is due and was not asked for: it has left the viewport");
    check(!backoff.nextRetryAt(kStart + milliseconds(600), {}).has_value(), "and then none");
}

} // namespace

int main()
{
    spdlog::set_pattern("[%^%l%$] %v");

    test_a_failed_tile_waits_and_is_then_asked_for_again();
    test_the_wait_doubles_up_to_a_ceiling_and_an_arrival_resets_it();
    test_deferred_counts_only_tiles_that_would_have_been_asked();
    test_the_wake_up_is_the_earliest_retry_still_ahead();

    if (failures != 0)
    {
        SPDLOG_ERROR("{} check(s) failed", failures);
        return 1;
    }
    SPDLOG_INFO("all tile request checks passed");
    return 0;
}
