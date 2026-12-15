// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/CoordinateSystem.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/Conversions.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/FrameColumns.h"

#include <dna3/Fragment.h>
#include <dna3/views/BlendShapeTargetProxy.h>
#include <dna3/views/BlendShapeTargets.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DeltaGroups.h>
#include <dna3/views/Descriptor.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/Joints.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MeshGeometries.h>
#include <dna3/views/MeshGeometryProxy.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/SplitJoints.h>
#include <dna3/views/Swings.h>
#include <dna3/views/TransformConstraints.h>
#include <dna3/views/Twists.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>

#include <tdm/BasisMap.h>
#include <tdm/Quat.h>
#include <tdm/Types.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace {

// The storable tags are the four families' components in wire order,
// TranslationX .. ScaleZ; any other tag (Invalid, unknown) names no
// component to land on.
bool storable(dna3::JointAttribute attr) {
    const auto value = static_cast<std::uint32_t>(attr);
    return value >= static_cast<std::uint32_t>(dna3::JointAttribute::TranslationX) &&
           value <= static_cast<std::uint32_t>(dna3::JointAttribute::ScaleZ);
}

bool rowsStorable(n2io::Buffer<const dna3::JointAttribute> attributes) {
    const auto numRows = attributes.length();
    for (n2io::LengthType row = 0; row < numRows; ++row) {
        if (!storable(attributes[row])) {
            return false;
        }
    }
    return true;
}

// A mesh's two face columns agree on their length and every face's span
// lies within its layout indices.
bool faceShapeValid(const n2io::Proxy<const dna3::MeshGeometry>& mesh) {
    const auto offsets = mesh.faceOffsets();
    const auto lengths = mesh.faceLengths();
    const auto numIndices = mesh.faceVertexLayoutIndices().length();
    const auto numFaces = lengths.length();
    if (offsets.length() != numFaces) {
        return false;
    }
    for (n2io::LengthType face = 0; face < numFaces; ++face) {
        if (static_cast<std::uint64_t>(offsets[face]) + lengths[face] > numIndices) {
            return false;
        }
    }
    return true;
}

// Whether a family's source component u lands on target_axis[u] negated:
// the sign tdm's remap of that family applies, so a row cell takes the sign
// its whole-record twin does; scales permute unsigned.
bool componentNegates(std::uint32_t family, tdm::dim_t u, const tdm::basis_map& map) {
    if (family == impl::kTranslationFamily) {
        return map.axis_signs[u] == tdm::sign::negative;
    }
    if (family == impl::kEulerFamily) {
        return map.rotation_signs[u] == tdm::sign::negative;
    }
    if (family == impl::kQuaternionFamily) {
        return map.determinant * map.axis_signs[u] == tdm::sign::negative;
    }
    return false;
}

// A rotation record in canonical order: a Euler triple with its unused
// fourth slot carried, or a quaternion remapped as one - no Euler round
// trip, which would destroy the q vs -q distinction half-rotation solvers
// rely on to track driver rotations beyond 180 degrees.
tdm::fvec4 remapRotation(const tdm::fvec4& canonical, bool quaternion, const tdm::basis_map& map) {
    if (quaternion) {
        const auto q = tdm::remap_rotation(tdm::fquat{canonical[0], canonical[1], canonical[2], canonical[3]}, map);
        return tdm::fvec4{q.x, q.y, q.z, q.w};
    }
    const auto euler = tdm::remap_rotation(tdm::fvec3{canonical[0], canonical[1], canonical[2]}, map);
    return tdm::fvec4{euler[0], euler[1], euler[2], canonical[3]};
}

// A stored rotation record remaps in canonical order and goes back in its
// own tag order.
tdm::fvec4 remapStoredRotation(const tdm::fvec4& stored, const dna3::JointAttribute4& tags, const tdm::basis_map& map) {
    return impl::encodeRotation(remapRotation(impl::decodeRotation(stored, tags), impl::storesQuaternion(tags), map), tags);
}

