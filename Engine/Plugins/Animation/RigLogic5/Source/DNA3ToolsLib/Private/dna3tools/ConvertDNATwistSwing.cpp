// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3tools/DNAConversion.h"
#include "dna3tools/Loss.h"
#include "dna3tools/MergeGuard.h"
#include "dna3tools/ReportAccess.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/types/Aliases.h>

#include <arrayview/ArrayView.h>

#include <n2io/Macros.h>

#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

std::uint32_t jointChunk(const dna3::Fragment& fragment, const n2io::PersistentId& joint) {
    const std::uint32_t chunks = fragment.unitIdSpan();
    if (joint == n2io::PersistentId{}) {
        return chunks;
    }
    for (std::uint32_t L = 0; L < chunks; ++L) {
        const auto ids = fragment.joints(L).ids();
        for (n2io::LengthType i = 0; i < ids.length(); ++i) {
            if (ids[i] == joint) {
                return L;
            }
        }
    }
    return chunks;
}

// Each resize may relocate the unit: every column is refetched after its own.
bool authorTwist(dna3::Fragment& fragment,
                 std::uint32_t chunk,
                 const char* name,
                 std::size_t nameLength,
                 dna3::TwistAxis axis,
                 const PidVec& inputs,
                 const PidVec& outputs,
                 const pma::Vector<dna3::TwistWeight>& weights,
                 dna3::BlendType form,
                 n2io::PersistentId& id) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const dna3::Fragment& cfrag = fragment;
    const auto refused = [](const char* what) {
        std::fprintf(stderr, "authorTwist: %s refused; the pass refuses\n", what);
        return false;
    };
    const n2io::LengthType n = cfrag.twists(chunk).ids().length();
    if (!fragment.twists(chunk).ids().resize(n + 1u)) {
        return refused("assigning a twist's id");
    }
    if (!fragment.twists(chunk).names().resize(n + 1u)) {
        return refused("authoring a twist's name");
    }
    if (!writeStringToBuffer(fragment.twists(chunk).names()[n], name, nameLength)) {
        return refused("authoring a twist's name");
    }
    if (!fragment.twists(chunk).axes().resize(n + 1u)) {
        return refused("shaping the twist axes");
    }
    fragment.twists(chunk).axes()[n] = axis;
    if (!fragment.twists(chunk).inputJointIds().resize(n + 1u)) {
        return refused("shaping the twist input lists");
    }
    if (!fragment.twists(chunk).inputJointIds()[n].resize(static_cast<n2io::LengthType>(inputs.size()))) {
        return refused("shaping a twist's input list");
    }
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        fragment.twists(chunk).inputJointIds()[n][static_cast<n2io::LengthType>(k)] = inputs[k];
    }
    if (!fragment.twists(chunk).outputJointIds().resize(n + 1u)) {
        return refused("shaping the twist output lists");
    }
    if (!fragment.twists(chunk).outputJointIds()[n].resize(static_cast<n2io::LengthType>(outputs.size()))) {
        return refused("shaping a twist's output list");
    }
    for (std::size_t k = 0; k < outputs.size(); ++k) {
        fragment.twists(chunk).outputJointIds()[n][static_cast<n2io::LengthType>(k)] = outputs[k];
    }
    if (weights.size() == outputs.size()) {
        for (std::size_t k = 0; k < weights.size(); ++k) {
            fragment.twists(chunk).blendWeights()[n][static_cast<n2io::LengthType>(k)] = weights[k];
        }
    } else {
        if (!fragment.twists(chunk).blendWeights()[n].resize(0u, n2io::Propagation::Off)) {
            return refused("emptying a twist's weight list");
        }
    }
    if (!fragment.twists(chunk).forms().resize(n + 1u)) {
        return refused("shaping the twist forms");
    }
    fragment.twists(chunk).forms()[n] = form;
    id = cfrag.twists(chunk).ids()[n];
    N2IO_IGNORE_USELESS_CAST_POP
    return true;
}

bool authorSwing(dna3::Fragment& fragment,
                 std::uint32_t chunk,
                 const char* name,
                 std::size_t nameLength,
                 dna3::TwistAxis axis,
                 const PidVec& inputs,
                 const PidVec& outputs,
                 const pma::Vector<float>& weights,
                 dna3::BlendType form,
                 n2io::PersistentId& id) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const dna3::Fragment& cfrag = fragment;
    const auto refused = [](const char* what) {
        std::fprintf(stderr, "authorSwing: %s refused; the pass refuses\n", what);
        return false;
    };
    const n2io::LengthType n = cfrag.swings(chunk).ids().length();
    if (!fragment.swings(chunk).ids().resize(n + 1u)) {
        return refused("assigning a swing's id");
    }
    if (!fragment.swings(chunk).names().resize(n + 1u)) {
        return refused("authoring a swing's name");
    }
    if (!writeStringToBuffer(fragment.swings(chunk).names()[n], name, nameLength)) {
        return refused("authoring a swing's name");
    }
    if (!fragment.swings(chunk).axes().resize(n + 1u)) {
        return refused("shaping the swing axes");
    }
    fragment.swings(chunk).axes()[n] = axis;
    if (!fragment.swings(chunk).inputJointIds().resize(n + 1u)) {
        return refused("shaping the swing input lists");
    }
    if (!fragment.swings(chunk).inputJointIds()[n].resize(static_cast<n2io::LengthType>(inputs.size()))) {
        return refused("shaping a swing's input list");
    }
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        fragment.swings(chunk).inputJointIds()[n][static_cast<n2io::LengthType>(k)] = inputs[k];
    }
    if (!fragment.swings(chunk).outputJointIds().resize(n + 1u)) {
        return refused("shaping the swing output lists");
    }
    if (!fragment.swings(chunk).outputJointIds()[n].resize(static_cast<n2io::LengthType>(outputs.size()))) {
        return refused("shaping a swing's output list");
    }
    for (std::size_t k = 0; k < outputs.size(); ++k) {
        fragment.swings(chunk).outputJointIds()[n][static_cast<n2io::LengthType>(k)] = outputs[k];
    }
    if (weights.size() == outputs.size()) {
        for (std::size_t k = 0; k < weights.size(); ++k) {
            fragment.swings(chunk).blendWeights()[n][static_cast<n2io::LengthType>(k)] = weights[k];
        }
    } else {
        if (!fragment.swings(chunk).blendWeights()[n].resize(0u, n2io::Propagation::Off)) {
            return refused("emptying a swing's weight list");
        }
    }
    if (!fragment.swings(chunk).forms().resize(n + 1u)) {
        return refused("shaping the swing forms");
    }
    fragment.swings(chunk).forms()[n] = form;
    id = cfrag.swings(chunk).ids()[n];
    N2IO_IGNORE_USELESS_CAST_POP
    return true;
}

