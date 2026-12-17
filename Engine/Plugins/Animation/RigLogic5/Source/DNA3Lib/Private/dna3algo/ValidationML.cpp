// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationML.h"

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/Selection.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/types/Objects.h>
#include <dna3/views/MLControlScatterProxy.h>
#include <dna3/views/MLControlScatters.h>
#include <dna3/views/MLGatherProxy.h>
#include <dna3/views/MLGathers.h>
#include <dna3/views/MLNetworkLayerProxy.h>
#include <dna3/views/MLNetworkProxy.h>
#include <dna3/views/MLNetworks.h>
#include <dna3/views/MLOperations.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MLTransformScatters.h>
#include <dna3/views/MLWeightedSumProxy.h>
#include <dna3/views/MLWeightedSums.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <tdm/BasisMap.h>
#include <tdm/Types.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

// Op -> the graph its `mlGraphIds` cell names (null cells absent).
PidToPid collectOperationGraphs(const Context& ctx) {
    auto graphs = impl::makeHashed<PidToPid>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            const auto operations = f.mlOperations(unitId);
            const auto ids = operations.ids();
            const auto owners = operations.mlGraphIds();
            const auto numEntries = ids.length() < owners.length() ? ids.length() : owners.length();
            for (LengthType i = 0; i < numEntries; ++i) {
                if (!isNull(ids[i]) && !isNull(owners[i])) {
                    graphs.emplace(ids[i], owners[i]);
                }
            }
        }
    }
    return graphs;
}

}  // namespace

const PidToPid& Context::operationGraphs() const {
    return cachedOperationGraphs.fill(*this, &collectOperationGraphs);
}

namespace {

bool typeKnown(dna3::MLOperationType type) {
    switch (type) {
    case dna3::MLOperationType::Network:
    case dna3::MLOperationType::Gather:
    case dna3::MLOperationType::WeightedSum:
    case dna3::MLOperationType::ControlScatter:
    case dna3::MLOperationType::TransformScatter:
        return true;
    case dna3::MLOperationType::Invalid:
        break;
    }
    return false;
}

}  // namespace

void checkMLOperations(const Context& ctx, Reporter& reporter) {
    const bool values = ctx.config.selects(IssueType::Values);
    const bool graphs = ctx.config.selects(IssueType::Graphs);
    auto seeds = impl::makeVec<PersistentId>(ctx.alloc);
    auto edges = impl::makeHashed<AdjacencyMap>(ctx.alloc);
    auto known = impl::makeHashed<PidSet>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && graphs; ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            insertIds(known, f.mlOperations(unitId).ids());
        }
    }
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            const bool unitChecked = unitAdmitted(ctx, ctx.frames[fx], dna3::units::mlOperationIdTable, unitId);
            const auto operations = f.mlOperations(unitId);
            const auto ids = operations.ids();
            const auto types = operations.types();
            const auto dependencies = operations.dependencyOperationIds();
            const auto length = ids.length();
            for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
                if (isNull(ids[i])) {
                    continue;
                }
                const bool checked = unitChecked && objectAdmitted(ctx, ids[i]);
                if (values && checked && !typeKnown(i < types.length() ? types[i] : dna3::MLOperationType::Invalid)) {
                    Issue issue = makeIssue(IssueCode::MLOperationTypeInvalid, unitId, "types");
                    issue.object = ids[i];
                    issue.index = i;
                    reporter.report(issue);
                }
                if (!graphs) {
                    continue;
                }
                seeds.push_back(ids[i]);
                if (i >= dependencies.length()) {
                    continue;
                }
                const PidToPid& graphOf = ctx.operationGraphs();
                const auto graph = graphOf.find(ids[i]);
                const auto list = dependencies[i];
                const auto numLists = list.length();
                for (LengthType k = 0; k < numLists && reporter.keepWalking(); ++k) {
                    if (known.count(list[k]) == 0u) {
                        continue;
                    }
                    edges[ids[i]].push_back(list[k]);
                    const auto dependencyGraph = graphOf.find(list[k]);
                    if (!checked || graph == graphOf.end() || dependencyGraph == graphOf.end() ||
                        graph->second == dependencyGraph->second) {
                        continue;
                    }
                    Issue issue = makeIssue(IssueCode::MLOperationDependencyOutsideGraph, unitId, "dependencyOperationIds");
                    issue.object = ids[i];
                    issue.reference = list[k];
                    issue.index = i;
                    issue.subIndex = k;
                    reporter.report(issue);
                }
            }
        }
    }
    if (graphs) {
        detectCycles(reporter, seeds, edges, IssueCode::MLOperationDependencyCycle, "dependencyOperationIds", ctx.alloc);
    }
}

