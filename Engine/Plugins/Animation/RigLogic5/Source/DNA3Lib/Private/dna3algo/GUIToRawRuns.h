// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/Validation.h"

#include <dna3/views/GUIToRawMappings.h>

#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {
namespace impl {

constexpr std::size_t kNoGUIToRawKey = static_cast<std::size_t>(-1);
constexpr n2io::LengthType kNoGUIToRawEntry = std::numeric_limits<n2io::LengthType>::max();

// An entry's band as the evaluator reads it - the closed interval between
// its two ends, `low` > `high` where a NaN end leaves it no input - with
// the line the entry adds and where it stands: the entries its run and its
// chain begin at, a chain being the runs of a pair that are checked against
// each other. `earliest` is the check's: the earliest entry its
// questions of the band found - of its own run while its overlap is asked,
// so none that stands before its run until its split is.
struct GUIToRawBand {
    n2io::LengthType chain;
    n2io::LengthType run;
    n2io::LengthType entry;
    n2io::LengthType earliest;
    float low;
    float high;
    float slope;
    float cut;

    bool holdsInput() const {
        return low <= high;
    }

    bool holdsOneInput() const {
        return low == high;
    }

    // The product the entry adds its cut to, 0 at every input under no
    // slope - an infinite end too - so that it never turns as the input
    // grows.
    float scaled(float input) const {
        return slope == 0.0f ? 0.0f : slope * input;
    }

    // An entry adds 0 at an input where the single-precision product slope
    // * input equals -cut: the zero of the sum computed in two steps,
    // whatever a build contracts.
    bool addsAt(float input) const {
        return scaled(input) != -cut;
    }

    // Whether what the entry adds at `input` is other than 0 and of the
    // sign of what it adds at `other`, an input it adds other than 0 at.
    // Every input between two of one sign is of it, and the inputs the
    // entry adds 0 at lie together.
    bool addsLikeAt(float other, float input) const {
        return addsAt(input) && (scaled(input) < -cut) == (scaled(other) < -cut);
    }
};

inline GUIToRawBand bandOf(n2io::LengthType index, const dna3::GUIToRawMapping& entry) {
    GUIToRawBand band{index, index, index, kNoGUIToRawEntry, 1.0f, 0.0f, entry.slope, entry.cut};
    if (entry.fromValue <= entry.toValue) {
        band.low = entry.fromValue;
        band.high = entry.toValue;
    } else if (entry.toValue < entry.fromValue) {
        band.low = entry.toValue;
        band.high = entry.fromValue;
    }
    return band;
}

// The runs of one guiToRawMappings unit as dna3::GUIToRawMapping states
// them: its entries are offered in stored order and checked at its end. An
// entry naming no configuration is read by none; one naming a
// configuration and not both controls parts a run and is of no pair.
//
// The walk appends the bands of the pairs of more than one entry to one
// vector. The check sorts them into groups, each by low end, and asks
// of a group, for a band, the earliest entry among its bands whose low
// ends are some first of that order and whose high ends some first of the
// descending order of high ends: the questions are answered in the second
// order, each band entering a least-so-far array at its place in the
// first. Sorts and array steps alone, n log n in the bands however they
// are stored; every vector is on the resource the walk was handed, sized
// by the longest unit it was told of and kept across units.
class GUIToRawRuns {
public:
    // The runs of a pair that are one chain, and what a band is found for.
    // Every: all of them; an overlap with its own run, a split from an
    // earlier. Joined: those alone that only skipped entries stand between
    // - the runs an erase of the skipped entries leaves as one; a split
    // from an earlier run of its chain where the band, checked alone, adds
    // other than 0 at an input a band of that run holds.
    enum class Earlier : std::uint8_t {
        Every,
        Joined,
    };

