// SPDX-License-Identifier: GPL-3.0-or-later
//
// Which tiles to ask for, and when a failed one may be asked for again.
//
// Apart from TileSource so that it can be tested without a bus or a wait: the
// time is an argument here, and TileSource passes the real one.
#ifndef MAP_TILE_REQUESTS_H
#define MAP_TILE_REQUESTS_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "map_render/projection.h"
#include "map_render/tile_cache.h"

namespace map_widget
{

using TimePoint = std::chrono::steady_clock::time_point;
using TileIdSet = std::unordered_set<map_render::TileId, map_render::TileIdHash>;

// How many tiles one request may name.
//
// A viewport plus its prefetch ring is a few dozen, so this is normally the
// whole screen in one query. The cap is not about the wire -- it is about a
// fast pan queuing more than anybody will look at: whatever does not fit is
// asked for on the next drain, at most a frame away, and because the request
// list is ordered centre-outward what gets left behind is what is furthest
// from where the driver is looking.
inline constexpr std::size_t kMaxTilesPerRequest = 64;

// A failed tile is not cached -- there is nothing to draw -- so without this it
// is re-requested on the very next paint, forever. Against a server that is
// down, that is a permanent queue of queries at fix rate, each waiting out the
// full timeout.
//
// Absence of a tile is NOT a failure: that answer is cached as an empty tile
// and never lands here. This is only for a reply that errored or never came,
// which is the case that can recover -- so it backs off rather than giving up.
class TileBackoff
{
  public:
    // Each failure in a row doubles the wait.
    void failed(const map_render::TileId& id, TimePoint now);
    void arrived(const map_render::TileId& id) { mEntries.erase(id); }

    // Failed, and not yet due for another go.
    bool waiting(const map_render::TileId& id, TimePoint now) const;

    // The earliest retry that nothing else will wake us for. `askedAt` is when
    // planRequest() last ran, not the time now: a retry that came due since
    // then has been seen by nobody, and may already be past.
    std::optional<TimePoint> nextRetryAt(TimePoint askedAt, const TileIdSet& inFlight) const;

    std::size_t size() const { return mEntries.size(); }

  private:
    struct Entry
    {
        // Consecutive failures, for the doubling.
        unsigned attempts { 0 };
        TimePoint retryAt;
    };
    std::unordered_map<map_render::TileId, Entry, map_render::TileIdHash> mEntries;
};

struct RequestPlan
{
    std::vector<map_render::TileId> ask;
    // Tiles the cap alone kept out of `ask`.
    std::size_t deferred { 0 };
};

// What to ask for out of `wanted`, in its order. The tiles in `ask` have been
// added to `inFlight`.
RequestPlan planRequest(const std::vector<map_render::TileId>& wanted,
                        const map_render::TileCache& cache, const TileBackoff& backoff,
                        TileIdSet& inFlight, TimePoint now);

} // namespace map_widget

#endif // MAP_TILE_REQUESTS_H
