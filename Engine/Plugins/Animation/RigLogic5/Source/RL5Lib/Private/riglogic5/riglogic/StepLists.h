// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/types/Aliases.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace rl5 {

constexpr std::uint32_t kNoSpan = UINT32_MAX;

// A list of values per step, in one pool: `values` in the order pushed, each span of pushes to one step a
// span of `spans`, `latest[step]` the step's latest span and each span the one before it. A step's values pushed
// back to back are one span, so lists filled a step at a time take a span a step. `compact` gathers every
// list, in push order, to `values[first[step], first[step + 1])` and releases the spans; where the spans
// already stand so, it moves nothing. `invert` lays the lists out so from (key, value) pairs instead, a key a step,
// counted and placed with no span: it holds lists whose consecutive values go to different steps, where a span would
// hold one value, as a slot's writers do. `of` reads a laid-out list.
template<typename T>
struct StepLists {
    struct Span {
        std::uint32_t first;
        std::uint32_t end;
        std::uint32_t before;
    };

    Vector<std::uint32_t> latest;
    Vector<Span> spans;
    Vector<T> values;
    Vector<std::uint32_t> first;
    std::uint32_t pushedTo;

    StepLists(std::uint32_t steps, MemoryResource* memRes) :
        latest{steps, kNoSpan, memRes},
        spans{memRes},
        values{memRes},
        first{memRes},
        pushedTo{kNoSpan} {
    }

    void push(std::uint32_t step, T value) {
        const auto end = static_cast<std::uint32_t>(values.size());
        if (pushedTo == step) {
            ++spans[latest[step]].end;
        } else {
            spans.push_back(Span{end, end + 1u, latest[step]});
            latest[step] = static_cast<std::uint32_t>(spans.size() - 1ul);
            pushedTo = step;
        }
        values.push_back(value);
    }

    bool endsWith(std::uint32_t step, T value) const {
        return (latest[step] != kNoSpan) && (values[spans[latest[step]].end - 1u] == value);
    }

    template<typename TVisit>
    void visit(std::uint32_t step, TVisit visitor) const {
        for (std::uint32_t span = latest[step]; span != kNoSpan; span = spans[span].before) {
            for (std::uint32_t v = spans[span].first; v < spans[span].end; ++v) {
                visitor(values[v]);
            }
        }
    }

    void compact() {
        const std::size_t steps = latest.size();
        first.assign(steps + 1ul, 0u);
        bool inPlace = true;
        for (std::size_t step = 0ul; step < steps; ++step) {
            std::uint32_t listed = 0u;
            for (std::uint32_t span = latest[step]; span != kNoSpan; span = spans[span].before) {
                listed += spans[span].end - spans[span].first;
                inPlace = inPlace && (spans[span].before == kNoSpan) && (spans[span].first == first[step]);
            }
            first[step + 1ul] = first[step] + listed;
        }
        if (!inPlace) {
            Vector<T> gathered{values.size(), T{}, values.get_allocator()};
            for (std::size_t step = 0ul; step < steps; ++step) {
                std::uint32_t place = first[step + 1ul];
                for (std::uint32_t span = latest[step]; span != kNoSpan; span = spans[span].before) {
                    place -= spans[span].end - spans[span].first;
                    std::copy(values.begin() + static_cast<std::ptrdiff_t>(spans[span].first),
                              values.begin() + static_cast<std::ptrdiff_t>(spans[span].end),
                              gathered.begin() + static_cast<std::ptrdiff_t>(place));
                }
            }
            values.swap(gathered);
        }
        spans.clear();
        spans.shrink_to_fit();
        latest.clear();
        latest.shrink_to_fit();
    }

    // Sorts each compacted list and keeps each value once in it.
    void distinct() {
        const std::size_t steps = first.size() - 1ul;
        std::uint32_t kept = 0u;
        std::uint32_t begin = 0u;
        for (std::size_t step = 0ul; step < steps; ++step) {
            const std::uint32_t end = first[step + 1ul];
            const auto listFirst = values.begin() + static_cast<std::ptrdiff_t>(begin);
            const auto listEnd = values.begin() + static_cast<std::ptrdiff_t>(end);
            std::sort(listFirst, listEnd);
            const auto listLast = std::unique(listFirst, listEnd);
            const auto keptFirst = values.begin() + static_cast<std::ptrdiff_t>(kept);
            first[step] = kept;
            // std::move's destination must lie outside its source: it does once an earlier list dropped a value.
            if (keptFirst != listFirst) {
                std::move(listFirst, listLast, keptFirst);
            }
            kept += static_cast<std::uint32_t>(listLast - listFirst);
            begin = end;
        }
        first[steps] = kept;
        values.resize(kept);
    }

    // Keeps of each compacted list the values `keeps(step, value)` holds for, in their order.
    template<typename TKeeps>
    void retain(TKeeps keeps) {
        const std::size_t steps = first.size() - 1ul;
        std::uint32_t kept = 0u;
        std::uint32_t begin = 0u;
        for (std::size_t step = 0ul; step < steps; ++step) {
            const std::uint32_t end = first[step + 1ul];
            first[step] = kept;
            for (std::uint32_t v = begin; v < end; ++v) {
                if (keeps(step, values[v])) {
                    values[kept++] = values[v];
                }
            }
            begin = end;
        }
        first[steps] = kept;
        values.resize(kept);
    }

    // Grows compacted lists to `steps` lists, those past the former ones empty.
    void extend(std::size_t steps) {
        const std::uint32_t end = first.back();
        first.resize(steps + 1ul, end);
    }

    // Per key the values `pairs` yields with it, in the reverse of the order it yields them: `pairs(visit)` calls
    // `visit(key, value)` for each pair, and the caller holds every key below `numKeys` and the same pairs both times
    // `invert` calls it. While placing, `first[key]` is where the key's unplaced values end, which leaves it at the
    // list's offset. `shared`, where not null, is appended each key that gets two or more values, ascending.
    template<typename TPairs>
    void invert(std::size_t numKeys, const TPairs& pairs, Vector<std::uint32_t>* shared = nullptr) {
        first.assign(numKeys + 1ul, 0u);
        pairs([this](std::size_t key, T) {
            assert(key + 1ul < first.size());
            ++first[key];
        });
        std::uint32_t listEnd = 0u;
        for (std::size_t key = 0ul; key < first.size(); ++key) {
            if ((first[key] > 1u) && (shared != nullptr)) {
                shared->push_back(static_cast<std::uint32_t>(key));
            }
            listEnd += first[key];
            first[key] = listEnd;
        }
        values.resize(listEnd);
        pairs([this](std::size_t key, T value) {
            assert(first[key] != 0u);
            values[--first[key]] = value;
        });
    }

    // The (value, step) pairs of laid-out lists, the last step first: inverted, the steps that list a value stand
    // ascending.
    struct Entries {
        const StepLists& lists;

        template<typename TVisit>
        void operator()(TVisit visit) const {
            for (std::size_t step = lists.first.size() - 1ul; step != 0ul; --step) {
                for (const T value : lists.of(step - 1ul)) {
                    visit(static_cast<std::size_t>(value), static_cast<T>(step - 1ul));
                }
            }
        }
    };

    ConstArrayView<T> of(std::size_t step) const {
        return ConstArrayView<T>{values.data() + first[step], static_cast<std::size_t>(first[step + 1ul] - first[step])};
    }
};

}  // namespace rl5