// The chunk each output owns (an output that does not resolve goes with chunk 0).
static pma::Vector<std::uint32_t> outputOwnerChunks(const dna3::Fragment& fragment,
                                                    const PidVec& outputs,
                                                    const pma::PolyAllocator<char>& alloc) {
    const std::uint32_t chunks = fragment.unitIdSpan();
    auto owners = impl::makeVec<std::uint32_t>(alloc);
    for (std::size_t k = 0; k < outputs.size(); ++k) {
        const std::uint32_t chunk = jointChunk(fragment, outputs[k]);
        owners.push_back(chunk == chunks ? 0u : chunk);
    }
    return owners;
}

// A setup's weights pair with its outputs by position, so the list is
// parallel; the DNA import refuses any other length before it places, so
// one reaching here is a defect at the call site: asserted, and dropped
// under a Loss entry, which leaves the weight row absent.
static bool weightsParallel(const char* kind, std::size_t setup, std::size_t numOutputs, std::size_t numWeights, Report& report) {
    if (numWeights == numOutputs) {
        return true;
    }
    assert(numWeights == 0u && "placeTwist / placeSwing: a weight list neither parallel to the outputs nor empty");
    if (numWeights != 0u) {
        char note[160];
        std::snprintf(note,
                      sizeof(note),
                      "%s %zu: %zu blend weights beside %zu outputs, a list not parallel to the outputs; dropped",
                      kind,
                      setup,
                      numWeights,
                      numOutputs);
        addNote(report, Report::Code::TwistSwingBlendWeightsNotParallel, note);
    }
    return false;
}

// A setup's joint the rig does not carry (an index past the source's
// joints, a name no import pass paired) has no element to store: the setup
// lists the joints that resolve, an output with its weight; the dropped
// inputs are one Loss entry, the dropped outputs one more.
template<class TWeight>
static void keepResolved(const char* kind,
                         std::size_t setup,
                         const PidVec& inputs,
                         const PidVec& outputs,
                         const pma::Vector<TWeight>& weights,
                         bool weighted,
                         PidVec& inputsKept,
                         PidVec& outputsKept,
                         pma::Vector<TWeight>& weightsKept,
                         Report& report) {
    impl::DroppedIndices droppedInputs;
    impl::DroppedIndices droppedOutputs;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        if (inputs[k] == n2io::PersistentId{}) {
            droppedInputs.add(k);
            continue;
        }
        inputsKept.push_back(inputs[k]);
    }
    for (std::size_t k = 0; k < outputs.size(); ++k) {
        if (outputs[k] == n2io::PersistentId{}) {
            droppedOutputs.add(k);
            continue;
        }
        outputsKept.push_back(outputs[k]);
        if (weighted) {
            weightsKept.push_back(weights[k]);
        }
    }
    impl::reportUnresolvedMembers(report, kind, setup, "input joints", droppedInputs, "");
    impl::reportUnresolvedMembers(report, kind, setup, "output joints", droppedOutputs, weighted ? " with their weights" : "");
}

namespace {

// The twist or swing table of a chunk, read-only over a const fragment.
struct TwistsOf {
    static n2io::ObjectType type() {
        return dna3::objects::Twist;
    }
    template<class TFragment>
    auto operator()(TFragment& fragment, std::uint32_t chunk) const -> decltype(fragment.twists(chunk)) {
        return fragment.twists(chunk);
    }
};

struct SwingsOf {
    static n2io::ObjectType type() {
        return dna3::objects::Swing;
    }
    template<class TFragment>
    auto operator()(TFragment& fragment, std::uint32_t chunk) const -> decltype(fragment.swings(chunk)) {
        return fragment.swings(chunk);
    }
};

bool sameWeight(float a, float b) {
    return sameFloatBits(a, b);
}

bool sameWeight(const dna3::TwistWeight& a, const dna3::TwistWeight& b) {
    return sameFloatBits(a.positive, b.positive) && sameFloatBits(a.negative, b.negative);
}

}  // namespace

template<class TEntries>
static bool lacksKeyColumn(TEntries entries, n2io::LengthType index) {
    return index >= entries.axes().length() || index >= entries.forms().length() || index >= entries.names().length() ||
           index >= entries.inputJointIds().length();
}