// Every row of a sparse table (a delta block's, one solver's) maps to itself
// relabelled: the tag moves to the component its value lands on and each
// cell takes that component's sign; a quaternion W row is invariant. A
// row's presence and place are data and stay - a zero row, a detached row
// (null jointId) and a repeated (jointId, attribute) row alike.
void remapRows(n2io::Buffer<dna3::JointAttribute> attributes,
               n2io::Buffer<float> deltas,
               n2io::LengthType numCols,
               const tdm::basis_map& map) {
    const auto numRows = attributes.length();
    for (n2io::LengthType row = 0; row < numRows; ++row) {
        const auto family = impl::familyOf(attributes[row]);
        const auto familyX = static_cast<std::uint32_t>(impl::familyX(family));
        const auto component = static_cast<std::uint32_t>(attributes[row]) - familyX;
        if (component == 3u) {
            continue;
        }
        attributes[row] = static_cast<dna3::JointAttribute>(familyX + map.target_axis[component]);
        if (!componentNegates(family, component, map)) {
            continue;
        }
        for (n2io::LengthType column = 0; column < numCols; ++column) {
            deltas[row * numCols + column] = -deltas[row * numCols + column];
        }
    }
}

// The axis a twist tag names; false for Invalid and unknown tags, which pass
// through untouched.
bool twistAxisOf(dna3::TwistAxis axis, tdm::dim_t& component) {
    const auto value = static_cast<std::uint8_t>(axis);
    if (value < static_cast<std::uint8_t>(dna3::TwistAxis::X) || value > static_cast<std::uint8_t>(dna3::TwistAxis::Z)) {
        return false;
    }
    component = static_cast<tdm::dim_t>(value - static_cast<std::uint8_t>(dna3::TwistAxis::X));
    return true;
}

// The stored twist angle about the relabelled axis changes sign exactly when
// the quaternion's imaginary component along it does: that component is
// sin(t / 2) times the quaternion family's sign.
bool twistAngleFlipsSign(dna3::TwistAxis axis, const tdm::basis_map& map) {
    tdm::dim_t component = 0;
    return twistAxisOf(axis, component) && componentNegates(impl::kQuaternionFamily, component, map);
}

// A handedness change flips what "outward" means relative to face vertex
// order; reversing every face keeps the declared winding true.
void reverseFaceWinding(n2io::Proxy<dna3::MeshGeometry> mesh) {
    const auto offsets = mesh.faceOffsets();
    const auto lengths = mesh.faceLengths();
    auto indices = mesh.faceVertexLayoutIndices();
    const auto numFaces = lengths.length();
    for (n2io::LengthType face = 0; face < numFaces; ++face) {
        const auto begin = offsets[face];
        const auto length = lengths[face];
        for (n2io::LengthType i = 0; i < length / 2u; ++i) {
            const auto a = begin + i;
            const auto b = begin + length - 1u - i;
            const auto tmp = indices[a];
            indices[a] = indices[b];
            indices[b] = tmp;
        }
    }
}

// How one element of each column of the walk converts.
dna3::TwistAxis remapped(impl::TwistAxes, dna3::TwistAxis axis, const tdm::basis_map& map) {
    tdm::dim_t component = 0;
    if (!twistAxisOf(axis, component)) {
        return axis;
    }
    return static_cast<dna3::TwistAxis>(static_cast<std::uint8_t>(dna3::TwistAxis::X) + map.target_axis[component]);
}

// A constraint offset is a translation, a quaternion and a scale.
dna3::TransformOffset remapped(impl::Offsets, const dna3::TransformOffset& offset, const tdm::basis_map& map) {
    return dna3::TransformOffset{tdm::remap_position(offset.translation, map),
                                 remapRotation(offset.rotation, true, map),
                                 tdm::remap_scale(offset.scale, map)};
}

// A constraint entry's listed attribute relabels like a row table's tag: a
// storable tag moves to the component its axis lands on, a quaternion W tag
// and a tag outside the storable range stay.
dna3::JointAttribute remapped(impl::ListedAttributes, dna3::JointAttribute attribute, const tdm::basis_map& map) {
    if (!storable(attribute)) {
        return attribute;
    }
    const auto familyX = static_cast<std::uint32_t>(impl::familyX(impl::familyOf(attribute)));
    const auto component = static_cast<std::uint32_t>(attribute) - familyX;
    if (component == 3u) {
        return attribute;
    }
    return static_cast<dna3::JointAttribute>(familyX + map.target_axis[component]);
}

// A stored record beside its tags: decoded by them, converted in canonical
// order and re-encoded in its own tag order.
tdm::fvec3 remapped(impl::JointTranslations,
                    const tdm::fvec3& stored,
                    const dna3::JointAttribute3& tags,
                    const tdm::basis_map& map) {
    return impl::encodeRecord(tdm::remap_position(impl::decodeRecord(stored, tags, dna3::JointAttribute::TranslationX), map),
                              tags,
                              dna3::JointAttribute::TranslationX);
}