namespace {

void insertSlots(PidMap& slots, n2io::Buffer<const PersistentId> ids, std::uint32_t frame, std::uint32_t unitId) {
    const auto length = ids.length();
    for (LengthType s = 0; s < length; ++s) {
        if (!isNull(ids[s])) {
            const ObjectSlot slot{frame, unitId, s};
            slots.emplace(ids[s], slot);
        }
    }
}

// A row whose operation sits in the row's own chunk.
bool colocated(const PidMap& operations, PersistentId owner, std::uint32_t frame, std::uint32_t unitId) {
    const auto op = operations.find(owner);
    return op != operations.end() && op->second.frame == frame && op->second.unitId == unitId;
}

template<class TRows>
void insertRows(PidMap& rows, const PidMap& operations, TRows entries, std::uint32_t frame, std::uint32_t unitId) {
    const auto length = entries.length();
    for (LengthType s = 0; s < length; ++s) {
        const PersistentId owner = entries[s].mlOperationId();
        if (colocated(operations, owner, frame, unitId)) {
            const ObjectSlot slot{frame, unitId, s};
            rows.emplace(owner, slot);
        }
    }
}

MLIndex collectMLIndex(const Context& ctx) {
    MLIndex index{impl::makeHashed<PidMap>(ctx.alloc),
                  impl::makeHashed<PidMap>(ctx.alloc),
                  impl::makeHashed<PidMap>(ctx.alloc),
                  impl::makeHashed<PidMap>(ctx.alloc),
                  impl::makeHashed<PidMap>(ctx.alloc),
                  impl::makeHashed<PidMap>(ctx.alloc)};
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        const auto frame = static_cast<std::uint32_t>(fx);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            insertSlots(index.operations, f.mlOperations(unitId).ids(), frame, unitId);
        }
    }
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        const auto frame = static_cast<std::uint32_t>(fx);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            insertRows(index.networks, index.operations, f.mlNetworks(unitId).networks(), frame, unitId);
            insertRows(index.gathers, index.operations, f.mlGathers(unitId).gathers(), frame, unitId);
            insertRows(index.weightedSums, index.operations, f.mlWeightedSums(unitId).weightedSums(), frame, unitId);
            insertRows(index.controlScatters, index.operations, f.mlControlScatters(unitId).controlScatters(), frame, unitId);
            insertRows(index.transformScatters,
                       index.operations,
                       f.mlTransformScatters(unitId).transformScatters(),
                       frame,
                       unitId);
        }
    }
    return index;
}

}  // namespace

const MLIndex& Context::mlIndex() const {
    return cachedMLIndex.fill(*this, &collectMLIndex);
}

namespace {

// The rows of the unit an op's type selects; null for an unknown type.
const PidMap* configurationsOf(const MLIndex& index, dna3::MLOperationType type) {
    switch (type) {
    case dna3::MLOperationType::Network:
        return &index.networks;
    case dna3::MLOperationType::Gather:
        return &index.gathers;
    case dna3::MLOperationType::WeightedSum:
        return &index.weightedSums;
    case dna3::MLOperationType::ControlScatter:
        return &index.controlScatters;
    case dna3::MLOperationType::TransformScatter:
        return &index.transformScatters;
    case dna3::MLOperationType::Invalid:
        break;
    }
    return nullptr;
}

const char* configurationUnitOf(dna3::MLOperationType type) {
    switch (type) {
    case dna3::MLOperationType::Network:
        return "mlNetworks";
    case dna3::MLOperationType::Gather:
        return "mlGathers";
    case dna3::MLOperationType::WeightedSum:
        return "mlWeightedSums";
    case dna3::MLOperationType::ControlScatter:
        return "mlControlScatters";
    case dna3::MLOperationType::TransformScatter:
        return "mlTransformScatters";
    case dna3::MLOperationType::Invalid:
        break;
    }
    return nullptr;
}

}  // namespace

dna3::MLOperationType operationTypeAt(const Context& ctx, const ObjectSlot& at) {
    const auto types = ctx.frames[at.frame].fragment->mlOperations(at.unitId).types();
    return at.ordinal < types.length() ? types[at.ordinal] : dna3::MLOperationType::Invalid;
}

n2io::Buffer<const PersistentId> dependenciesAt(const Context& ctx, const ObjectSlot& at) {
    return impl::rowOf(ctx.frames[at.frame].fragment->mlOperations(at.unitId).dependencyOperationIds(), at.ordinal);
}

const ObjectSlot* configurationOf(const MLIndex& index, PersistentId op, dna3::MLOperationType type) {
    const PidMap* rows = configurationsOf(index, type);
    if (rows == nullptr) {
        return nullptr;
    }
    const auto found = rows->find(op);
    return found == rows->end() ? nullptr : &found->second;
}

