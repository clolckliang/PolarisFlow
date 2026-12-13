#pragma once
#include <dshow.h>

namespace pfvr {
// Presentation timeline: the graph start (Run.tStart), the segment's media
// start (NewSegment.start) and its rate. A sample's due time depends only on
// these values, never on when the first sample happened to arrive.
struct Presentation {
    REFERENCE_TIME start = 0;   // clock time that corresponds to the segment start
    REFERENCE_TIME segment = 0; // media time of the segment start
    double rate = 1.0;
    bool known = false;

    bool valid() const { return known && rate > 0.0; }

    // Sample times are stream time: zero corresponds to the segment start, so
    // the segment offset must NOT be subtracted here. NewSegment.start only
    // tells us which media position that zero refers to.
    REFERENCE_TIME due(REFERENCE_TIME media) const {
        if (!valid())
            return 0;
        return start + REFERENCE_TIME(double(media) / rate);
    }

    // Positive = submitted after its due time; only meaningful in one clock domain.
    REFERENCE_TIME lateBy(REFERENCE_TIME now, REFERENCE_TIME media) const {
        return now - due(media);
    }
};
} // namespace pfvr