tdm::fvec3 remapped(impl::JointScales, const tdm::fvec3& stored, const dna3::JointAttribute3& tags, const tdm::basis_map& map) {
    return impl::encodeRecord(tdm::remap_scale(impl::decodeRecord(stored, tags, dna3::JointAttribute::ScaleX), map),
                              tags,
                              dna3::JointAttribute::ScaleX);
}

tdm::fvec4 remapped(impl::JointRotations,
                    const tdm::fvec4& stored,
                    const dna3::JointAttribute4& tags,
                    const tdm::basis_map& map) {
    return remapStoredRotation(stored, tags, map);
}

tdm::fvec4 remapped(impl::SplitJointRotations,
                    const tdm::fvec4& stored,
                    const dna3::JointAttribute4& tags,
                    const tdm::basis_map& map) {
    return remapStoredRotation(stored, tags, map);
}

// What an undeclared source is asked: stops the walk at the first column it
// is handed, or table whose shape a conversion refuses.
struct FirstColumn {
    template<typename TShape>
    bool shape(TShape valid) {
        return valid();
    }

    template<typename TKind, typename TAcquire>
    bool column(TKind, TAcquire) {
        return false;
    }

    template<typename TKind, typename TIds, typename TTags, typename TAcquire>
    bool tagged(TKind, TIds, TTags, TAcquire) {
        return false;
    }

    template<typename TAcquire>
    bool twistWeights(n2io::Buffer<const dna3::TwistAxis>, n2io::Buffer<n2io::Buffer<const dna3::TwistWeight>>, TAcquire) {
        return false;
    }

    template<typename TJoints, typename TTable>
    bool rows(impl::RowReading, n2io::Buffer<const dna3::JointAttribute>, n2io::LengthType, TJoints, TTable) {
        return false;
    }

    template<typename TAcquire>
    bool faces(const n2io::Proxy<const dna3::MeshGeometry>&, TAcquire) {
        return false;
    }
};

// Stops the walk at what the conversion refuses before it writes: a row
// tag with no component, a table shape its check refuses, or - where faces
// reverse - a face the reversal cannot address.
struct Preflight {
    bool reverseFaces;

    template<typename TShape>
    bool shape(TShape valid) {
        return valid();
    }

    template<typename TKind, typename TAcquire>
    bool column(TKind, TAcquire) {
        return true;
    }

    template<typename TKind, typename TIds, typename TTags, typename TAcquire>
    bool tagged(TKind, TIds, TTags, TAcquire) {
        return true;
    }

    template<typename TAcquire>
    bool twistWeights(n2io::Buffer<const dna3::TwistAxis>, n2io::Buffer<n2io::Buffer<const dna3::TwistWeight>>, TAcquire) {
        return true;
    }

    template<typename TJoints, typename TTable>
    bool rows(impl::RowReading, n2io::Buffer<const dna3::JointAttribute> attributes, n2io::LengthType, TJoints, TTable) {
        return rowsStorable(attributes);
    }

    template<typename TAcquire>
    bool faces(const n2io::Proxy<const dna3::MeshGeometry>& mesh, TAcquire) {
        return !reverseFaces || faceShapeValid(mesh);
    }
};

template<typename T, typename TKind>
void remapEach(n2io::Buffer<T> values, TKind kind, const tdm::basis_map& map) {
    const auto length = values.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        values[i] = remapped(kind, values[i], map);
    }
}

// A point and a direction, of the rig's space or of a joint's frame, convert
// alike under a signed axis permutation.
void remapVectors(n2io::Buffer<tdm::fvec3> values, const tdm::basis_map& map) {
    const auto length = values.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        values[i] = tdm::remap_position(values[i], map);
    }
}

// Converts in place what it is handed and never stops the walk.
struct RemapColumns {
    tdm::basis_map map;
    bool reverseFaces;

    template<typename TAcquire>
    bool column(impl::RigPoints, TAcquire acquire) {
        remapVectors(acquire(), map);
        return true;
    }

    template<typename TAcquire>
    bool column(impl::RigDirections, TAcquire acquire) {
        remapVectors(acquire(), map);
        return true;
    }

    template<typename TAcquire>
    bool column(impl::JointDirections, TAcquire acquire) {
        remapVectors(acquire(), map);
        return true;
    }

    template<typename TShape>
    bool shape(TShape) {
        return true;
    }