namespace {

// The layers of the network row at `at`.
n2io::Buffer<n2io::Proxy<const dna3::MLNetworkLayer>> networkLayersAt(const Context& ctx, const ObjectSlot& at) {
    return ctx.frames[at.frame].fragment->mlNetworks(at.unitId).networks()[at.ordinal].layers();
}

bool producesOutputs(dna3::MLOperationType type) {
    return type == dna3::MLOperationType::Gather || type == dna3::MLOperationType::Network ||
           type == dna3::MLOperationType::WeightedSum;
}

// The first non-null entry of a dependency list; false when none.
bool firstNamedDependency(n2io::Buffer<const PersistentId> list, PersistentId& dependency) {
    const auto length = list.length();
    for (LengthType k = 0; k < length; ++k) {
        if (!isNull(list[k])) {
            dependency = list[k];
            return true;
        }
    }
    return false;
}

// The width a producing op's output has for its consumers; false where it
// has none. The WeightedSum chain is walked at most once per op, so a
// dependency cycle (MLOperationDependencyCycle's) ends in false instead of
// looping forever.
bool producedWidthOf(const Context& ctx, const MLIndex& index, PersistentId op, LengthType& width) {
    for (std::size_t walked = 0; walked <= index.operations.size(); ++walked) {
        const auto found = index.operations.find(op);
        if (found == index.operations.end()) {
            return false;
        }
        const auto type = operationTypeAt(ctx, found->second);
        if (type == dna3::MLOperationType::WeightedSum) {
            if (!firstNamedDependency(dependenciesAt(ctx, found->second), op)) {
                width = 0;
                return true;
            }
            continue;
        }
        const ObjectSlot* row = configurationOf(index, op, type);
        if (row == nullptr) {
            return false;
        }
        if (type == dna3::MLOperationType::Gather) {
            width = ctx.frames[row->frame].fragment->mlGathers(row->unitId).gathers()[row->ordinal].inputControlIds().length();
            return true;
        }
        if (type == dna3::MLOperationType::Network) {
            const auto layers = networkLayersAt(ctx, *row);
            if (layers.length() == 0u) {
                return false;
            }
            width = layers[layers.length() - 1u].numOutputs();
            return true;
        }
        return false;
    }
    return false;
}

bool activationKnown(dna3::MLActivationFunctionType activation) {
    switch (activation) {
    case dna3::MLActivationFunctionType::Linear:
    case dna3::MLActivationFunctionType::ReLU:
    case dna3::MLActivationFunctionType::LeakyReLU:
    case dna3::MLActivationFunctionType::Tanh:
    case dna3::MLActivationFunctionType::Sigmoid:
        return true;
    case dna3::MLActivationFunctionType::Invalid:
        break;
    }
    return false;
}

// Every operation of a known type has a configuration row in its own chunk
// of the unit its type selects, and every row names an operation of that
// type held in the row's chunk, once.
template<class TRows>
void checkConfigurationRows(const Context& ctx,
                            Reporter& reporter,
                            const PidMap& first,
                            std::uint32_t frame,
                            std::uint32_t unitId,
                            n2io::UnitType unit,
                            TRows rows,
                            dna3::MLOperationType type) {
    if (!unitAdmitted(ctx, ctx.frames[frame], unit, unitId)) {
        return;
    }
    const MLIndex& index = ctx.mlIndex();
    const auto length = rows.length();
    for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
        const PersistentId owner = rows[s].mlOperationId();
        if (!objectAdmitted(ctx, owner)) {
            continue;
        }
        IssueCode code = IssueCode::MLOperationConfigurationOwnerInvalid;
        if (!isNull(owner)) {
            const auto op = index.operations.find(owner);
            if (op == index.operations.end()) {
                continue;  // DanglingReference's
            }
            if (operationTypeAt(ctx, op->second) == type && op->second.frame == frame && op->second.unitId == unitId) {
                // insertRows indexed every row colocated with its operation,
                // so the lookup hits; the end() test is for the compiler,
                // which cannot see that.
                const auto firstRow = first.find(owner);
                if (firstRow == first.end() || firstRow->second.ordinal == s) {
                    continue;
                }
                code = IssueCode::MLOperationConfigurationDuplicate;
            }
        }
        if (!ctx.config.selects(issueType(code))) {
            continue;
        }
        Issue issue = makeIssue(code, unitId, "mlOperationId");
        issue.unit = configurationUnitOf(type);
        issue.object = owner;
        issue.index = s;
        reporter.report(issue);
    }
}

}  // namespace

void checkMLConfigurations(const Context& ctx, Reporter& reporter) {
    const MLIndex& index = ctx.mlIndex();
    const bool coverage = ctx.config.selects(IssueType::Coverage);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        const auto frame = static_cast<std::uint32_t>(fx);
        reporter.setFrame(f);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            if (coverage && unitAdmitted(ctx, ctx.frames[fx], dna3::units::mlOperationIdTable, unitId)) {
                const auto operations = f.mlOperations(unitId);
                const auto ids = operations.ids();
                const auto types = operations.types();
                forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType i) {
                    const auto type = i < types.length() ? types[i] : dna3::MLOperationType::Invalid;
                    if (isNull(ids[i]) || !typeKnown(type) || configurationOf(index, ids[i], type) != nullptr) {
                        return;
                    }
                    Issue issue = makeIssue(IssueCode::MLOperationConfigurationMissing, unitId, "mlOperationId");
                    issue.unit = configurationUnitOf(type);
                    issue.object = ids[i];
                    issue.index = i;
                    reporter.report(issue);
                });
            }
            checkConfigurationRows(ctx,
                                   reporter,
                                   index.networks,
                                   frame,
                                   unitId,
                                   dna3::units::mlNetwork,
                                   f.mlNetworks(unitId).networks(),
                                   dna3::MLOperationType::Network);
            checkConfigurationRows(ctx,
                                   reporter,
                                   index.gathers,
                                   frame,
                                   unitId,
                                   dna3::units::mlGather,
                                   f.mlGathers(unitId).gathers(),
                                   dna3::MLOperationType::Gather);
            checkConfigurationRows(ctx,
                                   reporter,
                                   index.weightedSums,
                                   frame,
                                   unitId,
                                   dna3::units::mlWeightedSum,
                                   f.mlWeightedSums(unitId).weightedSums(),
                                   dna3::MLOperationType::WeightedSum);
            checkConfigurationRows(ctx,
                                   reporter,
                                   index.controlScatters,
                                   frame,
                                   unitId,
                                   dna3::units::mlControlScatter,
                                   f.mlControlScatters(unitId).controlScatters(),
                                   dna3::MLOperationType::ControlScatter);
            checkConfigurationRows(ctx,
                                   reporter,
                                   index.transformScatters,
                                   frame,
                                   unitId,
                                   dna3::units::mlTransformScatter,
                                   f.mlTransformScatters(unitId).transformScatters(),
                                   dna3::MLOperationType::TransformScatter);
        }
    }
}