    GUIToRawRuns(Earlier earlier_, const pma::PolyAllocator<char>& alloc) :
        earlier{earlier_},
        longest{},
        slots{makeVec<std::size_t>(alloc)},
        kept{makeVec<Kept>(alloc)},
        bands{makeVec<GUIToRawBand>(alloc)},
        ends{makeVec<End>(alloc)},
        order{makeVec<std::size_t>(alloc)},
        least{makeVec<n2io::LengthType>(alloc)},
        queries{makeVec<Query>(alloc)},
        found{makeVec<Found>(alloc)},
        lastGUI{kNoGUIToRawKey},
        groupFirst{},
        groupLast{} {
    }

    // Tells the walk of a unit of `length` entries to come: told of a
    // call's longest ahead of its first, the walk asks the resource for
    // each vector once.
    void reserve(n2io::LengthType length) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        longest = std::max(longest, static_cast<std::size_t>(length));
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // Empties the walk for a unit of `length` entries, each offered once.
    // `kept` is sized for the pairs of one configuration and grows under
    // more.
    void clear(n2io::LengthType length) {
        reserve(length);
        kept.clear();
        bands.clear();
        lastGUI = kNoGUIToRawKey;
        slots.reserve(slotsOf(longest));
        if (longest != 0u) {
            kept.reserve(longest + 1u);
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        slots.assign(slotsOf(static_cast<std::size_t>(length)), 0u);
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // An entry an erase takes: it parts no run of what stays.
    void skip(const dna3::GUIToRawMapping& entry) {
        if (!isNull(entry.guiId)) {
            kept[guiOf(entry.guiId)].skippedSince = true;
        }
    }

    void keep(n2io::LengthType index, const dna3::GUIToRawMapping& entry) {
        if (isNull(entry.guiId)) {
            return;
        }
        const std::size_t gui = guiOf(entry.guiId);
        const std::size_t before = kept[gui].pair;
        const bool skippedSince = kept[gui].skippedSince;
        kept[gui].skippedSince = false;
        if (isNull(entry.guiControlId) || isNull(entry.rawControlId)) {
            kept[gui].pair = kNoGUIToRawKey;
            return;
        }
        const Key key{entry.guiId, entry.guiControlId, entry.rawControlId};
        const bool sameRun = before != kNoGUIToRawKey && kept[before].key == key;
        const std::size_t shown = kept.size();
        const std::size_t pair = sameRun ? before : keptOf(key);
        kept[gui].pair = pair;
        GUIToRawBand band = bandOf(index, entry);
        Kept& of = kept[pair];
        if (pair != shown) {
            if (sameRun || earlier == Earlier::Every) {
                band.chain = of.latest.chain;
            }
            if (sameRun && !skippedSince) {
                band.run = of.latest.run;
            }
            if (!of.banded) {
                of.banded = true;
                append(of.latest);
            }
            append(band);
        }
        of.latest = band;
    }

    // Checks the unit's bands and hands `report` each finding - its code,
    // its entry, the earliest entry it is found against - in entry order,
    // an entry's overlap ahead of its split, until `report` returns false.
    template<typename TReport>
    void check(TReport report) {
        if (bands.empty()) {
            return;
        }
        found.clear();
        order.reserve(longest);
        least.reserve(longest);
        queries.reserve(2u * longest);
        if (earlier == Earlier::Every) {
            const auto spans =
                std::partition(bands.begin(), bands.end(), [](const GUIToRawBand& band) { return !band.holdsOneInput(); });
            checkGroups(static_cast<std::size_t>(spans - bands.begin()),
                        &GUIToRawBand::run,
                        &GUIToRawBand::entry,
                        IssueCode::GUIToRawBandOverlap,
                        [this](std::size_t asking) { askInside(asking); });
            sortEnds();
            checkGroups(bands.size(),
                        &GUIToRawBand::chain,
                        &GUIToRawBand::run,
                        IssueCode::GUIToRawRunSplit,
                        [this](std::size_t asking) {
                            askInside(asking);
                            askEnds(asking);
                        });
        } else {
            checkGroups(bands.size(),
                        &GUIToRawBand::chain,
                        &GUIToRawBand::run,
                        IssueCode::GUIToRawRunSplit,
                        [this](std::size_t asking) { askAdded(asking); });
        }
        std::sort(found.begin(), found.end(), [](const Found& held, const Found& other) {
            return held.entry < other.entry || (held.entry == other.entry && held.code < other.code);
        });
        for (const Found& finding : found) {
            if (!report(finding.code, finding.entry, finding.other)) {
                break;
            }
        }
    }

private:
    // A pair, or a configuration: a key naming no control.
    struct Key {
        n2io::PersistentId gui;
        n2io::PersistentId guiControl;
        n2io::PersistentId rawControl;

        bool operator==(const Key& other) const {
            return gui == other.gui && guiControl == other.guiControl && rawControl == other.rawControl;
        }
    };

    // What the walk keeps of a key its unit showed. Of a pair: its latest
    // entry's band, and whether its bands are among `bands`, which they
    // are from its second entry on; the pairs of a rig, all but a few,
    // show one. Of a configuration: the position of the pair of its last
    // kept entry while that entry is of one, and whether a skipped entry
    // of the configuration stands after it.
    struct Kept {
        Key key;
        GUIToRawBand latest;
        std::size_t pair;
        bool banded;
        bool skippedSince;
    };

    // An end of a band of the chain `chain`, and whether its entry adds 0
    // there.
    struct End {
        n2io::LengthType chain;
        float value;
        bool silent;
        n2io::LengthType entry;
    };

    // A question of the band at `asking`: the earliest entry among the
    // bands of its group that are of the first `above` by descending high
    // end and of the first `below` by ascending low end.
    struct Query {
        std::size_t above;
        std::size_t below;
        std::size_t asking;
    };

    struct Found {
        n2io::LengthType entry;
        IssueCode code;
        n2io::LengthType other;
    };

    using Position = n2io::LengthType GUIToRawBand::*;

    // The slots of a unit of `length` entries. An entry shows at most two
    // keys, its configuration and its pair, and the table stays at most
    // half full; a unit's entries lie in memory, so four times their
    // number is a size.
    static std::size_t slotsOf(std::size_t length) {
        std::size_t capacity = length != 0u ? 1u : 0u;
        while (capacity < 4u * length) {
            capacity <<= 1u;
        }
        return capacity;
    }

    std::size_t guiOf(n2io::PersistentId id) {
        if (lastGUI == kNoGUIToRawKey || !(kept[lastGUI].key.gui == id)) {
            lastGUI = keptOf(Key{id, n2io::PersistentId{}, n2io::PersistentId{}});
        }
        return lastGUI;
    }

    // The position in `kept` of what is kept of `key` - its end, where the
    // unit shows the key first. `slots` is the open-addressed table of
    // those positions, each stored one above itself, 0 a free slot.
    std::size_t keptOf(const Key& key) {
        assert(kept.size() < slots.size() / 2u);
        const std::hash<n2io::PersistentId> hashId;
        const std::size_t mask = slots.size() - 1u;
        std::size_t slot = combineHash(combineHash(hashId(key.gui), hashId(key.guiControl)), hashId(key.rawControl)) & mask;
        while (slots[slot] != 0u) {
            if (kept[slots[slot] - 1u].key == key) {
                return slots[slot] - 1u;
            }
            slot = (slot + 1u) & mask;
        }
        kept.push_back(Kept{key, GUIToRawBand{}, kNoGUIToRawKey, false, false});
        slots[slot] = kept.size();
        return kept.size() - 1u;
    }

    void append(const GUIToRawBand& band) {
        if (band.holdsInput()) {
            bands.reserve(longest);
            bands.push_back(band);
        }
    }

    // Sorts the first `length` bands into groups by their `group` position
    // - the entry a run or a chain begins at, which is of one pair - each
    // group by low end, and of each group of more than one asks what
    // `questions` asks for each band: a band whose `earliest` then stands
    // before its `limit` position is found with `code`.
    template<typename TQuestions>
    void checkGroups(std::size_t length, Position group, Position limit, IssueCode code, TQuestions questions) {
        const auto sorted = bands.begin() + static_cast<std::ptrdiff_t>(length);
        std::sort(bands.begin(), sorted, [group](const GUIToRawBand& held, const GUIToRawBand& other) {
            return held.*group < other.*group || (held.*group == other.*group && held.low < other.low);
        });
        for (groupFirst = 0u; groupFirst < length; groupFirst = groupLast) {
            groupLast = groupFirst + 1u;
            while (groupLast < length && bands[groupLast].*group == bands[groupFirst].*group) {
                ++groupLast;
            }
            if (groupLast - groupFirst < 2u) {
                continue;
            }
            order.clear();
            for (std::size_t at = groupFirst; at < groupLast; ++at) {
                order.push_back(at);
            }
            std::sort(order.begin(), order.end(), [this](std::size_t held, std::size_t other) {
                return bands[held].high > bands[other].high;
            });
            queries.clear();
            for (std::size_t at = groupFirst; at < groupLast; ++at) {
                questions(at);
            }
            answer();
            for (std::size_t at = groupFirst; at < groupLast; ++at) {
                if (bands[at].earliest < bands[at].*limit) {
                    if (found.empty()) {
                        found.reserve(2u * longest);
                    }
                    found.push_back(Found{bands[at].entry, code, bands[at].earliest});
                }
            }
        }
    }

    // Asks for the band at `asking` the earliest entry among the bands of
    // the group whose low end `below` holds of and whose high end `above`
    // holds of. `below` holds of the low ends up to one and of none past
    // it, `above` of the high ends down to one and of none under it.
    template<typename TBelow, typename TAbove>
    void ask(std::size_t asking, TBelow below, TAbove above) {
        const auto first = bands.begin() + static_cast<std::ptrdiff_t>(groupFirst);
        const auto lows = std::partition_point(first,
                                               bands.begin() + static_cast<std::ptrdiff_t>(groupLast),
                                               [&below](const GUIToRawBand& held) { return below(held.low); });
        const auto highs = std::partition_point(order.begin(), order.end(), [this, &above](std::size_t held) {
            return above(bands[held].high);
        });
        queries.push_back(Query{static_cast<std::size_t>(highs - order.begin()), static_cast<std::size_t>(lows - first), asking});
    }

    // The bands that share with the band more than one input, or one that
    // is not an end of each: those whose low end lies under its high end
    // and whose high end above its low end.
    void askInside(std::size_t asking) {
        const GUIToRawBand band = bands[asking];
        ask(asking, [&band](float low) { return low < band.high; }, [&band](float high) { return high > band.low; });
    }

    // The bands holding an input the band adds other than 0 at. What it
    // adds changes sign at most once along its inputs, so those inputs are
    // the ones of its low end's sign, up from that end, and the ones of
    // its high end's sign, down from that end. The second is asked where
    // that is another sign: no input under the band is of it then, and
    // the question needs no bound from below.
    void askAdded(std::size_t asking) {
        const GUIToRawBand band = bands[asking];
        const bool fromLow = band.addsAt(band.low);
        if (fromLow) {
            ask(
                asking,
                [&band](float low) { return low <= band.high && (low <= band.low || band.addsLikeAt(band.low, low)); },
                [&band](float high) { return high >= band.low; });
        }
        if (band.addsAt(band.high) && !(fromLow && band.addsLikeAt(band.low, band.high))) {
            ask(
                asking,
                [&band](float low) { return low <= band.high; },
                [&band](float high) { return high >= band.high || band.addsLikeAt(band.high, high); });
        }
    }

    // Every end of the unit's bands, by chain, then value, then whether
    // its entry adds 0 there, then entry.
    void sortEnds() {
        ends.clear();
        ends.reserve(2u * longest);
        for (const GUIToRawBand& band : bands) {
            ends.push_back(End{band.chain, band.low, !band.addsAt(band.low), band.entry});
            if (!band.holdsOneInput()) {
                ends.push_back(End{band.chain, band.high, !band.addsAt(band.high), band.entry});
            }
        }
        std::sort(ends.begin(), ends.end(), endBefore);
    }

    static bool endBefore(const End& held, const End& other) {
        if (held.chain != other.chain) {
            return held.chain < other.chain;
        }
        if (held.value != other.value) {
            return held.value < other.value;
        }
        if (held.silent != other.silent) {
            return other.silent;
        }
        return held.entry < other.entry;
    }

    // The earliest entry of the band's chain with an end at an end of the
    // band where either adds other than 0: one adding there, or any where
    // the band does.
    void askEnds(std::size_t asking) {
        GUIToRawBand& band = bands[asking];
        for (const float value : {band.low, band.high}) {
            for (const bool silent : {false, band.addsAt(value)}) {
                const End probe{band.chain, value, silent, 0u};
                const auto end = std::lower_bound(ends.begin(), ends.end(), probe, endBefore);
                if (end != ends.end() && end->chain == band.chain && end->value == value && end->silent == silent) {
                    band.earliest = std::min(band.earliest, end->entry);
                }
            }
        }
    }

    // `least` holds, at place p counted from 1, the earliest entry among
    // the entered bands at the places p - lowbit(p) + 1 to p of the
    // group's order by low end: a band enters at its place and every place
    // p + lowbit(p) above it, and the earliest of the first n is the
    // earliest of the places n, n - lowbit(n), and so on down.
    void answer() {
        std::sort(queries.begin(), queries.end(), [](const Query& held, const Query& other) { return held.above < other.above; });
        least.assign(groupLast - groupFirst, kNoGUIToRawEntry);
        std::size_t entered = 0u;
        for (const Query& query : queries) {
            for (; entered < query.above; ++entered) {
                const n2io::LengthType entry = bands[order[entered]].entry;
                for (std::size_t place = order[entered] - groupFirst + 1u; place <= least.size();
                     place += place & (~place + 1u)) {
                    least[place - 1u] = std::min(least[place - 1u], entry);
                }
            }
            GUIToRawBand& band = bands[query.asking];
            for (std::size_t place = query.below; place != 0u; place &= place - 1u) {
                band.earliest = std::min(band.earliest, least[place - 1u]);
            }
        }
    }

    Earlier earlier;
    std::size_t longest;
    pma::Vector<std::size_t> slots;
    pma::Vector<Kept> kept;
    pma::Vector<GUIToRawBand> bands;
    pma::Vector<End> ends;
    pma::Vector<std::size_t> order;
    pma::Vector<n2io::LengthType> least;
    pma::Vector<Query> queries;
    pma::Vector<Found> found;
    std::size_t lastGUI;
    std::size_t groupFirst;
    std::size_t groupLast;
};

// The finding `code` - GUIToRawBandOverlap or GUIToRawRunSplit - of the
// entry `index` of unit `unitId` against the earlier entry `other`, naming no
// fragment.
inline Issue guiToRawBandIssue(IssueCode code,
                               n2io::UnitId unitId,
                               const dna3::GUIToRawMapping& entry,
                               n2io::LengthType index,
                               n2io::LengthType other) {
    Issue issue = makeIssue(code, unitId, "guiToRawMappings.rawControlId");
    issue.severity = Severity::Warning;
    issue.object = entry.guiId;
    issue.reference = entry.rawControlId;
    issue.index = index;
    issue.subIndex = other;
    return issue;
}

}  // namespace impl
}  // namespace dna3algo
