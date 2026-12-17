// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/ValidationNonFinite.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/AnimatedMapMappings.h>
#include <dna3/views/BlendShapeTargetProxy.h>
#include <dna3/views/BlendShapeTargets.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/ExpressionPhases.h>
#include <dna3/views/GUIControls.h>
#include <dna3/views/GUIToRawMappings.h>
#include <dna3/views/JointVisualMetadata.h>
#include <dna3/views/Joints.h>
#include <dna3/views/MLControlScatterProxy.h>
#include <dna3/views/MLControlScatters.h>
#include <dna3/views/MLNetworkLayerProxy.h>
#include <dna3/views/MLNetworkProxy.h>
#include <dna3/views/MLNetworks.h>
#include <dna3/views/MLWeightedSumProxy.h>
#include <dna3/views/MLWeightedSums.h>
#include <dna3/views/MeshGeometries.h>
#include <dna3/views/MeshGeometryProxy.h>
#include <dna3/views/MixRegions.h>
#include <dna3/views/PSDControls.h>
#include <dna3/views/RBFPoses.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/RawControls.h>
#include <dna3/views/ShaderInputProxy.h>
#include <dna3/views/ShaderParameterProxy.h>
#include <dna3/views/Shaders.h>
#include <dna3/views/SplitJoints.h>
#include <dna3/views/SplitMapMaskProxy.h>
#include <dna3/views/SplitMapMasks.h>
#include <dna3/views/Swings.h>
#include <dna3/views/TransformConstraints.h>
#include <dna3/views/Twists.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <tdm/Types.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cmath>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

// A value at or past its scan's bound: NonFiniteValue's when non-finite,
// else ValueBeyondHalfFloat's.
void reportOffender(Reporter& reporter,
                    std::uint32_t chunk,
                    const char* field,
                    PersistentId object,
                    LengthType index,
                    LengthType subIndex,
                    float value) {
    const bool finite = std::isfinite(value);
    Issue issue = makeIssue(finite ? IssueCode::ValueBeyondHalfFloat : IssueCode::NonFiniteValue, chunk, field);
    if (finite) {
        issue.severity = Severity::Warning;
    }
    issue.object = object;
    issue.index = index;
    issue.subIndex = subIndex;
    issue.measure = value;
    reporter.report(issue);
}

// scanBoundedFloats, `subIndex` = the value's position.
void scanFloats(Reporter& reporter,
                n2io::Buffer<const float> values,
                std::uint32_t chunk,
                const char* field,
                PersistentId object,
                LengthType index,
                float bound) {
    scanBoundedFloats(values, bound, [&](LengthType i) {
        reportOffender(reporter, chunk, field, object, index, i, values[i]);
        return reporter.keepWalking();
    });
}

// Record pool of one entry (`subIndex` = record); first offender per pool.
template<typename TVec>
bool scanRecords(Reporter& reporter,
                 n2io::Buffer<const TVec> records,
                 std::uint32_t chunk,
                 const char* field,
                 PersistentId object,
                 LengthType index) {
    const auto length = records.length();
    for (LengthType i = 0; i < length; ++i) {
        const auto value = records[i];
        for (tdm::dim_t c = 0; c < TVec::dimensions(); ++c) {
            if (!std::isfinite(value[c])) {
                reportOffender(reporter, chunk, field, object, index, i, value[c]);
                return true;
            }
        }
    }
    return false;
}

// check(row) for the rows of an anchor column (no key column to bound an
// enumerated set by) the scope admits, ascending: the walked form of
// forEachAdmittedSlot.
template<class TCheck>
void forEachAdmittedRow(const Context& ctx,
                        const Reporter& reporter,
                        n2io::Buffer<const PersistentId> anchors,
                        LengthType numEntries,
                        TCheck&& check) {
    for (LengthType i = 0; i < numEntries && reporter.keepWalking(); ++i) {
        if (objectAdmitted(ctx, idAt(anchors, i))) {
            check(i);
        }
    }
}

template<class TCheck>
void forEachAdmittedEntry(const Context& ctx,
                          const Reporter& reporter,
                          bool keyed,
                          n2io::Buffer<const PersistentId> ids,
                          LengthType numEntries,
                          TCheck&& check) {
    if (keyed) {
        forEachAdmittedSlot(ctx, reporter, ids, numEntries, check);
    } else {
        forEachAdmittedRow(ctx, reporter, ids, numEntries, check);
    }
}