void checkMLNetworkShapes(const Context& ctx, Reporter& reporter) {
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool values = ctx.config.selects(IssueType::Values);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            if (!unitAdmitted(ctx, ctx.frames[fx], dna3::units::mlNetwork, unitId)) {
                continue;
            }
            const auto rows = f.mlNetworks(unitId).networks();
            const auto length = rows.length();
            for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
                if (!objectAdmitted(ctx, rows[s].mlOperationId())) {
                    continue;
                }
                const auto layers = rows[s].layers();
                const auto numLayers = layers.length();
                const auto report = [&](IssueCode code, const char* field, LengthType layer) {
                    Issue issue = makeIssue(code, unitId, field);
                    issue.object = rows[s].mlOperationId();
                    issue.index = s;
                    issue.subIndex = layer;
                    reporter.report(issue);
                };
                if (numLayers == 0u) {
                    if (shapes) {
                        report(IssueCode::MLNetworkWithoutLayers, "layers", 0u);
                    }
                    continue;
                }
                for (LengthType l = 0; l < numLayers && reporter.keepWalking(); ++l) {
                    const auto layer = layers[l];
                    if (shapes && layer.numInputs() == 0u) {
                        report(IssueCode::MLNetworkLayerDimensionZero, "numInputs", l);
                    }
                    if (shapes && layer.numOutputs() == 0u) {
                        report(IssueCode::MLNetworkLayerDimensionZero, "numOutputs", l);
                    }
                    if (values) {
                        if (!activationKnown(layer.activationFunction())) {
                            report(IssueCode::MLNetworkLayerActivationInvalid, "activationFunction", l);
                        } else if (layer.activationFunction() == dna3::MLActivationFunctionType::LeakyReLU &&
                                   layer.activationParams().length() == 0u) {
                            report(IssueCode::MLNetworkLayerActivationInvalid, "activationParams", l);
                        }
                    }
                    if (!shapes) {
                        continue;
                    }
                    if (l != 0u && layer.numInputs() != 0u && layer.numInputs() != layers[l - 1u].numOutputs()) {
                        report(IssueCode::MLNetworkLayerInputMismatch, "numInputs", l);
                    }
                    const std::uint64_t cells =
                        static_cast<std::uint64_t>(layer.numInputs()) * static_cast<std::uint64_t>(layer.numOutputs());
                    const auto numBiases = layer.biases().length();
                    if (layer.weights().length() != cells || (numBiases != 0u && numBiases != layer.numOutputs())) {
                        report(IssueCode::MLNetworkLayerShapeMismatch, "weights", l);
                    }
                }
            }
        }
    }
}

void checkMLOperationRoles(const Context& ctx, Reporter& reporter) {
    const MLIndex& index = ctx.mlIndex();
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool graphs = ctx.config.selects(IssueType::Graphs);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            if (!unitAdmitted(ctx, ctx.frames[fx], dna3::units::mlOperationIdTable, unitId)) {
                continue;
            }
            const auto operations = f.mlOperations(unitId);
            const auto ids = operations.ids();
            const auto types = operations.types();
            const auto dependencies = operations.dependencyOperationIds();
            const auto length = ids.length();
            for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
                if (isNull(ids[i]) || !objectAdmitted(ctx, ids[i])) {
                    continue;
                }
                const auto type = i < types.length() ? types[i] : dna3::MLOperationType::Invalid;
                const bool network = type == dna3::MLOperationType::Network;
                const bool weightedSum = type == dna3::MLOperationType::WeightedSum;
                const bool scatter =
                    type == dna3::MLOperationType::ControlScatter || type == dna3::MLOperationType::TransformScatter;
                if (!network && !scatter && !weightedSum) {
                    continue;
                }
                const auto list = impl::rowOf(dependencies, i);
                const auto numLists = list.length();
                LengthType named = 0;
                std::uint64_t width = 0;
                LengthType firstWidth = 0;
                bool firstProduced = false;
                bool widthKnown = network;
                for (LengthType k = 0; k < numLists && reporter.keepWalking(); ++k) {
                    if (isNull(list[k])) {
                        continue;
                    }
                    ++named;
                    const bool first = named == 1u;
                    const auto dependency = index.operations.find(list[k]);
                    if (dependency == index.operations.end()) {
                        widthKnown = false;  // DanglingReference's
                        continue;
                    }
                    const auto dependencyType = operationTypeAt(ctx, dependency->second);
                    if (!producesOutputs(dependencyType)) {
                        if (graphs) {
                            Issue issue =
                                makeIssue(IssueCode::MLOperationDependencyTypeMismatch, unitId, "dependencyOperationIds");
                            issue.object = ids[i];
                            issue.reference = list[k];
                            issue.index = i;
                            issue.subIndex = k;
                            reporter.report(issue);
                        }
                        widthKnown = false;
                        continue;
                    }
                    if (!shapes) {
                        continue;
                    }
                    LengthType produced = 0;
                    if (!producedWidthOf(ctx, index, list[k], produced)) {
                        widthKnown = false;
                        continue;
                    }
                    if (first) {
                        firstProduced = true;
                        firstWidth = produced;
                    }
                    width += produced;
                    if (weightedSum && !first && firstProduced && produced != firstWidth) {
                        Issue issue = makeIssue(IssueCode::MLWeightedSumWidthMismatch, unitId, "dependencyOperationIds");
                        issue.object = ids[i];
                        issue.reference = list[k];
                        issue.index = i;
                        issue.subIndex = k;
                        reporter.report(issue);
                    }
                }
                if (shapes && scatter && named != 1u) {
                    Issue issue = makeIssue(IssueCode::NumMLScatterDependencies, unitId, "dependencyOperationIds");
                    issue.object = ids[i];
                    issue.index = i;
                    issue.subIndex = named;
                    reporter.report(issue);
                }
                if (!shapes || !network || !widthKnown) {
                    continue;
                }
                const ObjectSlot* row = configurationOf(index, ids[i], type);
                if (row == nullptr) {
                    continue;
                }
                const auto layers = networkLayersAt(ctx, *row);
                if (layers.length() == 0u || layers[0].numInputs() == 0u || layers[0].numInputs() == width) {
                    continue;
                }
                const dna3::Fragment& owner = *ctx.frames[row->frame].fragment;
                reporter.setFrame(owner);
                Issue issue = makeIssue(IssueCode::MLNetworkLayerInputMismatch, row->unitId, "numInputs");
                issue.object = ids[i];
                issue.index = row->ordinal;
                issue.subIndex = 0;
                reporter.report(issue);
                reporter.setFrame(f);
            }
        }
    }
}