// The merge half of placeTwist / placeSwing over the lists a placement
// keeps; `stated` says the format states the weights, `neutral` is the
// weight RDF's import authors for one it cannot state.
template<class TWeight, class ViewFn>
static bool pairSetup(const char* importer,
                      const char* format,
                      const char* typeName,
                      dna3::Fragment& fragment,
                      ViewFn view,
                      const pma::Vector<LegacySetup>& stored,
                      const UnnumberedSetupJoints& unnumbered,
                      dna3::TwistAxis axis,
                      const PidVec& inputs,
                      const PidVec& outputs,
                      const pma::Vector<TWeight>& weights,
                      bool stated,
                      const TWeight& neutral,
                      dna3::BlendType form,
                      PidVec& order) {
    const std::size_t setup = order.size();
    if (setup >= stored.size()) {
        assert(false && "placeTwist / placeSwing: a setup past the stored ones, which the pairing gate refuses");
        return false;
    }
    const dna3::Fragment& cfrag = fragment;
    const auto& pieces = stored[setup].pieces;
    const TwistSwingEntry& first = pieces[0];
    const auto refused = [&](const char* differing) {
        std::fprintf(stderr,
                     "%s: merge aborted - %s %s %zu %s; the pair is not a lossless match\n",
                     importer,
                     format,
                     typeName,
                     setup,
                     differing);
        return false;
    };
    // A stored entry is read whole: one a hand-built fragment left short of
    // a column has no setup to pair with.
    for (std::size_t p = 0; p < pieces.size(); ++p) {
        const auto entries = view(cfrag, pieces[p].chunk);
        const n2io::LengthType index = pieces[p].index;
        if (lacksKeyColumn(entries, index) || index >= entries.outputJointIds().length() ||
            index >= entries.blendWeights().length()) {
            return refused("pairs with an entry of the already-imported rig that lacks a column");
        }
        // A weight list is absent or parallel to the outputs; no import authors another.
        const n2io::LengthType weightLength = entries.blendWeights()[index].length();
        if (weightLength != 0u && weightLength != entries.outputJointIds()[index].length()) {
            return refused("pairs with an entry of the already-imported rig whose weight list is not parallel to its outputs");
        }
    }
    const bool recorded = !(stored[setup].head == n2io::PersistentId{});
    bool storedStated = false;
    const auto unstatedInput = [&unnumbered](const n2io::PersistentId& joint) { return unnumbered.inputs.count(joint) != 0u; };
    const auto unstatedOutput = [&unnumbered](const n2io::PersistentId& joint) { return unnumbered.outputs.count(joint) != 0u; };
    const auto storedInputs = view(cfrag, first.chunk).inputJointIds()[first.index];
    // The form is derived from the inputs: over a list holding a joint the
    // file does not state, the file states no form of the stored setup.
    const bool formStated = std::none_of(storedInputs.begin(), storedInputs.end(), unstatedInput);
    if (formStated && view(cfrag, first.chunk).forms()[first.index] != form) {
        return refused("states another form than the already-imported rig's");
    }
    if (!sameList<n2io::PersistentId>(storedInputs, inputs, unstatedInput)) {
        return refused("states another input list than the already-imported rig's");
    }
    bool sameOutputs = true;
    bool sameAxis = true;
    bool sameWeights = true;
    std::size_t next = 0;
    for (std::size_t p = 0; p < pieces.size(); ++p) {
        const auto entries = view(cfrag, pieces[p].chunk);
        const dna3::TwistAxis storedAxis = entries.axes()[pieces[p].index];
        sameAxis = sameAxis && (axis == dna3::TwistAxis::Invalid || storedAxis == dna3::TwistAxis::Invalid || storedAxis == axis);
        const auto row = entries.outputJointIds()[pieces[p].index];
        const auto storedWeights = entries.blendWeights()[pieces[p].index];
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            if (unstatedOutput(row[k])) {
                continue;
            }
            const std::size_t at = next++;
            sameOutputs = sameOutputs && at < outputs.size() && row[k] == outputs[at];
            if (k < storedWeights.length()) {
                const TWeight weight = storedWeights[k];
                storedStated = storedStated || !recorded || !sameWeight(weight, neutral);
                sameWeights = sameWeights && stated && at < weights.size() && sameWeight(weight, weights[at]);
            } else {
                sameWeights = false;
            }
        }
    }
    if (!sameOutputs || next != outputs.size()) {
        return refused("states another output list than the already-imported rig's");
    }
    if (!sameAxis) {
        return refused("states another axis than the already-imported rig's");
    }
    if (stated && storedStated && !sameWeights) {
        return refused("states another weight list than the already-imported rig's");
    }
    next = 0;
    for (std::size_t p = 0; p < pieces.size(); ++p) {
        auto entries = view(fragment, pieces[p].chunk);
        if (axis != dna3::TwistAxis::Invalid) {
            entries.axes()[pieces[p].index] = axis;
        }
        const auto storedOutputs = view(cfrag, pieces[p].chunk).outputJointIds()[pieces[p].index];
        const n2io::LengthType length = storedOutputs.length();
        // A stored list short of its outputs states no weight for the rest:
        // it takes the file's where it names an output the file states, the
        // neutral weight for each output the file does not; it stays as it
        // is otherwise.
        const bool fills = stated && view(cfrag, pieces[p].chunk).blendWeights()[pieces[p].index].length() != length &&
                           !std::all_of(storedOutputs.begin(), storedOutputs.end(), unstatedOutput);
        if (fills && !entries.blendWeights()[pieces[p].index].resize(length, n2io::Propagation::Off)) {
            std::fprintf(stderr, "%s: shaping a %s setup's weight list refused; the import refuses\n", importer, typeName);
            return false;
        }
        for (n2io::LengthType k = 0; k < length; ++k) {
            if (unstatedOutput(view(cfrag, pieces[p].chunk).outputJointIds()[pieces[p].index][k])) {
                if (fills) {
                    view(fragment, pieces[p].chunk).blendWeights()[pieces[p].index][k] = neutral;
                }
                continue;
            }
            const std::size_t at = next++;
            if (stated) {
                view(fragment, pieces[p].chunk).blendWeights()[pieces[p].index][k] = weights[at];
            }
        }
    }
    order.push_back(view(cfrag, first.chunk).ids()[first.index]);
    return true;
}

bool placeTwist(const char* importer,
                const char* format,
                dna3::Fragment& fragment,
                const pma::Vector<LegacySetup>& stored,
                const UnnumberedSetupJoints& unnumbered,
                const char* name,
                std::size_t nameLength,
                dna3::TwistAxis axis,
                const PidVec& inputsNamed,
                const PidVec& outputsNamed,
                const pma::Vector<dna3::TwistWeight>& weightsNamed,
                bool weightsStated,
                dna3::BlendType form,
                PidVec& order,
                Report& report,
                const pma::PolyAllocator<char>& alloc) {
    const bool weighted = weightsParallel("twist", order.size(), outputsNamed.size(), weightsNamed.size(), report);
    auto inputs = impl::makeVec<n2io::PersistentId>(alloc);
    auto outputs = impl::makeVec<n2io::PersistentId>(alloc);
    auto weights = impl::makeVec<dna3::TwistWeight>(alloc);
    keepResolved("twist", order.size(), inputsNamed, outputsNamed, weightsNamed, weighted, inputs, outputs, weights, report);
    if (!stored.empty()) {
        dna3::TwistWeight neutral;
        neutral.positive = kRDFBlendWeight;
        neutral.negative = kRDFBlendWeight;
        return pairSetup(importer,
                         format,
                         "twist",
                         fragment,
                         TwistsOf{},
                         stored,
                         unnumbered,
                         axis,
                         inputs,
                         outputs,
                         weights,
                         weighted && weightsStated,
                         neutral,
                         form,
                         order);
    }
    const auto owners = outputOwnerChunks(fragment, outputs, alloc);
    auto pieceOutputs = impl::makeVec<n2io::PersistentId>(alloc);
    auto pieceWeights = impl::makeVec<dna3::TwistWeight>(alloc);
    bool first = true;
    for (std::size_t k = 0; k <= outputs.size(); ++k) {
        const bool spanEnds = k == outputs.size() || (k != 0u && owners[k] != owners[k - 1u]);
        if (spanEnds && (k != 0u || outputs.empty())) {
            const std::uint32_t chunk = outputs.empty() ? 0u : owners[k - 1u];
            n2io::PersistentId id{};
            if (!authorTwist(fragment, chunk, name, nameLength, axis, inputs, pieceOutputs, pieceWeights, form, id)) {
                return false;
            }
            if (first) {
                order.push_back(id);
                first = false;
            }
            pieceOutputs.clear();
            pieceWeights.clear();
        }
        if (k < outputs.size()) {
            pieceOutputs.push_back(outputs[k]);
            if (weighted) {
                pieceWeights.push_back(weights[k]);
            }
        }
    }
    return true;
}