    template<typename TKind, typename TAcquire>
    bool column(TKind kind, TAcquire acquire) {
        remapEach(acquire(), kind, map);
        return true;
    }

    template<typename TKind, typename TIds, typename TTags, typename TAcquire>
    bool tagged(TKind kind, TIds, TTags tags, TAcquire acquire) {
        auto records = acquire();
        const auto length = records.length();
        for (n2io::LengthType i = 0; i < length; ++i) {
            records[i] = remapped(kind, records[i], impl::tagsAt(tags, i), map);
        }
        return true;
    }

    // A twist whose stored angle flips sign swaps its per-sign weights; the
    // column is fetched on the first such twist.
    template<typename TAcquire>
    bool twistWeights(n2io::Buffer<const dna3::TwistAxis> axes,
                      n2io::Buffer<n2io::Buffer<const dna3::TwistWeight>> stored,
                      TAcquire acquire) {
        const auto numEntries = axes.length() < stored.length() ? axes.length() : stored.length();
        n2io::Buffer<n2io::Buffer<dna3::TwistWeight>> weights;
        for (n2io::LengthType i = 0; i < numEntries; ++i) {
            if (stored[i].length() == 0u || !twistAngleFlipsSign(axes[i], map)) {
                continue;
            }
            if (!weights) {
                weights = acquire();
            }
            auto row = weights[i];
            const auto numRows = row.length();
            for (n2io::LengthType k = 0; k < numRows; ++k) {
                const auto weight = row[k];
                row[k] = dna3::TwistWeight{weight.negative, weight.positive};
            }
        }
        return true;
    }

    template<typename TJoints, typename TTable>
    bool rows(impl::RowReading,
              n2io::Buffer<const dna3::JointAttribute>,
              n2io::LengthType numCols,
              TJoints,
              TTable acquireTable) {
        const auto table = acquireTable();
        remapRows(table.attributes(), table.deltas(), numCols, map);
        return true;
    }

    template<typename TAcquire>
    bool faces(const n2io::Proxy<const dna3::MeshGeometry>&, TAcquire acquire) {
        if (reverseFaces) {
            reverseFaceWinding(acquire());
        }
        return true;
    }
};

dna3::FaceWinding invertWinding(dna3::FaceWinding winding) {
    if (winding == dna3::FaceWinding::CCW) {
        return dna3::FaceWinding::CW;
    }
    if (winding == dna3::FaceWinding::CW) {
        return dna3::FaceWinding::CCW;
    }
    return winding;
}

}  // namespace

namespace impl {

BasisChange preflightCoordinateSystem(const dna3::Fragment& fragment,
                                      const tdm::coord_sys& target,
                                      tdm::rot_seq targetSequence,
                                      const tdm::rot_sign& targetSigns,
                                      dna3::FaceWinding targetWinding,
                                      const pma::PolyAllocator<char>& alloc) {
    BasisChange change{Result{}, tdm::basis_map{}, false, dna3::FaceWinding::Invalid, makeVec<std::uint32_t>(alloc)};
    if (!target.valid<float>() || !rotationConventionKnown(targetSequence, targetSigns) || !faceWindingKnown(targetWinding)) {
        change.verdict.status = Status::InvalidTarget;
        return change;
    }
    const auto descriptor = fragment.descriptor();
    const auto source = descriptor.coordinateSystem();
    if (!source.valid<float>() || !rotationConventionKnown(descriptor.rotationSequence(), descriptor.rotationSigns())) {
        const bool holdsNothing = impl::forEachFrameColumn(fragment, chunkIds(fragment, alloc), FirstColumn{});
        change.verdict.status = holdsNothing ? Status::Ok : Status::InvalidSource;
        return change;
    }
    change.map = tdm::basis_map::from<float>(source,
                                             descriptor.rotationSequence(),
                                             descriptor.rotationSigns(),
                                             target,
                                             targetSequence,
                                             targetSigns);
    if (!change.map.valid()) {
        change.verdict.status = Status::InvalidRotationSequence;
        return change;
    }
    const auto srcWinding = descriptor.faceWindingOrder();
    // Invalid target winding keeps the source's declaration.
    change.winding = targetWinding != dna3::FaceWinding::Invalid ? targetWinding : srcWinding;
    if (source == target && descriptor.rotationSigns() == targetSigns && srcWinding == change.winding) {
        return change;
    }
    // An orientation-reversing basis flips the source winding's meaning.
    // Faces reverse whenever that disagrees with the target winding; an
    // undeclared winding on either side falls back to reversing on the
    // handedness change itself.
    const bool preservesOrientation = change.map.determinant == tdm::sign::positive;
    const auto srcWindingInDst = preservesOrientation ? srcWinding : invertWinding(srcWinding);
    const bool windingDeclared = srcWindingInDst != dna3::FaceWinding::Invalid && change.winding != dna3::FaceWinding::Invalid;
    change.reverseFaces = windingDeclared ? srcWindingInDst != change.winding : !preservesOrientation;
    change.residentIds = chunkIds(fragment, alloc);
    const bool basisChanges = !(source == target);
    const bool sequenceChanges = descriptor.rotationSequence() != targetSequence;
    const bool signsChange = !(descriptor.rotationSigns() == targetSigns);
    const auto unnamed =
        [basisChanges, sequenceChanges, signsChange](const n2io::Proxy<const dna3::MLTransformScatter>& scatter) {
            return (basisChanges && !scatter.coordinateSystem().valid<float>()) ||
                   (((sequenceChanges && !tdm::rot_seq_valid(scatter.rotationSequence())) ||
                     (signsChange && !rotationSignsKnown(scatter.rotationSigns()))) &&
                    anyRowOf(scatter.outputAttributes(), kEulerFamily));
        };
    if (anyTransformScatter(fragment, change.residentIds, unnamed)) {
        change.verdict.status = Status::InvalidSource;
        return change;
    }
    if (!impl::forEachFrameColumn(fragment, change.residentIds, Preflight{change.reverseFaces})) {
        change.verdict.status = Status::InvalidDeltaRow;
        return change;
    }
    change.verdict.data = 1u;
    return change;
}

}  // namespace impl