void checkMLWeightedSumShapes(const Context& ctx, Reporter& reporter) {
    const MLIndex& index = ctx.mlIndex();
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        const auto frame = static_cast<std::uint32_t>(fx);
        reporter.setFrame(f);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            if (!unitAdmitted(ctx, ctx.frames[fx], dna3::units::mlWeightedSum, unitId)) {
                continue;
            }
            const auto rows = f.mlWeightedSums(unitId).weightedSums();
            const auto length = rows.length();
            for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
                const auto row = rows[s];
                if (!objectAdmitted(ctx, row.mlOperationId()) ||
                    !colocated(index.operations, row.mlOperationId(), frame, unitId)) {
                    continue;
                }
                // colocated found the operation, so the lookup hits; the
                // end() test is for the compiler, which cannot see that.
                const auto op = index.operations.find(row.mlOperationId());
                if (op == index.operations.end() || operationTypeAt(ctx, op->second) != dna3::MLOperationType::WeightedSum ||
                    row.weights().length() == dependenciesAt(ctx, op->second).length()) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::MLWeightedSumShapeMismatch, unitId, "weights");
                issue.object = row.mlOperationId();
                issue.index = s;
                reporter.report(issue);
            }
        }
    }
}

namespace {

// Each transform scatter row's outputs under the row codes - a repeated
// output is MLScatterOutputDuplicate's, so the duplicate row is never
// checked here - then its convention.
void checkMLTransformScattersFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    RowKinds rowKinds = rowKindsOf(ctx.config);
    rowKinds.duplicate = false;
    const bool conventions = ctx.config.selects(IssueType::Conventions);
    auto slotsOf = impl::makeHashed<PidToSlots>(ctx.alloc);
    for (const auto unitId : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if (!unitAdmitted(ctx, frame, dna3::units::mlTransformScatter, unitId)) {
            continue;
        }
        const auto scatters = f.mlTransformScatters(unitId).transformScatters();
        const auto length = scatters.length();
        for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
            const auto row = scatters[s];
            const auto op = row.mlOperationId();
            if (!objectAdmitted(ctx, op)) {
                continue;
            }
            const auto joints = row.outputJointIds();
            const auto attrs = row.outputAttributes();
            const auto numRows = attrs.length();
            const bool shapeHolds = joints.length() == numRows;
            slotsOf.clear();
            for (LengthType r = 0; r < numRows && reporter.keepWalking(); ++r) {
                const auto joint = r < joints.length() ? joints[r] : PersistentId{};
                IssueCode code;
                if (!rowFinding(slotsOf, shapeHolds, rowKinds, joint, attrs[r], code)) {
                    continue;
                }
                Issue issue = makeIssue(code, unitId, "outputAttributes");
                issue.object = op;
                issue.reference = joint;
                issue.index = s;
                issue.subIndex = r;
                reporter.report(issue);
            }
            if (!conventions) {
                continue;
            }
            const char* const invalid[] = {
                row.coordinateSystem().valid<float>() ? nullptr : "coordinateSystem",
                tdm::rot_seq_valid(row.rotationSequence()) ? nullptr : "rotationSequence",
                impl::rotationSignsKnown(row.rotationSigns()) ? nullptr : "rotationSigns",
                impl::translationMeasureKnown(row.translationMeasure()) ? nullptr : "translationMeasure",
                impl::rotationMeasureKnown(row.rotationMeasure()) ? nullptr : "rotationMeasure",
            };
            for (const char* field : invalid) {
                if (field == nullptr) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::MLTransformScatterConventionInvalid, unitId, field);
                issue.object = op;
                issue.index = s;
                reporter.report(issue);
            }
        }
    }
}

}  // namespace