bool placeSwing(const char* importer,
                const char* format,
                dna3::Fragment& fragment,
                const pma::Vector<LegacySetup>& stored,
                const UnnumberedSetupJoints& unnumbered,
                const char* name,
                std::size_t nameLength,
                dna3::TwistAxis axis,
                const PidVec& inputsNamed,
                const PidVec& outputsNamed,
                const pma::Vector<float>& weightsNamed,
                bool weightsStated,
                dna3::BlendType form,
                PidVec& order,
                Report& report,
                const pma::PolyAllocator<char>& alloc) {
    const bool weighted = weightsParallel("swing", order.size(), outputsNamed.size(), weightsNamed.size(), report);
    auto inputs = impl::makeVec<n2io::PersistentId>(alloc);
    auto outputs = impl::makeVec<n2io::PersistentId>(alloc);
    auto weights = impl::makeVec<float>(alloc);
    keepResolved("swing", order.size(), inputsNamed, outputsNamed, weightsNamed, weighted, inputs, outputs, weights, report);
    if (!stored.empty()) {
        return pairSetup(importer,
                         format,
                         "swing",
                         fragment,
                         SwingsOf{},
                         stored,
                         unnumbered,
                         axis,
                         inputs,
                         outputs,
                         weights,
                         weighted && weightsStated,
                         kRDFBlendWeight,
                         form,
                         order);
    }
    const auto owners = outputOwnerChunks(fragment, outputs, alloc);
    auto pieceOutputs = impl::makeVec<n2io::PersistentId>(alloc);
    auto pieceWeights = impl::makeVec<float>(alloc);
    bool first = true;
    for (std::size_t k = 0; k <= outputs.size(); ++k) {
        const bool spanEnds = k == outputs.size() || (k != 0u && owners[k] != owners[k - 1u]);
        if (spanEnds && (k != 0u || outputs.empty())) {
            const std::uint32_t chunk = outputs.empty() ? 0u : owners[k - 1u];
            n2io::PersistentId id{};
            if (!authorSwing(fragment, chunk, name, nameLength, axis, inputs, pieceOutputs, pieceWeights, form, id)) {
                return false;
            }
            if (first) {
                order.push_back(id);
                first = false;
            }
            pieceOutputs.clear();
            pieceWeights.clear();
        }
        if (k < outputs.size()) {
            pieceOutputs.push_back(outputs[k]);
            if (weighted) {
                pieceWeights.push_back(weights[k]);
            }
        }
    }
    return true;
}

static bool sameIds(const n2io::Buffer<const n2io::PersistentId>& a, const n2io::Buffer<const n2io::PersistentId>& b) {
    if (a.length() != b.length()) {
        return false;
    }
    for (n2io::LengthType k = 0; k < a.length(); ++k) {
        if (!(a[k] == b[k])) {
            return false;
        }
    }
    return true;
}

// Two entries state one setup: the columns a setup is told by hold the same
// at both.
template<class TEntries>
static bool sameSetupKey(const TEntries& va, n2io::LengthType a, const TEntries& vb, n2io::LengthType b) {
    const n2io::Buffer<const char> unnamed{};
    const n2io::Buffer<const n2io::PersistentId> uninput{};
    return entryAt(va.axes(), a, dna3::TwistAxis::Invalid) == entryAt(vb.axes(), b, dna3::TwistAxis::Invalid) &&
           entryAt(va.forms(), a, dna3::BlendType::Invalid) == entryAt(vb.forms(), b, dna3::BlendType::Invalid) &&
           sameText(entryAt(va.names(), a, unnamed), entryAt(vb.names(), b, unnamed)) &&
           sameIds(entryAt(va.inputJointIds(), a, uninput), entryAt(vb.inputJointIds(), b, uninput));
}

