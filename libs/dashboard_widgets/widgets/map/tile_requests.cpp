// SPDX-License-Identifier: GPL-3.0-or-later
#include "map/tile_requests.h"

#include <algorithm>

namespace map_widget
{
namespace
{

// How long to wait before asking again for a tile whose request FAILED, and
// the ceiling the doubling stops at. The first wait is deliberately short: the
// common failure is map_server not being up yet when the dashboard starts, and
// a driver should not wait 30 s for the map once it does come up.
constexpr std::chrono::milliseconds kFirstRetry { 500 };
constexpr std::chrono::milliseconds kMaxRetry { 30000 };

std::chrono::milliseconds retryDelay(unsigned attempts)
{
    std::chrono::milliseconds delay = kFirstRetry;
    for (unsigned i = 1; i < attempts && delay < kMaxRetry; ++i)
    {
        delay *= 2;
    }
    return std::min(delay, kMaxRetry);
}

} // namespace

void TileBackoff::failed(const map_render::TileId& id, TimePoint now)
{
    Entry& entry = mEntries[id];
    ++entry.attempts;
    entry.retryAt = now + retryDelay(entry.attempts);
}

bool TileBackoff::waiting(const map_render::TileId& id, TimePoint now) const
{
    // Once due, the entry stays until the retry succeeds, so a second failure
    // doubles the wait rather than restarting it.
    const auto entry = mEntries.find(id);
    return entry != mEntries.end() && now < entry->second.retryAt;
}

std::optional<TimePoint> TileBackoff::nextRetryAt(TimePoint askedAt, const TileIdSet& inFlight) const
{
    std::optional<TimePoint> due;
    for (const auto& [id, entry] : mEntries)
    {
        // Already asked again: its reply (or timeout) is the wake-up.
        if (inFlight.contains(id))
        {
            continue;
        }
        // Due when the last paint asked, and not asked for: the tile has left the viewport.
        // If it scrolls back in, that paint's request() retries it on the
        // spot; a timer for it here would fire, paint, skip it and spin.
        if (entry.retryAt <= askedAt)
        {
            continue;
        }
        due = due ? std::min(*due, entry.retryAt) : entry.retryAt;
    }
    return due;
}

RequestPlan planRequest(const std::vector<map_render::TileId>& wanted,
                        const map_render::TileCache& cache, const TileBackoff& backoff,
                        TileIdSet& inFlight, TimePoint now)
{
    RequestPlan plan;
    plan.ask.reserve(std::min(wanted.size(), kMaxTilesPerRequest));

    for (const map_render::TileId& id : wanted)
    {
        if (cache.contains(id) || backoff.waiting(id, now))
        {
            continue;
        }
        if (plan.ask.size() >= kMaxTilesPerRequest)
        {
            // Not dropped -- deferred. The rest is asked for on the next
            // paint, at most a frame away, and because the list is ordered
            // centre-outward what waits is what is furthest from where the
            // driver is looking. Counted so that a cap which is biting
            // every single frame is visible rather than inferred from a
            // map that fills in slowly -- which is why the count keeps
            // applying the filters above and this one below: a tile that
            // is cached or already in flight was never going to be asked,
            // and charging it to the cap made the number read as a
            // viewport permanently too big when it was not.
            if (!inFlight.contains(id))
            {
                ++plan.deferred;
            }
            continue;
        }
        if (inFlight.insert(id).second)
        {
            plan.ask.push_back(id);
        }
    }
    return plan;
}

} // namespace map_widget