void checkMLTransformScatters(const Context& ctx, Reporter& reporter) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkMLTransformScattersFrame(ctx, reporter, ctx.frames[fx]);
    }
}

namespace {

// The sourceIndices list of the scatter row at `at`.
n2io::Buffer<const std::uint32_t> sourceRowAt(const Context& ctx, const ObjectSlot& at, bool transform) {
    const dna3::Fragment& f = *ctx.frames[at.frame].fragment;
    return transform ? f.mlTransformScatters(at.unitId).transformScatters()[at.ordinal].sourceIndices()
                     : f.mlControlScatters(at.unitId).controlScatters()[at.ordinal].sourceIndices();
}

// The one non-null entry of a dependency list; false unless exactly one.
bool singleNamedDependency(n2io::Buffer<const PersistentId> list, PersistentId& dependency) {
    LengthType named = 0;
    const auto length = list.length();
    for (LengthType k = 0; k < length; ++k) {
        if (!isNull(list[k])) {
            dependency = list[k];
            ++named;
        }
    }
    return named == 1u;
}

}  // namespace

void checkMLScatterSources(const Context& ctx, Reporter& reporter) {
    const MLIndex& index = ctx.mlIndex();
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        for (const auto unitId : ctx.frames[fx].chunkIds) {
            const auto operations = f.mlOperations(unitId);
            const auto ids = operations.ids();
            const auto types = operations.types();
            const auto dependencies = operations.dependencyOperationIds();
            const auto length = ids.length();
            for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
                const auto type = i < types.length() ? types[i] : dna3::MLOperationType::Invalid;
                const bool transform = type == dna3::MLOperationType::TransformScatter;
                if ((!transform && type != dna3::MLOperationType::ControlScatter) || !objectAdmitted(ctx, ids[i])) {
                    continue;
                }
                const ObjectSlot* row = configurationOf(index, ids[i], type);
                PersistentId consumed;
                if (row == nullptr || !singleNamedDependency(impl::rowOf(dependencies, i), consumed)) {
                    continue;
                }
                const auto rowUnit = transform ? dna3::units::mlTransformScatter : dna3::units::mlControlScatter;
                if (!unitAdmitted(ctx, ctx.frames[row->frame], rowUnit, row->unitId)) {
                    continue;
                }
                LengthType outputs = 0;
                if (!producedWidthOf(ctx, index, consumed, outputs)) {
                    continue;
                }
                const auto sources = sourceRowAt(ctx, *row, transform);
                for (LengthType k = 0; k < sources.length() && reporter.keepWalking(); ++k) {
                    if (sources[k] >= outputs) {
                        Issue issue = makeIssue(IssueCode::MLScatterSourceIndexRange, row->unitId, "sourceIndices");
                        issue.object = ids[i];
                        issue.reference = consumed;
                        issue.index = row->ordinal;
                        issue.subIndex = k;
                        reporter.report(issue);
                    }
                }
            }
        }
    }
}