template<class ViewFn>
static pma::Vector<LegacySetup> legacySetupsOf(const dna3::Fragment& fragment,
                                               Format format,
                                               ViewFn view,
                                               ShortSetupKey shortKey,
                                               const pma::PolyAllocator<char>& alloc) {
    const auto sameSetup = [&](const TwistSwingEntry& a, const TwistSwingEntry& b) -> bool {
        const auto va = view(fragment, a.chunk);
        const auto vb = view(fragment, b.chunk);
        return (shortKey == ShortSetupKey::ComparedSetup && (lacksKeyColumn(va, a.index) || lacksKeyColumn(vb, b.index))) ||
               sameSetupKey(va, a.index, vb, b.index);
    };
    const std::uint32_t chunks = fragment.unitIdSpan();
    auto recorded = impl::makeVec<n2io::PersistentId>(alloc);
    if (!tryReadFormatOrder(fragment, format, view.type(), recorded)) {
        tryReadFormatOrder(fragment, format == Format::DNA ? Format::RDF : Format::DNA, view.type(), recorded);
    }
    const std::size_t unrecorded = recorded.size();
    // Every entry with its recorded rank (`unrecorded` when the order does
    // not name it).
    auto entries = impl::makeVec<TwistSwingEntry>(alloc);
    auto ranks = impl::makeVec<std::size_t>(alloc);
    auto ordinals = impl::makeVec<std::uint32_t>(alloc);
    auto resident = impl::makeVec<std::uint8_t>(alloc);
    resident.assign(recorded.size(), 0u);
    for (std::uint32_t L = 0; L < chunks; ++L) {
        const auto ids = view(fragment, L).ids();
        for (n2io::LengthType i = 0; i < ids.length(); ++i) {
            const auto it = std::find(recorded.begin(), recorded.end(), ids[i]);
            entries.push_back(TwistSwingEntry{L, i});
            ranks.push_back(it != recorded.end() ? static_cast<std::size_t>(it - recorded.begin()) : unrecorded);
            ordinals.push_back(ids[i].ordinal());
            if (it != recorded.end()) {
                resident[static_cast<std::size_t>(it - recorded.begin())] = 1u;
            }
        }
    }
    // The ranks of the heads the fragment does not hold, in assignment order.
    auto dropped = impl::makeVec<std::size_t>(alloc);
    for (std::size_t r = 0; r < recorded.size(); ++r) {
        if (resident[r] == 0u && !(recorded[r] == n2io::PersistentId{})) {
            dropped.push_back(r);
        }
    }
    std::sort(dropped.begin(), dropped.end(), [&recorded](std::size_t a, std::size_t b) {
        return recorded[a].ordinal() != recorded[b].ordinal() ? recorded[a].ordinal() < recorded[b].ordinal() : a < b;
    });
    auto byOrdinal = impl::makeVec<std::size_t>(alloc);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        byOrdinal.push_back(i);
    }
    std::stable_sort(byOrdinal.begin(), byOrdinal.end(), [&ordinals](std::size_t a, std::size_t b) {
        return ordinals[a] < ordinals[b];
    });
    auto groups = impl::makeVec<pma::Vector<TwistSwingEntry>>(alloc);
    auto groupRanks = impl::makeVec<std::size_t>(alloc);
    auto groupOrdinals = impl::makeVec<std::uint32_t>(alloc);
    std::size_t droppedBefore = 0;
    for (std::size_t p = 0; p < byOrdinal.size(); ++p) {
        const std::size_t i = byOrdinal[p];
        std::size_t rank = ranks[i];
        while (droppedBefore < dropped.size() && recorded[dropped[droppedBefore]].ordinal() < ordinals[i]) {
            ++droppedBefore;
        }
        if (rank == unrecorded) {
            const bool headBetween =
                droppedBefore != 0u && (p == 0u || ordinals[byOrdinal[p - 1u]] < recorded[dropped[droppedBefore - 1u]].ordinal());
            if (headBetween) {
                rank = dropped[droppedBefore - 1u];
            } else if (!groups.empty() && groupRanks.back() != unrecorded && sameSetup(groups.back().front(), entries[i])) {
                groups.back().push_back(entries[i]);
                continue;
            }
        }
        groups.push_back(impl::makeVec<TwistSwingEntry>(alloc));
        groups.back().push_back(entries[i]);
        groupRanks.push_back(rank);
        groupOrdinals.push_back(ordinals[i]);
    }
    auto order = impl::makeVec<std::size_t>(alloc);
    for (std::size_t g = 0; g < groups.size(); ++g) {
        order.push_back(g);
    }
    std::stable_sort(order.begin(), order.end(), [&groupRanks, &groupOrdinals, unrecorded](std::size_t a, std::size_t b) {
        if (groupRanks[a] != groupRanks[b]) {
            return groupRanks[a] < groupRanks[b];
        }
        return groupRanks[a] == unrecorded && groupOrdinals[a] < groupOrdinals[b];
    });
    auto sorted = impl::makeVec<LegacySetup>(alloc);
    for (std::size_t g = 0; g < order.size(); ++g) {
        const std::size_t rank = groupRanks[order[g]];
        sorted.push_back(LegacySetup{std::move(groups[order[g]]), rank != unrecorded ? recorded[rank] : n2io::PersistentId{}});
    }
    return sorted;
}

pma::Vector<LegacySetup> legacyTwistSetups(const dna3::Fragment& fragment,
                                           Format format,
                                           ShortSetupKey shortKey,
                                           const pma::PolyAllocator<char>& alloc) {
    return legacySetupsOf(fragment, format, TwistsOf{}, shortKey, alloc);
}

pma::Vector<LegacySetup> legacySwingSetups(const dna3::Fragment& fragment,
                                           Format format,
                                           ShortSetupKey shortKey,
                                           const pma::PolyAllocator<char>& alloc) {
    return legacySetupsOf(fragment, format, SwingsOf{}, shortKey, alloc);
}

bool twistSwingPairingGate(const char* importer,
                           const char* label,
                           const dna3::Fragment& fragment,
                           Format format,
                           std::uint16_t numTwists,
                           std::uint16_t numSwings,
                           const pma::PolyAllocator<char>& alloc) {
    if (numTwists == 0u && numSwings == 0u) {
        return true;
    }
    const std::size_t twists = legacyTwistSetups(fragment, format, ShortSetupKey::ComparedSetup, alloc).size();
    const std::size_t swings = legacySwingSetups(fragment, format, ShortSetupKey::ComparedSetup, alloc).size();
    if ((twists == 0u && swings == 0u) || (twists == numTwists && swings == numSwings)) {
        return true;
    }
    const bool twist = twists != numTwists;
    std::fprintf(stderr,
                 "%s: merge aborted - %s states %u %s setup(s) and the already-imported rig %zu; the pair is not a lossless "
                 "match\n",
                 importer,
                 label,
                 static_cast<unsigned>(twist ? numTwists : numSwings),
                 twist ? "twist" : "swing",
                 twist ? twists : swings);
    return false;
}

UnnumberedSetupJoints unnumberedSetupJoints(const dna3::Fragment& fragment,
                                            Format format,
                                            const pma::PolyAllocator<char>& alloc) {
    const n2io::ObjectType joint[] = {dna3::objects::Joint};
    UnnumberedSetupJoints out{impl::makeHashed<impl::PidIndexMap>(alloc), unnumberedObjects(fragment, format, joint, alloc)};
    if (format != Format::DNA) {
        return out;
    }
    const auto controlNames = unnumberedRawControlNames(fragment, alloc);
    if (controlNames.empty()) {
        return out;
    }
    const auto jointNames = legacyJointNames(fragment, alloc);
    const auto controlNameToIdx = legacyRawControlIndexOf(legacyRawControls(fragment, alloc), alloc);
    const auto addInputs = [&](n2io::Buffer<const n2io::PersistentId> row) {
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            const n2io::PersistentId one[] = {row[k]};
            impl::DroppedIndices dropped;
            rebuildJointRotationControlIndices(one, jointNames, controlNameToIdx, &controlNames, &dropped);
            if (dropped.numIndices != 0u) {
                const std::uint32_t none = 0u;
                out.inputs.emplace(one[0], none);
            }
        }
    };
    for (std::uint32_t chunk = 0; chunk < fragment.unitIdSpan(); ++chunk) {
        const auto twists = fragment.twists(chunk).inputJointIds();
        for (n2io::LengthType i = 0; i < twists.length(); ++i) {
            addInputs(twists[i]);
        }
        const auto swings = fragment.swings(chunk).inputJointIds();
        for (n2io::LengthType i = 0; i < swings.length(); ++i) {
            addInputs(swings[i]);
        }
    }
    return out;
}

