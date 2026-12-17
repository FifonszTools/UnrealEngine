// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// A PSD control's net over the per-LOD PSD control view: `inputControlIds()[s]`
// and `multipliers()[s]`, parallel to the ids, read bound-checked (a column
// may be authored short) and authored whole-column, both columns in one
// structural transaction each.

#include "dna3tools/Activity.h"
#include "dna3tools/Containers.h"
#include "dna3tools/Objects.h"

#include <dna3/Fragment.h>
#include <dna3/views/PSDControls.h>
#include <dna3algo/Objects.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

struct PSDInputs {
    pma::Vector<n2io::PersistentId> inputs;
    pma::Vector<float> multipliers;

    using allocator_type = pma::PolyAllocator<char>;

    explicit PSDInputs(const allocator_type& alloc) :
        inputs{alloc},
        multipliers{alloc} {
    }

    PSDInputs(const PSDInputs& other, const allocator_type& alloc) :
        inputs{other.inputs, alloc},
        multipliers{other.multipliers, alloc} {
    }

    PSDInputs(PSDInputs&& other, const allocator_type& alloc) :
        inputs{std::move(other.inputs), alloc},
        multipliers{std::move(other.multipliers), alloc} {
    }

    PSDInputs(const PSDInputs&) = default;
    PSDInputs(PSDInputs&&) = default;
    PSDInputs& operator=(const PSDInputs&) = default;
    PSDInputs& operator=(PSDInputs&&) = default;
};

template<class TView>
inline n2io::Buffer<const n2io::PersistentId> psdInputControlsOf(const TView& view, n2io::LengthType slot) {
    const auto col = view.inputControlIds();
    return entryAt(col, slot, n2io::Buffer<const n2io::PersistentId>{});
}

template<class TView>
inline n2io::Buffer<const float> psdMultipliersOf(const TView& view, n2io::LengthType slot) {
    const auto col = view.multipliers();
    return entryAt(col, slot, n2io::Buffer<const float>{});
}

template<class TView>
inline PSDInputs copyPSDInputs(const TView& view, n2io::LengthType slot, const pma::PolyAllocator<char>& alloc) {
    PSDInputs out{alloc};
    const auto inputs = psdInputControlsOf(view, slot);
    const auto multipliers = psdMultipliersOf(view, slot);
    out.inputs.assign(inputs.begin(), inputs.end());
    out.multipliers.assign(multipliers.begin(), multipliers.end());
    return out;
}

N2IO_IGNORE_WEAK_VTABLES_PUSH

// The PSD definition each control derives, as dna3algo::psdDefinitions
// delivers it.
class DerivedPSDDefinitions final : public dna3algo::PSDDefinitionEnumerator {
public:
    explicit DerivedPSDDefinitions(const pma::PolyAllocator<char>& alloc) :
        byControl{impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, n2io::PersistentId>>(alloc)} {
    }

    bool visit(n2io::PersistentId control, n2io::PersistentId definition) override {
        byControl.emplace(control, definition);
        return true;
    }

    // Null where the control derives none.
    n2io::PersistentId of(n2io::PersistentId control) const {
        const auto at = byControl.find(control);
        return at == byControl.end() ? n2io::PersistentId{} : at->second;
    }

private:
    pma::UnorderedMap<n2io::PersistentId, n2io::PersistentId> byControl;
};

N2IO_IGNORE_WEAK_VTABLES_POP

// True when a PSD control of any chunk carries inputs: a first importer
// stated nets.
inline bool anyPSDNet(const dna3::Fragment& fragment) {
    for (n2io::UnitId chunk = 0u; chunk < chunkSpanOf(fragment); ++chunk) {
        const auto controls = fragment.psdControls(chunk);
        const auto inputs = controls.inputControlIds();
        const auto n = controls.ids().length() < inputs.length() ? controls.ids().length() : inputs.length();
        for (n2io::LengthType i = 0; i < n; ++i) {
            if (inputs[i].length() != 0u) {
                return true;
            }
        }
    }
    return false;
}

// Every entry of the view takes `netOf(slot)`, a `const PSDInputs&`: one
// shape stream per column {numRows, then each row's length}, then plain
// element writes. False, reported, when a column refused its shape; the
// importers restore their capture on a refusal.
template<class TView, class NetFn>
inline bool writePSDInputsColumns(TView view, NetFn netOf, const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const n2io::LengthType numRows = view.ids().length();
    auto inputLengths = impl::makeVec<n2io::LengthType>(alloc);
    auto multiplierLengths = impl::makeVec<n2io::LengthType>(alloc);
    inputLengths.reserve(static_cast<std::size_t>(numRows) + 1u);
    multiplierLengths.reserve(static_cast<std::size_t>(numRows) + 1u);
    inputLengths.push_back(numRows);
    multiplierLengths.push_back(numRows);
    for (n2io::LengthType i = 0; i < numRows; ++i) {
        const PSDInputs& net = netOf(i);
        inputLengths.push_back(static_cast<n2io::LengthType>(net.inputs.size()));
        multiplierLengths.push_back(static_cast<n2io::LengthType>(net.multipliers.size()));
    }
    const auto refused = [](const char* column) {
        std::fprintf(stderr, "dna3tools: shaping a PSD control unit's %s column refused\n", column);
        return false;
    };
    if (!view.inputControlIds().resize(inputLengths.data(), static_cast<n2io::LengthType>(inputLengths.size()))) {
        return refused("inputControlIds");
    }
    if (!view.multipliers().resize(multiplierLengths.data(), static_cast<n2io::LengthType>(multiplierLengths.size()))) {
        return refused("multipliers");
    }
    auto inputs = view.inputControlIds();
    auto multipliers = view.multipliers();
    for (n2io::LengthType i = 0; i < numRows; ++i) {
        const PSDInputs& net = netOf(i);
        auto inputRow = inputs[i];
        for (n2io::LengthType k = 0; k < inputRow.length() && k < net.inputs.size(); ++k) {
            inputRow[k] = net.inputs[static_cast<std::size_t>(k)];
        }
        auto multiplierRow = multipliers[i];
        for (n2io::LengthType k = 0; k < multiplierRow.length() && k < net.multipliers.size(); ++k) {
            multiplierRow[k] = net.multipliers[static_cast<std::size_t>(k)];
        }
    }
    return true;
    N2IO_IGNORE_USELESS_CAST_POP
}

// The view's net columns grown to its ids where authored short, every row
// as it is: a row moved into the unit then travels into shaped columns.
template<class TView, class ConstView>
inline bool shapePSDInputsColumns(TView view, const ConstView& constView, const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const n2io::LengthType numRows = constView.ids().length();
    if (constView.inputControlIds().length() >= numRows && constView.multipliers().length() >= numRows) {
        return true;
    }
    auto rows = impl::makeVec<PSDInputs>(alloc);
    rows.reserve(static_cast<std::size_t>(numRows));
    for (n2io::LengthType i = 0; i < numRows; ++i) {
        rows.push_back(copyPSDInputs(constView, i, alloc));
    }
    return writePSDInputsColumns(
        view,
        [&rows](n2io::LengthType i) -> const PSDInputs& { return rows[static_cast<std::size_t>(i)]; },
        alloc);
    N2IO_IGNORE_USELESS_CAST_POP
}

}  // namespace dna3tools