namespace {

// Whether a row of `a`'s unit at chunk `chunkA` and one of `b`'s at
// `chunkB` are read as one pair: where their chunks' sets meet.
bool checkedTogether(const Frame& frame, std::uint32_t chunkA, std::uint32_t chunkB) {
    return impl::coActive(entryActivity(frame, chunkA), entryActivity(frame, chunkB));
}

// A ControlScatter or TransformScatter entry writing a location: its chunk,
// its slot and the position of its first listing of the location.
struct ScatterWriter {
    std::uint32_t chunk;
    LengthType slot;
    LengthType position;
};

using ScatterChains = impl::WriterChains<ScatterWriter>;

// A joint's translation, rotation and scale: for each, the attributes the
// entry that listed it last lists, one bit per tag value (none: not yet
// written), and its writers.
struct ComponentWriters {
    std::uint32_t listed[3];
    ScatterChains::Writers writers[3];
};

// The position of a component among a joint's translation, rotation and
// scale.
std::size_t componentPosition(AttributeComponents component) {
    return component == attributes::kTranslation ? 0u : component == attributes::kRotation ? 1u : 2u;
}

using PidToComponentWriters = pma::UnorderedMap<PersistentId, ComponentWriters>;
using PidToScatterWriters = pma::UnorderedMap<PersistentId, ScatterChains::Writers>;

// A writer and its entry's operation.
struct OperationWriter {
    PersistentId op;
    ScatterWriter at;
};

// Whether `a` stands first in the finding of the pair it forms with `b`.
bool pairedFirst(const OperationWriter& a, const OperationWriter& b) {
    if (!(a.op == b.op)) {
        return impl::idLess(a.op, b.op);
    }
    if (a.at.slot != b.at.slot) {
        return a.at.slot < b.at.slot;
    }
    if (a.at.position != b.at.position) {
        return a.at.position < b.at.position;
    }
    return a.at.chunk < b.at.chunk;
}

PersistentId transformOperationAt(const dna3::Fragment& f, std::uint32_t chunk, LengthType slot) {
    return f.mlTransformScatters(chunk).transformScatters()[slot].mlOperationId();
}

PersistentId controlOperationAt(const dna3::Fragment& f, std::uint32_t chunk, LengthType slot) {
    return f.mlControlScatters(chunk).controlScatters()[slot].mlOperationId();
}

// The walk of a frame over one scatter type: the outputs column its findings
// name, the operation of an entry, the chains its writers share with the
// other type's.
struct ScatterWalk {
    const Frame* frame;
    const char* field;
    PersistentId (*operationAt)(const dna3::Fragment& f, std::uint32_t chunk, LengthType slot);
    ScatterChains* chains;
};

Issue pairIssue(const ScatterWalk& walk, const OperationWriter& x, const OperationWriter& y) {
    const bool xFirst = pairedFirst(x, y);
    const OperationWriter& a = xFirst ? x : y;
    const OperationWriter& b = xFirst ? y : x;
    Issue issue = makeIssue(IssueCode::MLScatterOutputDuplicate, a.at.chunk, walk.field);
    issue.lod = impl::lowestCoActive(entryActivity(*walk.frame, x.at.chunk), entryActivity(*walk.frame, y.at.chunk)).first;
    issue.object = a.op;
    issue.reference = b.op;
    issue.index = a.at.slot;
    issue.subIndex = a.at.position;
    return issue;
}

// A listing of a location `*written` holds the writers of, by the latest
// writer repeating its own listing or by another entry: a repeat reports
// with the entry as both writers; another entry's first listing reports with
// each earlier writer it meets, then is chained.
void checkListing(Reporter& reporter, ScatterWalk* walk, ScatterChains::Writers* written, const OperationWriter& writer) {
    const Frame& frame = *walk->frame;
    const auto meets = [&frame](const ScatterWriter& a, const ScatterWriter& b) {
        return checkedTogether(frame, a.chunk, b.chunk);
    };
    if (!meets(writer.at, writer.at)) {
        return;
    }
    const ScatterWriter& latest = walk->chains->latest(*written);
    if (latest.chunk == writer.at.chunk && latest.slot == writer.at.slot) {
        reporter.report(pairIssue(*walk, writer, writer));
        return;
    }
    const dna3::Fragment& f = *frame.fragment;
    const auto needed = [&reporter, walk, &f](const ScatterWriter& w) {
        return reporter.admits(IssueCode::MLScatterOutputDuplicate, walk->operationAt(f, w.chunk, w.slot));
    };
    const impl::Need need =
        walk->chains->visitMet(*written, writer.at, meets, needed, [&reporter, walk, &f, &writer](const ScatterWriter& earlier) {
            reporter.report(
                pairIssue(*walk, writer, OperationWriter{walk->operationAt(f, earlier.chunk, earlier.slot), earlier}));
            return reporter.keepWalking();
        });
    walk->chains->record(written, writer.at, need);
}

// The location is a joint's component: a later row of its latest writer
// listing another attribute of it is the same writer's, not checked.
void checkTransformScatterOutputs(Reporter& reporter, ScatterWalk* walk, PidToComponentWriters* written, std::uint32_t chunk) {
    const auto transforms = walk->frame->fragment->mlTransformScatters(chunk).transformScatters();
    const auto numTransforms = transforms.length();
    for (LengthType s = 0; s < numTransforms && reporter.keepWalking(); ++s) {
        const auto row = transforms[s];
        const auto joints = row.outputJointIds();
        const auto attrs = row.outputAttributes();
        const auto numRows = joints.length() < attrs.length() ? joints.length() : attrs.length();
        // A joint's rows commonly run together: a run looks its writers up
        // once (the map's elements stay where they are).
        PersistentId runJoint;
        ComponentWriters* joint = nullptr;
        for (LengthType r = 0; r < numRows && reporter.keepWalking(); ++r) {
            const auto value = static_cast<std::uint8_t>(attrs[r]);
            if (isNull(joints[r]) || value < static_cast<std::uint8_t>(dna3::JointAttribute::TranslationX) ||
                value > static_cast<std::uint8_t>(dna3::JointAttribute::ScaleZ)) {
                continue;
            }
            if (joint == nullptr || !(joints[r] == runJoint)) {
                runJoint = joints[r];
                joint = &(*written)[runJoint];
            }
            const std::size_t c = componentPosition(attributes::componentOf(attrs[r]));
            const std::uint32_t bit = 1u << value;
            const ScatterWriter at{chunk, s, r};
            if (joint->listed[c] == 0u) {
                joint->listed[c] = bit;
                joint->writers[c] = ScatterChains::start(at);
                continue;
            }
            const ScatterWriter& latest = walk->chains->latest(joint->writers[c]);
            const bool sameWriter = latest.chunk == chunk && latest.slot == s;
            if (sameWriter && (joint->listed[c] & bit) == 0u) {
                joint->listed[c] |= bit;
                continue;
            }
            checkListing(reporter, walk, &joint->writers[c], OperationWriter{row.mlOperationId(), at});
            if (!sameWriter) {
                joint->listed[c] = bit;
            }
        }
    }
}

void checkControlScatterOutputs(Reporter& reporter, ScatterWalk* walk, PidToScatterWriters* written, std::uint32_t chunk) {
    const auto controls = walk->frame->fragment->mlControlScatters(chunk).controlScatters();
    const auto numControls = controls.length();
    for (LengthType s = 0; s < numControls && reporter.keepWalking(); ++s) {
        const auto entry = controls[s];
        const auto outputs = entry.outputMLControlIds();
        const auto numRows = outputs.length();
        for (LengthType r = 0; r < numRows && reporter.keepWalking(); ++r) {
            if (isNull(outputs[r])) {
                continue;
            }
            const ScatterWriter at{chunk, s, r};
            const ScatterChains::Writers only = ScatterChains::start(at);
            const auto first = written->emplace(outputs[r], only);
            if (!first.second) {
                checkListing(reporter, walk, &first.first->second, OperationWriter{entry.mlOperationId(), at});
            }
        }
    }
}

// Every resident scatter entry of the fragment, both types. A null id is no
// reference; a tag outside the storable range is
// UnknownDeltaGroupAttribute's subject.
void checkMLScatterOutputsFrame(Reporter& reporter, const Frame& frame, const pma::PolyAllocator<char>& alloc) {
    auto writtenComponents = impl::makeHashed<PidToComponentWriters>(alloc);
    auto writtenControls = impl::makeHashed<PidToScatterWriters>(alloc);
    ScatterChains chains{alloc};
    ScatterWalk transforms{&frame, "mlTransformScatters.outputJointIds", &transformOperationAt, &chains};
    ScatterWalk controls{&frame, "mlControlScatters.outputMLControlIds", &controlOperationAt, &chains};
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        checkTransformScatterOutputs(reporter, &transforms, &writtenComponents, chunk);
        checkControlScatterOutputs(reporter, &controls, &writtenControls, chunk);
    }
}

}  // namespace