bool dnaTwistSwingBehaviorToDNA3(const dna::TwistSwingBehaviorReader& reader,
                                 const dna::DefinitionReader& defReader,
                                 dna3::Fragment& fragment,
                                 Report& report,
                                 const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH

    // Read-only lookups go through the const view: the mutable typed accessors
    // auto-create units, stranding empty units at every queried LOD.
    const dna3::Fragment& cfrag = fragment;
    if (reader.getTwistCount() == 0u && reader.getSwingCount() == 0u) {
        return true;
    }
    // DNA joint index -> PID through the pairing every import pass uses.
    const auto jointGtoPid = resolveExistingPids(
        cfrag,
        Format::DNA,
        dna3::objects::Joint,
        [&](std::uint32_t L) { return cfrag.joints(L); },
        defReader.getJointCount(),
        [&](std::uint16_t i) { return defReader.getJointName(i); },
        alloc);

    // Twist/swing inputs are stored RDF-native (joint PIDs); DNA gives
    // rotation-channel raw controls, so recover the joint by name.
    const auto drivers = buildControlDrivers(cfrag, alloc);
    const auto jointNames = legacyJointNames(cfrag, alloc);
    const auto controlNameToIdx = legacyRawControlIndexOf(legacyRawControls(cfrag, alloc), alloc);
    const auto unnumbered = unnumberedSetupJoints(cfrag, Format::DNA, alloc);
    // Collapse input-control list to distinct driving joints, first-appearance
    // order; a control that drives no joint of the rig is dropped under one
    // Loss entry per setup, and so is a list of resolved controls other than
    // the one the export rebuilds from the joints - its order and its choice
    // of channels are not stored.
    auto collectInputJoints = [&](const char* kind, std::size_t setup, const av::ConstArrayView<std::uint16_t>& in) {
        auto out = impl::makeVec<n2io::PersistentId>(alloc);
        auto resolved = impl::makeVec<std::uint16_t>(alloc);
        impl::DroppedIndices dropped;
        for (std::size_t k = 0; k < in.size(); ++k) {
            const std::uint16_t ci = in[k];
            const n2io::PersistentId pid = (ci < drivers.size()) ? drivers[ci].joint : n2io::PersistentId{};
            if (pid == n2io::PersistentId{}) {
                dropped.add(k);
                continue;
            }
            resolved.push_back(ci);
            if (std::find(out.begin(), out.end(), pid) == out.end())
                out.push_back(pid);
        }
        impl::reportUnresolvedMembers(report, kind, setup, "input controls", dropped, "");
        if (resolved != rebuildJointRotationControlIndices(out, jointNames, controlNameToIdx)) {
            char note[224];
            std::snprintf(note,
                          sizeof(note),
                          "%s %zu: its input controls are not the list the export rebuilds from the joints they drive, each "
                          "joint's first complete rotation spelling in channel order; the stated list is dropped",
                          kind,
                          setup);
            addNote(report, Report::Code::TwistSwingInputControlsStatedOtherwise, note);
        }
        return out;
    };
    auto collectOutputJoints = [&](const av::ConstArrayView<std::uint16_t>& out) {
        auto pids = impl::makeVec<n2io::PersistentId>(alloc);
        for (std::size_t k = 0; k < out.size(); ++k) {
            pids.push_back((out[k] < jointGtoPid.size()) ? jointGtoPid[out[k]] : n2io::PersistentId{});
        }
        return pids;
    };

    const std::uint16_t numTwists = reader.getTwistCount();
    if (numTwists > 0u) {
        const auto stored = legacyTwistSetups(cfrag, Format::DNA, ShortSetupKey::ComparedSetup, alloc);
        auto order = impl::makeVec<n2io::PersistentId>(alloc);
        for (std::uint16_t i = 0; i < numTwists; ++i) {
            const auto in = reader.getTwistInputControlIndices(i);
            // Legacy RigLogic applies a twist as CounterRotation when a swing
            // setup shares its input quad (the same control indices in the
            // same order) and as Direct otherwise; the form states that rule's
            // outcome.
            bool shared = false;
            for (std::uint16_t s = 0; s < reader.getSwingCount() && in.size() != 0u && !shared; ++s) {
                const auto swingIn = reader.getSwingInputControlIndices(s);
                shared = swingIn == in;
            }
            // Legacy DNA holds one weight per output: the same fraction for either sign.
            const auto w = reader.getTwistBlendWeights(i);
            auto weights = impl::makeVec<dna3::TwistWeight>(alloc);
            for (std::size_t k = 0; k < w.size(); ++k) {
                dna3::TwistWeight weight;
                weight.positive = w[k];
                weight.negative = w[k];
                weights.push_back(weight);
            }
            if (!placeTwist("importDNABytes",
                            "DNA",
                            fragment,
                            stored,
                            unnumbered,
                            "",
                            0u,
                            twistAxisToDNA3(reader.getTwistSetupTwistAxis(i)),
                            collectInputJoints("twist", i, in),
                            collectOutputJoints(reader.getTwistOutputJointIndices(i)),
                            weights,
                            true,
                            shared ? dna3::BlendType::CounterRotation : dna3::BlendType::Direct,
                            order,
                            report,
                            alloc)) {
                return false;
            }
        }
        if (recordFormatOrder(fragment, Format::DNA, dna3::objects::Twist, order) == n2io::kInvalidSlot) {
            return passRefused("dnaTwistSwingBehaviorToDNA3", "recording DNA's twist order");
        }
    }

    const std::uint16_t numSwings = reader.getSwingCount();
    if (numSwings > 0u) {
        const auto stored = legacySwingSetups(cfrag, Format::DNA, ShortSetupKey::ComparedSetup, alloc);
        auto order = impl::makeVec<n2io::PersistentId>(alloc);
        for (std::uint16_t i = 0; i < numSwings; ++i) {
            const auto w = reader.getSwingBlendWeights(i);
            auto weights = impl::makeVec<float>(alloc);
            weights.assign(w.begin(), w.end());
            if (!placeSwing("importDNABytes",
                            "DNA",
                            fragment,
                            stored,
                            unnumbered,
                            "",
                            0u,
                            twistAxisToDNA3(reader.getSwingSetupTwistAxis(i)),
                            collectInputJoints("swing", i, reader.getSwingInputControlIndices(i)),
                            collectOutputJoints(reader.getSwingOutputJointIndices(i)),
                            weights,
                            true,
                            dna3::BlendType::CounterRotation,
                            order,
                            report,
                            alloc)) {
                return false;
            }
        }
        if (recordFormatOrder(fragment, Format::DNA, dna3::objects::Swing, order) == n2io::kInvalidSlot) {
            return passRefused("dnaTwistSwingBehaviorToDNA3", "recording DNA's swing order");
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
    return true;
}

const char* blendFormName(dna3::BlendType form) {
    switch (form) {
    case dna3::BlendType::CounterRotation:
        return "CounterRotation";
    case dna3::BlendType::Direct:
        return "Direct";
    case dna3::BlendType::Invalid:
    default:
        return "Invalid";
    }
}

bool dna3TwistSwingBehaviorToDNA(const dna3::Fragment& fragment,
                                 dna::TwistSwingBehaviorWriter& writer,
                                 Report& report,
                                 DNALayersWritten& written,
                                 const pma::PolyAllocator<char>& alloc) {
    // Output joint PIDs -> DNA joint indices through the recorded DNA
    // enumeration; input joint PIDs -> rotation-channel raw controls rebuilt
    // by legacy name in the legacy numbering.
    const auto jointNames = legacyJointNames(fragment, alloc);
    const auto rawControls = legacyRawControls(fragment, alloc);
    const auto controlNameToIdx = legacyRawControlIndexOf(rawControls, alloc);
    // An input joint whose rotation channels name a raw control DNA's list
    // does not number is dropped.
    const auto unnumberedControls = unnumberedRawControlNames(fragment, alloc);
    // An output joint DNA's list does not number - a null one, one past the
    // units the export writes - is dropped with its weight.
    const auto jointIdxOf = pidToFormatIdx(jointOrderOf(fragment, Format::DNA, alloc), alloc);
    const std::uint32_t chunks = fragment.unitIdSpan();
    // The rule legacy RigLogic applies: a swing whose rebuilt control quad
    // equals the twist's, index for index; an empty quad shares nothing. The
    // quads are the ones the file states.
    const auto sharesSwingQuad = [&](const n2io::Buffer<const n2io::PersistentId>& twistInputs) {
        const auto twistControls =
            rebuildJointRotationControlIndices(twistInputs, jointNames, controlNameToIdx, &unnumberedControls);
        if (twistControls.empty()) {
            return false;
        }
        for (std::uint32_t L = 0; L < chunks; ++L) {
            const auto swingInputs = fragment.swings(L).inputJointIds();
            for (n2io::LengthType s = 0; s < swingInputs.length(); ++s) {
                const auto swingControls =
                    rebuildJointRotationControlIndices(swingInputs[s], jointNames, controlNameToIdx, &unnumberedControls);
                if (swingControls.size() == twistControls.size() &&
                    std::equal(twistControls.begin(), twistControls.end(), swingControls.begin())) {
                    return true;
                }
            }
        }
        return false;
    };

    // Twists: one legacy setup per recorded group, its pieces' outputs re-joined.
    {
        const auto setups = legacyTwistSetups(fragment, Format::DNA, ShortSetupKey::NoEntry, alloc);
        impl::sizeLegacyTable<std::uint16_t>(setups.size(),
                                             [&](std::uint16_t last) { writer.setTwistInputControlIndices(last, nullptr, 0u); });
        for (std::size_t s = 0; s < setups.size(); ++s) {
            const auto& pieces = setups[s].pieces;
            const std::uint16_t index = static_cast<std::uint16_t>(s);
            const auto first = fragment.twists(pieces[0].chunk);
            auto outputs = impl::makeVec<std::uint16_t>(alloc);
            auto weights = impl::makeVec<float>(alloc);
            impl::DroppedIndices unresolved;
            std::uint32_t position = 0;  // the output's place in the setup, unresolved ones counted
            for (std::size_t p = 0; p < pieces.size(); ++p) {
                const auto view = fragment.twists(pieces[p].chunk);
                const auto pieceOutputs =
                    entryAt(view.outputJointIds(), pieces[p].index, n2io::Buffer<const n2io::PersistentId>{});
                const auto pieceWeights = entryAt(view.blendWeights(), pieces[p].index, n2io::Buffer<const dna3::TwistWeight>{});
                // Outputs and weights walk together: an unresolved output
                // takes its weight with it. Legacy DNA holds one weight per
                // output: a weight that differs per sign has no legacy
                // spelling (a NaN the import wrote to both signs is one weight).
                for (std::uint32_t k = 0; k < pieceOutputs.length(); ++k) {
                    const std::uint32_t at = position++;
                    const auto joint = jointIdxOf.find(pieceOutputs[k]);
                    if (joint == jointIdxOf.end()) {
                        unresolved.add(at);
                        continue;
                    }
                    outputs.push_back(joint->second);
                    if (k >= pieceWeights.length()) {
                        continue;
                    }
                    const dna3::TwistWeight weight = pieceWeights[k];
                    if (weight.positive != weight.negative && !(std::isnan(weight.positive) && std::isnan(weight.negative))) {
                        std::fprintf(stderr,
                                     "exportDNAStream: twist %u output %u retains positive %g / negative %g of "
                                     "the driver's twist; legacy DNA holds one weight per output, so the fragment cannot be "
                                     "expressed as legacy DNA\n",
                                     static_cast<unsigned>(index),
                                     static_cast<unsigned>(at),
                                     static_cast<double>(weight.positive),
                                     static_cast<double>(weight.negative));
                        return false;
                    }
                    weights.push_back(weight.positive);
                }
            }
            // A setup with fewer weights than outputs (an absent or short row)
            // has no legacy spelling either.
            if (weights.size() != outputs.size()) {
                std::fprintf(stderr,
                             "exportDNAStream: twist %u lists %u output joints but %u blend weights; legacy "
                             "DNA pairs one weight per output, so the fragment cannot be expressed as legacy DNA\n",
                             static_cast<unsigned>(index),
                             static_cast<unsigned>(outputs.size()),
                             static_cast<unsigned>(weights.size()));
                return false;
            }
            impl::reportUnresolvedMembers(report,
                                          "twist",
                                          index,
                                          "output joints",
                                          unresolved,
                                          " with their weights",
                                          Report::Code::ReferencesNameNoExportedObject);
            const auto inputs = entryAt(first.inputJointIds(), pieces[0].index, n2io::Buffer<const n2io::PersistentId>{});
            const dna3::BlendType derived = sharesSwingQuad(inputs) ? dna3::BlendType::CounterRotation : dna3::BlendType::Direct;
            const dna3::BlendType stored = entryAt(first.forms(), pieces[0].index, dna3::BlendType::Invalid);
            if (stored != derived) {
                char note[200];
                std::snprintf(note,
                              sizeof(note),
                              "twist %u: form %s; legacy DNA holds no form and re-derives %s from swing-quad sharing, so the "
                              "stored form is dropped",
                              static_cast<unsigned>(index),
                              blendFormName(stored),
                              blendFormName(derived));
                addNote(report, Report::Code::TwistSwingFormNotConsumerForm, note);
            }
            writer.setTwistSetupTwistAxis(index,
                                          twistAxisFromDNA3(entryAt(first.axes(), pieces[0].index, dna3::TwistAxis::Invalid)));
            impl::DroppedIndices unnumberedInputs;
            const auto controls =
                rebuildJointRotationControlIndices(inputs, jointNames, controlNameToIdx, &unnumberedControls, &unnumberedInputs);
            impl::reportUnresolvedMembers(report,
                                          "twist",
                                          index,
                                          "input joints",
                                          unnumberedInputs,
                                          " with their controls",
                                          Report::Code::ReferencesNameNoExportedObject);
            writer.setTwistInputControlIndices(index, controls.data(), static_cast<std::uint16_t>(controls.size()));
            writer.setTwistOutputJointIndices(index, outputs.data(), static_cast<std::uint16_t>(outputs.size()));
            writer.setTwistBlendWeights(index, weights.data(), static_cast<std::uint16_t>(weights.size()));
            written.twistSwingBehavior = true;
        }
    }

    // Swings, likewise.
    {
        const auto setups = legacySwingSetups(fragment, Format::DNA, ShortSetupKey::NoEntry, alloc);
        impl::sizeLegacyTable<std::uint16_t>(setups.size(),
                                             [&](std::uint16_t last) { writer.setSwingInputControlIndices(last, nullptr, 0u); });
        for (std::size_t s = 0; s < setups.size(); ++s) {
            const auto& pieces = setups[s].pieces;
            const std::uint16_t index = static_cast<std::uint16_t>(s);
            const auto first = fragment.swings(pieces[0].chunk);
            auto outputs = impl::makeVec<std::uint16_t>(alloc);
            auto weights = impl::makeVec<float>(alloc);
            impl::DroppedIndices unresolved;
            std::uint32_t position = 0;  // the output's place in the setup, unresolved ones counted
            for (std::size_t p = 0; p < pieces.size(); ++p) {
                const auto view = fragment.swings(pieces[p].chunk);
                const auto pieceOutputs =
                    entryAt(view.outputJointIds(), pieces[p].index, n2io::Buffer<const n2io::PersistentId>{});
                const auto pieceWeights = entryAt(view.blendWeights(), pieces[p].index, n2io::Buffer<const float>{});
                for (std::uint32_t k = 0; k < pieceOutputs.length(); ++k) {
                    const std::uint32_t at = position++;
                    const auto joint = jointIdxOf.find(pieceOutputs[k]);
                    if (joint == jointIdxOf.end()) {
                        unresolved.add(at);
                        continue;
                    }
                    outputs.push_back(joint->second);
                    if (k < pieceWeights.length()) {
                        weights.push_back(pieceWeights[k]);
                    }
                }
            }
            if (weights.size() != outputs.size()) {
                std::fprintf(stderr,
                             "exportDNAStream: swing %u lists %u output joints but %u blend weights; legacy "
                             "DNA pairs one weight per output, so the fragment cannot be expressed as legacy DNA\n",
                             static_cast<unsigned>(index),
                             static_cast<unsigned>(outputs.size()),
                             static_cast<unsigned>(weights.size()));
                return false;
            }
            impl::reportUnresolvedMembers(report,
                                          "swing",
                                          index,
                                          "output joints",
                                          unresolved,
                                          " with their weights",
                                          Report::Code::ReferencesNameNoExportedObject);
            const dna3::BlendType stored = entryAt(first.forms(), pieces[0].index, dna3::BlendType::Invalid);
            if (stored != dna3::BlendType::CounterRotation) {
                char note[200];
                std::snprintf(note,
                              sizeof(note),
                              "swing %u: form %s; legacy DNA holds no form and applies CounterRotation, so the stored form is "
                              "dropped",
                              static_cast<unsigned>(index),
                              blendFormName(stored));
                addNote(report, Report::Code::TwistSwingFormNotConsumerForm, note);
            }
            writer.setSwingSetupTwistAxis(index,
                                          twistAxisFromDNA3(entryAt(first.axes(), pieces[0].index, dna3::TwistAxis::Invalid)));
            impl::DroppedIndices unnumberedInputs;
            const auto controls = rebuildJointRotationControlIndices(
                entryAt(first.inputJointIds(), pieces[0].index, n2io::Buffer<const n2io::PersistentId>{}),
                jointNames,
                controlNameToIdx,
                &unnumberedControls,
                &unnumberedInputs);
            impl::reportUnresolvedMembers(report,
                                          "swing",
                                          index,
                                          "input joints",
                                          unnumberedInputs,
                                          " with their controls",
                                          Report::Code::ReferencesNameNoExportedObject);
            writer.setSwingInputControlIndices(index, controls.data(), static_cast<std::uint16_t>(controls.size()));
            writer.setSwingOutputJointIndices(index, outputs.data(), static_cast<std::uint16_t>(outputs.size()));
            writer.setSwingBlendWeights(index, weights.data(), static_cast<std::uint16_t>(weights.size()));
            written.twistSwingBehavior = true;
        }
    }
    return true;
}

}  // namespace dna3tools