template<typename TVec>
void scanVecColumn(const Context& ctx,
                   Reporter& reporter,
                   bool keyed,
                   n2io::Buffer<const TVec> column,
                   std::uint32_t chunk,
                   const char* field,
                   n2io::Buffer<const PersistentId> ids) {
    forEachAdmittedEntry(ctx, reporter, keyed, ids, column.length(), [&](LengthType i) {
        const auto value = column[i];
        for (tdm::dim_t c = 0; c < TVec::dimensions(); ++c) {
            if (!std::isfinite(value[c])) {
                reportOffender(reporter, chunk, field, idAt(ids, i), i, c, value[c]);
                break;
            }
        }
    });
}

void scanScalarColumn(const Context& ctx,
                      Reporter& reporter,
                      bool keyed,
                      n2io::Buffer<const float> column,
                      std::uint32_t chunk,
                      const char* field,
                      n2io::Buffer<const PersistentId> ids) {
    forEachAdmittedEntry(ctx, reporter, keyed, ids, column.length(), [&](LengthType i) {
        if (!std::isfinite(column[i])) {
            reportOffender(reporter, chunk, field, idAt(ids, i), i, 0u, column[i]);
        }
    });
}

// A rotation record column beside its tags: the unused slot of a
// Euler-stored rotation (its tag resolves to Invalid) is never read.
void scanRotationColumn(const Context& ctx,
                        Reporter& reporter,
                        n2io::Buffer<const tdm::fvec4> rotations,
                        n2io::Buffer<const dna3::JointAttribute4> tags,
                        std::uint32_t chunk,
                        const char* field,
                        n2io::Buffer<const PersistentId> ids) {
    forEachAdmittedSlot(ctx, reporter, ids, rotations.length(), [&](LengthType i) {
        const auto value = rotations[i];
        const auto slotTags = impl::tagsAt(tags, i);
        for (tdm::dim_t c = 0; c < 4u; ++c) {
            if (impl::slotTag(slotTags.values[c], dna3::JointAttribute::EulerX, static_cast<std::uint32_t>(c)) ==
                dna3::JointAttribute::Invalid) {
                continue;
            }
            if (!std::isfinite(value[c])) {
                reportOffender(reporter, chunk, field, idAt(ids, i), i, c, value[c]);
                break;
            }
        }
    });
}

void scanRowColumn(const Context& ctx,
                   Reporter& reporter,
                   n2io::Buffer<n2io::Buffer<const float>> rows,
                   std::uint32_t chunk,
                   const char* field,
                   n2io::Buffer<const PersistentId> ids) {
    forEachAdmittedSlot(ctx, reporter, ids, rows.length(), [&](LengthType r) {
        scanFloats(reporter, rows[r], chunk, field, idAt(ids, r), r, kFiniteBound);
    });
}

// An offset record's ten floats; `subIndex` carries the record's
// position, or the element for a flat column's record.
bool scanOffset(Reporter& reporter,
                const dna3::TransformOffset& offset,
                std::uint32_t chunk,
                const char* field,
                PersistentId object,
                LengthType index,
                LengthType position,
                bool flat) {
    const float values[] = {offset.translation[0],
                            offset.translation[1],
                            offset.translation[2],
                            offset.rotation[0],
                            offset.rotation[1],
                            offset.rotation[2],
                            offset.rotation[3],
                            offset.scale[0],
                            offset.scale[1],
                            offset.scale[2]};
    for (LengthType c = 0; c < 10u; ++c) {
        if (!std::isfinite(values[c])) {
            reportOffender(reporter, chunk, field, object, index, flat ? c : position, values[c]);
            return true;
        }
    }
    return false;
}

template<class TView>
void scanConstraintColumns(const Context& ctx, Reporter& reporter, std::uint32_t chunk, const TView& view) {
    const auto ids = view.ids();
    scanRowColumn(ctx, reporter, view.targetWeights(), chunk, "targetWeights", ids);
    const auto offsets = view.offsets();
    forEachAdmittedSlot(ctx, reporter, ids, offsets.length(), [&](LengthType s) {
        N2IO_UNUSED(scanOffset(reporter, offsets[s], chunk, "offsets", idAt(ids, s), s, 0u, true));
    });
}