void checkMLScatterOutputs(const Context& ctx, Reporter& reporter) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkMLScatterOutputsFrame(reporter, ctx.frames[fx], ctx.alloc);
    }
}

namespace {

// Per numbered operation, the operations whose lists name it.
struct NamerEdges {
    const Context& ctx;
    const OperationReach& reach;

    template<class TVisit>
    void operator()(TVisit visit) const {
        for (std::uint32_t node = 0u; node < reach.graph.numNodes(); ++node) {
            const ObjectSlot& at = reach.slots[node];
            forEachNamedOperation(ctx, walkedDependenciesAt(ctx, at), at.frame, [&](PersistentId named, const ObjectSlot&) {
                visit(reach.graph.operationNodeOf(named), node);
            });
        }
    }
};

// Each component's members, in numbering order.
void groupMembers(OperationReach& reach, const pma::PolyAllocator<char>& alloc) {
    const auto numComponents = static_cast<std::uint32_t>(reach.components.chunkOf.size());
    reach.memberOffset.assign(numComponents + 1u, 0u);
    for (const std::uint32_t component : reach.components.component) {
        ++reach.memberOffset[component + 1u];
    }
    for (std::uint32_t c = 0u; c < numComponents; ++c) {
        reach.memberOffset[c + 1u] += reach.memberOffset[c];
    }
    reach.members.assign(reach.components.component.size(), 0u);
    auto filled = impl::makeVec<std::uint32_t>(alloc);
    filled.assign(reach.memberOffset.begin(), reach.memberOffset.end());
    const std::uint32_t numNodes = reach.graph.numNodes();
    for (std::uint32_t node = 0u; node < numNodes; ++node) {
        reach.members[filled[reach.components.component[node]]++] = node;
    }
}

}  // namespace

// The operation `op` of frame `frame`; null where the asset holds none there.
const ObjectSlot* operationIn(const MLIndex& index, PersistentId op, std::uint32_t frame) {
    const auto at = index.operations.find(op);
    return at == index.operations.end() || at->second.frame != frame ? nullptr : &at->second;
}

std::uint32_t OperationReach::componentOf(PersistentId op) const {
    return components.component[graph.operationNodeOf(op)];
}

void enterReach(const Context& ctx, OperationReach* reach, PersistentId op, const ObjectSlot& at) {
    OperationReach& entered = *reach;
    auto pending = impl::makeVec<std::uint32_t>(ctx.alloc);
    const auto enter = [&](PersistentId named, const ObjectSlot& slot) {
        if (entered.graph.nodes.count(named) == 0u) {
            pending.push_back(entered.graph.numNodes());
            entered.graph.add(named, kNoChunk);
            entered.slots.push_back(slot);
        }
    };
    enter(op, at);
    while (!pending.empty()) {
        const ObjectSlot slot = entered.slots[pending.back()];
        pending.pop_back();
        forEachNamedOperation(ctx, walkedDependenciesAt(ctx, slot), slot.frame, enter);
    }
}

bool numberReach(const Context& ctx, OperationReach* reach) {
    ControlGraph& graph = reach->graph;
    if (!numbered(graph.idOf.size()) || !layOut(graph.numNodes(), NamerEdges{ctx, *reach}, &graph.behindOffset, &graph.behind)) {
        return false;
    }
    auto inside = impl::makeVec<std::uint8_t>(ctx.alloc);
    inside.assign(reach->graph.numNodes(), 1u);
    reach->components.number(reach->graph, inside);
    groupMembers(*reach, ctx.alloc);
    return true;
}

}  // namespace validation

}  // namespace dna3algo