namespace {

// One fragment's conversion; every refusal is decided before the first
// write.
Result convertCoordinateSystem(dna3::Fragment& fragment,
                               const tdm::coord_sys& target,
                               tdm::rot_seq targetSequence,
                               const tdm::rot_sign& targetSigns,
                               dna3::FaceWinding targetWinding,
                               const pma::PolyAllocator<char>& alloc) {
    const impl::BasisChange change =
        impl::preflightCoordinateSystem(fragment, target, targetSequence, targetSigns, targetWinding, alloc);
    if (change.verdict.status != Status::Ok || change.verdict.data == 0u) {
        return change.verdict;
    }
    N2IO_UNUSED(impl::forEachFrameColumn(fragment, change.residentIds, RemapColumns{change.map, change.reverseFaces}));

    auto mutableDescriptor = fragment.descriptor();
    mutableDescriptor.setCoordinateSystem(target);
    mutableDescriptor.setRotationSequence(targetSequence);
    mutableDescriptor.setRotationSigns(targetSigns);
    if (change.winding != dna3::FaceWinding::Invalid) {
        mutableDescriptor.setFaceWindingOrder(change.winding);
    }
    return change.verdict;
}

}  // namespace

tdm::rot_seq detectRotationSequence(tdm::coord_sys source, tdm::rot_seq sourceSequence, tdm::coord_sys target) {
    const auto detected = tdm::detect_rotation_sequence<float>(source, sourceSequence, target);
    return tdm::rot_seq_valid(detected) ? detected : sourceSequence;
}

Result convertCoordinateSystem(dna3::Fragment* fragment,
                               tdm::coord_sys target,
                               tdm::rot_seq targetSequence,
                               tdm::rot_sign targetSigns,
                               dna3::FaceWinding targetWinding,
                               dna3::MemoryResource* memRes) {
    if (fragment == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (!impl::isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0u};
    }
    const pma::PolyAllocator<char> alloc{memRes};
    return convertCoordinateSystem(*fragment, target, targetSequence, targetSigns, targetWinding, alloc);
}

Result convertCoordinateSystem(dna3::DNA* dna,
                               tdm::coord_sys target,
                               tdm::rot_seq targetSequence,
                               tdm::rot_sign targetSigns,
                               dna3::FaceWinding targetWinding,
                               dna3::MemoryResource* memRes) {
    return impl::convertAcrossSet(
        dna,
        memRes,
        [&](const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
            return impl::preflightCoordinateSystem(fragment, target, targetSequence, targetSigns, targetWinding, alloc).verdict;
        },
        [&](dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
            return convertCoordinateSystem(fragment, target, targetSequence, targetSigns, targetWinding, alloc);
        });
}

}  // namespace dna3algo
