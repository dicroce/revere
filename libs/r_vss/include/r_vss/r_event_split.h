#ifndef __r_vss_r_event_split_h
#define __r_vss_r_event_split_h

#include "r_utils/r_macro.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace r_vss
{

// One detection of a motion event, as the split sees it.
struct r_split_detection
{
    int64_t ts {0};
    std::string class_name;
};

// One event made from a motion event: its bounds, and which of the motion event's detections are its own (indexes
// into the detections given, in their order).
struct r_event_part
{
    int64_t start_ms {0};
    int64_t end_ms {0};
    std::vector<size_t> detections;
};

// Sightings of something reported (a person, a vehicle or an animal) this close together are one appearance. The
// detection pass looks every few seconds, and every 12 s once something is found (fewer looks still on a long
// event), so a gap this long is what one subject still in view can leave between two sightings.
static constexpr int64_t EVENT_JOIN_GAP_MS = 30000;

// How much of the motion before an event's first sighting, and after its last, the event keeps when it is trimmed:
// what set the camera off, and the subject leaving.
static constexpr int64_t EVENT_ROLL_MS = 5000;

// The events a motion event is written as. A motion event lasts as long as there is motion, so one can hold things
// that happened minutes apart: a person passing, then an animal arriving well after. Each appearance becomes its own
// event:
//  - The sightings of reported classes (person, vehicle, animal), in time order, are cut wherever two follow each
//    other more than join_gap_ms apart. Sightings closer than that are one event, whatever their kinds: a person
//    walking a dog stays one event, with both.
//  - An event's bounds follow its sightings: where the motion before the first sighting, or after the last, lasts
//    longer than join_gap_ms, the event starts roll_ms before that sighting, or ends roll_ms after it. A shorter
//    stretch is kept as it was. Between two events, each takes roll_ms of the gap.
//  - Detections of other classes (a chair, a bowl) go with the event whose bounds hold them, or the nearest one.
//  - A motion event with no sightings of a reported class is one event, as it was: its bounds and all its detections.
// Bounds never reach outside the motion event's own. Events are in time order.
R_API std::vector<r_event_part> split_event(int64_t start_ms,
                                            int64_t end_ms,
                                            const std::vector<r_split_detection>& detections,
                                            int64_t join_gap_ms = EVENT_JOIN_GAP_MS,
                                            int64_t roll_ms = EVENT_ROLL_MS);

// The chain a record belongs to: motion that went on past the engine's longest event is written as pieces back to
// back, and readers join the records of one chain (the same start) into one run.
struct r_event_chain
{
    int64_t start_ms {0};
    int index {0};
};

// The chain of each event a piece of motion was split into (split_event), from the piece's own chain. The first event
// carries the piece's chain on, if it starts where the piece does (what was seen at the piece's start, carried over
// from the piece before). Every other event starts a chain of its own (its start, index 0): it is something else, and
// joined to the piece's chain it would be shown as one run with it again. *carried_on says whether the last event
// runs to the piece's end: then, if the motion goes on in a next piece, that piece continues the last event's chain.
R_API std::vector<r_event_chain> chain_parts(const r_event_chain& piece,
                                             int64_t piece_start_ms,
                                             int64_t piece_end_ms,
                                             const std::vector<r_event_part>& parts,
                                             bool* carried_on);

}

#endif