// A mapping record's four floats are four columns of its table `table`;
// its band runs from fromValue to toValue.
template<typename TMapping>
void scanMapping(Reporter& reporter,
                 const TMapping& mapping,
                 const char* table,
                 std::uint32_t chunk,
                 PersistentId object,
                 LengthType index) {
    const float values[] = {mapping.fromValue, mapping.toValue, mapping.slope, mapping.cut};
    const char* const fields[] = {"fromValue", "toValue", "slope", "cut"};
    for (std::size_t k = 0; k < 4u; ++k) {
        if (!std::isfinite(values[k])) {
            reportOffender(reporter, chunk, fields[k], object, index, 0u, values[k]);
        }
    }
    if (std::isfinite(mapping.fromValue) && std::isfinite(mapping.toValue) && mapping.fromValue > mapping.toValue) {
        Issue issue = makeIssue(IssueCode::MappingBandReversed, chunk, "fromValue");
        issue.unit = table;
        issue.object = object;
        issue.index = index;
        issue.measure = mapping.fromValue;
        reporter.report(issue);
    }
}

void checkNonFiniteFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    const auto admitted = [&](n2io::UnitType unit, std::uint32_t chunk) { return unitAdmitted(ctx, frame, unit, chunk); };
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if (admitted(dna3::units::jointIdTable, chunk)) {
            const auto joints = f.joints(chunk);
            const auto ids = joints.ids();
            scanVecColumn(ctx, reporter, true, joints.neutralTranslations(), chunk, "neutralTranslations", ids);
            scanVecColumn(ctx, reporter, true, joints.neutralScales(), chunk, "neutralScales", ids);
            scanRotationColumn(ctx,
                               reporter,
                               joints.neutralRotations(),
                               joints.neutralRotationAttributes(),
                               chunk,
                               "neutralRotations",
                               ids);
        }
        if (admitted(dna3::units::deltaBlock, chunk) && ctx.nullAdmitted) {
            const auto blocks = f.deltaBlocks(chunk).blocks();
            const auto length = blocks.length();
            for (LengthType b = 0; b < length && reporter.keepWalking(); ++b) {
                scanFloats(reporter, blocks[b].deltas(), chunk, "deltas", PersistentId{}, b, kHalfFloatInfinityFrom);
            }
        }
        if (admitted(dna3::units::rbfSolverIdTable, chunk)) {
            const auto solvers = f.rbfSolvers(chunk);
            const auto ids = solvers.ids();
            const auto deltas = solvers.deltas();
            forEachAdmittedSlot(ctx, reporter, ids, deltas.length(), [&](LengthType s) {
                scanFloats(reporter, deltas[s], chunk, "deltas", idAt(ids, s), s, kFiniteBound);
            });
        }
        if (admitted(dna3::units::twistIdTable, chunk)) {
            // `subIndex` = the record; its two signs are one offender.
            const auto twists = f.twists(chunk);
            const auto ids = twists.ids();
            const auto weights = twists.blendWeights();
            forEachAdmittedSlot(ctx, reporter, ids, weights.length(), [&](LengthType t) {
                const auto row = weights[t];
                const auto numRows = row.length();
                for (LengthType i = 0; i < numRows; ++i) {
                    const auto value = row[i];
                    if (!std::isfinite(value.positive) || !std::isfinite(value.negative)) {
                        reportOffender(reporter,
                                       chunk,
                                       "blendWeights",
                                       idAt(ids, t),
                                       t,
                                       i,
                                       std::isfinite(value.positive) ? value.negative : value.positive);
                        break;
                    }
                }
            });
        }
        if (admitted(dna3::units::swingIdTable, chunk)) {
            const auto swings = f.swings(chunk);
            const auto ids = swings.ids();
            const auto weights = swings.blendWeights();
            forEachAdmittedSlot(ctx, reporter, ids, weights.length(), [&](LengthType s) {
                scanFloats(reporter, weights[s], chunk, "blendWeights", idAt(ids, s), s, kFiniteBound);
            });
        }
        if (admitted(dna3::units::transformConstraintIdTable, chunk)) {
            const auto entries = f.transformConstraints(chunk);
            scanConstraintColumns(ctx, reporter, chunk, entries);
            const auto ids = entries.ids();
            const auto targetOffsets = entries.targetOffsets();
            forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
                const auto row = impl::rowOf(targetOffsets, s);
                const auto numRows = row.length();
                for (LengthType k = 0; k < numRows; ++k) {
                    if (scanOffset(reporter, row[k], chunk, "targetOffsets", ids[s], s, k, false)) {
                        break;
                    }
                }
            });
        }
        if (admitted(dna3::units::directionConstraintIdTable, chunk)) {
            const auto aims = f.directionConstraints(chunk);
            const auto ids = aims.ids();
            scanConstraintColumns(ctx, reporter, chunk, aims);
            scanVecColumn(ctx, reporter, true, aims.aimVectors(), chunk, "aimVectors", ids);
            scanVecColumn(ctx, reporter, true, aims.upVectors(), chunk, "upVectors", ids);
            scanVecColumn(ctx, reporter, true, aims.worldUpVectors(), chunk, "worldUpVectors", ids);
        }
        if (admitted(dna3::units::meshGeometry, chunk)) {
            const auto entries = f.meshGeometries(chunk).geometries();
            const auto length = entries.length();
            for (LengthType m = 0; m < length && reporter.keepWalking(); ++m) {
                const auto entry = entries[m];
                const auto meshId = entry.meshId();
                if (!objectAdmitted(ctx, meshId)) {
                    continue;
                }
                scanRecords(reporter, entry.positions(), chunk, "positions", meshId, m);
                scanRecords(reporter, entry.normals(), chunk, "normals", meshId, m);
                const auto uvSets = entry.uvs();
                const auto numSets = uvSets.length();
                for (LengthType s = 0; s < numSets; ++s) {
                    scanRecords(reporter, uvSets[s], chunk, "uvs", meshId, m);
                }
            }
        }
        if (admitted(dna3::units::blendShapeTargets, chunk)) {
            const auto entries = f.blendShapeTargets(chunk).targets();
            const auto length = entries.length();
            for (LengthType m = 0; m < length && reporter.keepWalking(); ++m) {
                const auto entry = entries[m];
                const auto meshId = entry.meshId();
                if (objectAdmitted(ctx, meshId)) {
                    scanRecords(reporter, entry.deltas(), chunk, "deltas", meshId, m);
                }
            }
        }
        if (admitted(dna3::units::rawControlIdTable, chunk)) {
            const auto controls = f.rawControls(chunk);
            const auto ids = controls.ids();
            scanScalarColumn(ctx, reporter, true, controls.minValues(), chunk, "minValues", ids);
            scanScalarColumn(ctx, reporter, true, controls.maxValues(), chunk, "maxValues", ids);
        }
        if (admitted(dna3::units::guiControlIdTable, chunk)) {
            const auto controls = f.guiControls(chunk);
            const auto ids = controls.ids();
            scanScalarColumn(ctx, reporter, true, controls.minValues(), chunk, "minValues", ids);
            scanScalarColumn(ctx, reporter, true, controls.maxValues(), chunk, "maxValues", ids);
        }
        if (admitted(dna3::units::animatedMapMapping, chunk) && ctx.nullAdmitted) {
            const auto entries = f.animatedMapMappings(chunk).mappings();
            const auto length = entries.length();
            for (LengthType m = 0; m < length && reporter.keepWalking(); ++m) {
                scanMapping(reporter, entries[m], "animatedMapMappings", chunk, PersistentId{}, m);
            }
        }
        if (admitted(dna3::units::guiToRawMapping, chunk)) {
            const auto entries = f.guiToRawMappings(chunk).mappings();
            const auto length = entries.length();
            for (LengthType m = 0; m < length && reporter.keepWalking(); ++m) {
                if (objectAdmitted(ctx, entries[m].guiId)) {
                    scanMapping(reporter, entries[m], "guiToRawMappings", chunk, entries[m].guiId, m);
                }
            }
        }
        if (admitted(dna3::units::psdControlIdTable, chunk)) {
            const auto controls = f.psdControls(chunk);
            scanRowColumn(ctx, reporter, controls.multipliers(), chunk, "multipliers", controls.ids());
        }
        if (admitted(dna3::units::jointVisualMetadata, chunk)) {
            const auto metadata = f.jointVisualMetadata(chunk);
            const auto ids = metadata.jointIds();
            scanVecColumn(ctx, reporter, false, metadata.colors(), chunk, "colors", ids);
            scanScalarColumn(ctx, reporter, false, metadata.radii(), chunk, "radii", ids);
        }
        if (admitted(dna3::units::rbfPoseIdTable, chunk)) {
            const auto poses = f.rbfPoses(chunk);
            const auto ids = poses.ids();
            scanScalarColumn(ctx, reporter, true, poses.scales(), chunk, "scales", ids);
            scanRowColumn(ctx, reporter, poses.outputControlWeights(), chunk, "outputControlWeights", ids);
        }
        if (admitted(dna3::units::rbfSolverIdTable, chunk)) {
            const auto solvers = f.rbfSolvers(chunk);
            const auto ids = solvers.ids();
            scanScalarColumn(ctx, reporter, true, solvers.radii(), chunk, "radii", ids);
            scanScalarColumn(ctx, reporter, true, solvers.weightThresholds(), chunk, "weightThresholds", ids);
        }
        if (admitted(dna3::units::mlNetwork, chunk)) {
            const auto entries = f.mlNetworks(chunk).networks();
            const auto length = entries.length();
            for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
                const auto op = entries[s].mlOperationId();
                if (!objectAdmitted(ctx, op)) {
                    continue;
                }
                const auto layers = entries[s].layers();
                const auto numLayers = layers.length();
                for (LengthType l = 0; l < numLayers && reporter.keepWalking(); ++l) {
                    // `subIndex` = the layer.
                    scanLayerColumns(layers[l], [&](const char* field, const n2io::Buffer<const float>& column, LengthType i) {
                        reportOffender(reporter, chunk, field, op, s, l, column[i]);
                        return reporter.keepWalking();
                    });
                }
            }
        }
        if (admitted(dna3::units::mlWeightedSum, chunk)) {
            const auto sums = f.mlWeightedSums(chunk).weightedSums();
            const auto length = sums.length();
            for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
                if (objectAdmitted(ctx, sums[s].mlOperationId())) {
                    scanFloats(reporter, sums[s].weights(), chunk, "weights", sums[s].mlOperationId(), s, kFiniteBound);
                }
            }
        }
        if (admitted(dna3::units::mlControlScatter, chunk)) {
            const auto scatters = f.mlControlScatters(chunk).controlScatters();
            const auto length = scatters.length();
            for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
                if (objectAdmitted(ctx, scatters[s].mlOperationId())) {
                    scanFloats(reporter,
                               scatters[s].defaultValues(),
                               chunk,
                               "defaultValues",
                               scatters[s].mlOperationId(),
                               s,
                               kFiniteBound);
                }
            }
        }
        if (admitted(dna3::units::mixRegionIdTable, chunk)) {
            const auto regions = f.mixRegions(chunk);
            scanRowColumn(ctx, reporter, regions.jointWeights(), chunk, "jointWeights", regions.ids());
        }
        if (admitted(dna3::units::splitMapMask, chunk)) {
            const auto masks = f.splitMapMasks(chunk).masks();
            const auto length = masks.length();
            for (LengthType m = 0; m < length && reporter.keepWalking(); ++m) {
                if (objectAdmitted(ctx, masks[m].splitMapId())) {
                    scanFloats(reporter, masks[m].weights(), chunk, "weights", masks[m].splitMapId(), m, kFiniteBound);
                }
            }
        }
    }
    // Rig-global singletons: scanned ONCE, outside the chunk loop (a
    // per-chunk pass would stamp every finding numLODs+1 times).
    if (admitted(dna3::units::expressionPhaseIdTable, 0u)) {
        const auto phases = f.expressionPhases();
        const auto ids = phases.ids();
        scanRowColumn(ctx, reporter, phases.multipliers(), 0u, "multipliers", ids);
    }
    if (admitted(dna3::units::splitJointIdTable, 0u)) {
        const auto splitJoints = f.splitJoints();
        const auto ids = splitJoints.ids();
        scanScalarColumn(ctx, reporter, true, splitJoints.multipliers(), 0u, "multipliers", ids);
        scanRotationColumn(ctx, reporter, splitJoints.rotations(), splitJoints.rotationAttributes(), 0u, "rotations", ids);
    }
    if (admitted(dna3::units::shaderIdTable, 0u)) {
        const auto shaders = f.shaders();
        const auto ids = shaders.ids();
        const auto parameters = shaders.parameters();
        forEachAdmittedSlot(ctx, reporter, ids, parameters.length(), [&](LengthType s) {
            const auto entries = parameters[s];
            const auto numEntries = entries.length();
            for (LengthType p = 0; p < numEntries; ++p) {
                const float value = entries[p].value();
                if (!std::isfinite(value)) {
                    reportOffender(reporter, 0u, "value", idAt(ids, s), s, p, value);
                }
            }
        });
    }
}

}  // namespace

void checkNonFinite(const Context& ctx, Reporter& reporter) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkNonFiniteFrame(ctx, reporter, ctx.frames[fx]);
    }
}

}  // namespace validation

}  // namespace dna3algo
