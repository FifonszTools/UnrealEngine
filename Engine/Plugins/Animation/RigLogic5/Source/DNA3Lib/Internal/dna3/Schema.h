// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/Schema.h> (author tier) is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

// Author-tier wire schema (UnitDefs + `dna3::format::DNASchema`): extension
// authors build `ExtendedSchema<DNASchema, MyUnits...>` from it; consumers
// never see it. It carries the wire enums' n2io::EnumOf descriptions.

#include "dna3/DNA.h"
#include "dna3/EnumReflect.h"
#include "dna3/Types.h"
#include "dna3/views/AnimatedMapMappings.h"
#include "dna3/views/ExpressionPhaseMeshDeformations.h"
#include "dna3/views/GUIToRawMappings.h"
#include "dna3/views/MeshBlendShapeChannelMappings.h"
#include "dna3/views/MeshShaderAssignments.h"
#include "dna3/views/SplitJoints.h"

#include <n2io/Buffer.h>
#include <n2io/Manifest.h>
#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>

#include <pma/PolyAllocator.h>
#include <pma/resources/AlignedMemoryResource.h>

#include <tdm/CoordSys.h>
#include <tdm/Types.h>
#include <tdm/Vec.h>

// The entries are consumer API (`Buffer<GUIToRawMapping>` and friends come off
// the public views), so their field enumeration lives here, in the header every
// Unit-naming TU includes: a walk that cannot see a specialization refuses the
// entry at compile time. None owns a relative offset, so the layout machinery
// keeps them as leaves (no per-element layout-init walk on `vertexLayouts`).
// The sizeof assertions below are the drift guard: appending a field changes the
// size and trips them where the field list needs the same edit.

// The mapping records declare their Targets ahead of the unit tier.
namespace dna3 {
namespace format {
struct AnimatedMapIdTableUnit;
struct BlendShapeChannelIdTableUnit;
struct ExpressionPhaseIdTableUnit;
struct GUIControlIdTableUnit;
struct GUIIdTableUnit;
struct MeshIdTableUnit;
struct RawControlIdTableUnit;
struct ShaderIdTableUnit;

// The allocator of every byte block n2io reads as an image, a streamed
// unit's included: its first byte starts the alignment every unit offset
// of an image keeps, so a kernel's 64-byte load from a unit's start does
// not fault. PolyAllocator<char>'s default alignment, alignof(void*), is 4
// on a 32-bit target, and a pma resource honouring exactly the requested
// alignment (Aligned, Arena) hands back no more; with no resource given the
// blocks come from pma::AlignedMemoryResource, since pma's default resource
// does not honour an alignment.
using ImageAllocator = pma::PolyAllocator<char, N2IO_DEFAULT_ALIGNMENT, pma::AlignedMemoryResource>;
}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<tdm::fvec2> {
    // Element descriptors of tdm's `values` array spell their access by hand:
    // no member pointer names an array element, so none derives from Field.
    struct X {
        using Owner = tdm::fvec2;
        using Value = float;
        static const std::size_t kOffset = offsetof(tdm::fvec2, values) + 0 * sizeof(float);
        static constexpr const char* name() {
            return "x";
        }
        static Value& of(Owner& o) {
            return o.values[0];
        }
        static const Value& of(const Owner& o) {
            return o.values[0];
        }
    };
    struct Y {
        using Owner = tdm::fvec2;
        using Value = float;
        static const std::size_t kOffset = offsetof(tdm::fvec2, values) + 1 * sizeof(float);
        static constexpr const char* name() {
            return "y";
        }
        static Value& of(Owner& o) {
            return o.values[1];
        }
        static const Value& of(const Owner& o) {
            return o.values[1];
        }
    };
    using Fields = reflect::FieldList<X, Y>;
};

// One descriptor per vector length, whatever the element: tdm's float
// vectors and the JointAttribute tag vectors walk the same fields.
template<typename T>
struct Reflect<tdm::vec<3, T>> {
    struct X {
        using Owner = tdm::vec<3, T>;
        using Value = T;
        static const std::size_t kOffset = offsetof(Owner, values) + 0 * sizeof(T);
        static constexpr const char* name() {
            return "x";
        }
        static Value& of(Owner& o) {
            return o.values[0];
        }
        static const Value& of(const Owner& o) {
            return o.values[0];
        }
    };
    struct Y {
        using Owner = tdm::vec<3, T>;
        using Value = T;
        static const std::size_t kOffset = offsetof(Owner, values) + 1 * sizeof(T);
        static constexpr const char* name() {
            return "y";
        }
        static Value& of(Owner& o) {
            return o.values[1];
        }
        static const Value& of(const Owner& o) {
            return o.values[1];
        }
    };
    struct Z {
        using Owner = tdm::vec<3, T>;
        using Value = T;
        static const std::size_t kOffset = offsetof(Owner, values) + 2 * sizeof(T);
        static constexpr const char* name() {
            return "z";
        }
        static Value& of(Owner& o) {
            return o.values[2];
        }
        static const Value& of(const Owner& o) {
            return o.values[2];
        }
    };
    using Fields = reflect::FieldList<X, Y, Z>;
};

template<typename T>
struct Reflect<tdm::vec<4, T>> {
    struct X {
        using Owner = tdm::vec<4, T>;
        using Value = T;
        static const std::size_t kOffset = offsetof(Owner, values) + 0 * sizeof(T);
        static constexpr const char* name() {
            return "x";
        }
        static Value& of(Owner& o) {
            return o.values[0];
        }
        static const Value& of(const Owner& o) {
            return o.values[0];
        }
    };
    struct Y {
        using Owner = tdm::vec<4, T>;
        using Value = T;
        static const std::size_t kOffset = offsetof(Owner, values) + 1 * sizeof(T);
        static constexpr const char* name() {
            return "y";
        }
        static Value& of(Owner& o) {
            return o.values[1];
        }
        static const Value& of(const Owner& o) {
            return o.values[1];
        }
    };
    struct Z {
        using Owner = tdm::vec<4, T>;
        using Value = T;
        static const std::size_t kOffset = offsetof(Owner, values) + 2 * sizeof(T);
        static constexpr const char* name() {
            return "z";
        }
        static Value& of(Owner& o) {
            return o.values[2];
        }
        static const Value& of(const Owner& o) {
            return o.values[2];
        }
    };
    struct W {
        using Owner = tdm::vec<4, T>;
        using Value = T;
        static const std::size_t kOffset = offsetof(Owner, values) + 3 * sizeof(T);
        static constexpr const char* name() {
            return "w";
        }
        static Value& of(Owner& o) {
            return o.values[3];
        }
        static const Value& of(const Owner& o) {
            return o.values[3];
        }
    };
    using Fields = reflect::FieldList<X, Y, Z, W>;
};

// Convention composites (three int-backed enums each): without Reflect
// visibility an unvisited convention field survives a byte-order swap
// byte-reversed.
template<>
struct Reflect<tdm::coord_sys> {
    struct X : Field<tdm::coord_sys, decltype(tdm::coord_sys::x), &tdm::coord_sys::x> {
        static const std::size_t kOffset = offsetof(tdm::coord_sys, x);
        static constexpr const char* name() {
            return "x";
        }
    };
    struct Y : Field<tdm::coord_sys, decltype(tdm::coord_sys::y), &tdm::coord_sys::y> {
        static const std::size_t kOffset = offsetof(tdm::coord_sys, y);
        static constexpr const char* name() {
            return "y";
        }
    };
    struct Z : Field<tdm::coord_sys, decltype(tdm::coord_sys::z), &tdm::coord_sys::z> {
        static const std::size_t kOffset = offsetof(tdm::coord_sys, z);
        static constexpr const char* name() {
            return "z";
        }
    };
    using Fields = reflect::FieldList<X, Y, Z>;
};

template<>
struct Reflect<tdm::rot_sign> {
    struct X : Field<tdm::rot_sign, decltype(tdm::rot_sign::x), &tdm::rot_sign::x> {
        static const std::size_t kOffset = offsetof(tdm::rot_sign, x);
        static constexpr const char* name() {
            return "x";
        }
    };
    struct Y : Field<tdm::rot_sign, decltype(tdm::rot_sign::y), &tdm::rot_sign::y> {
        static const std::size_t kOffset = offsetof(tdm::rot_sign, y);
        static constexpr const char* name() {
            return "y";
        }
    };
    struct Z : Field<tdm::rot_sign, decltype(tdm::rot_sign::z), &tdm::rot_sign::z> {
        static const std::size_t kOffset = offsetof(tdm::rot_sign, z);
        static constexpr const char* name() {
            return "z";
        }
    };
    using Fields = reflect::FieldList<X, Y, Z>;
};

template<>
struct Reflect<dna3::VertexLayout> {
    struct PositionIndex
        : Field<dna3::VertexLayout, decltype(dna3::VertexLayout::positionIndex), &dna3::VertexLayout::positionIndex> {
        static const std::size_t kOffset = offsetof(dna3::VertexLayout, positionIndex);
        static constexpr const char* name() {
            return "positionIndex";
        }
    };
    struct UvIndex : Field<dna3::VertexLayout, decltype(dna3::VertexLayout::uvIndex), &dna3::VertexLayout::uvIndex> {
        static const std::size_t kOffset = offsetof(dna3::VertexLayout, uvIndex);
        static constexpr const char* name() {
            return "uvIndex";
        }
    };
    struct NormalIndex : Field<dna3::VertexLayout, decltype(dna3::VertexLayout::normalIndex), &dna3::VertexLayout::normalIndex> {
        static const std::size_t kOffset = offsetof(dna3::VertexLayout, normalIndex);
        static constexpr const char* name() {
            return "normalIndex";
        }
    };
    using Fields = reflect::FieldList<PositionIndex, UvIndex, NormalIndex>;
};

template<>
struct Reflect<dna3::TwistWeight> {
    struct Positive : Field<dna3::TwistWeight, decltype(dna3::TwistWeight::positive), &dna3::TwistWeight::positive> {
        static const std::size_t kOffset = offsetof(dna3::TwistWeight, positive);
        static constexpr const char* name() {
            return "positive";
        }
    };
    struct Negative : Field<dna3::TwistWeight, decltype(dna3::TwistWeight::negative), &dna3::TwistWeight::negative> {
        static const std::size_t kOffset = offsetof(dna3::TwistWeight, negative);
        static constexpr const char* name() {
            return "negative";
        }
    };
    using Fields = reflect::FieldList<Positive, Negative>;
};

template<>
struct Reflect<dna3::TransformOffset> {
    struct Translation
        : Field<dna3::TransformOffset, decltype(dna3::TransformOffset::translation), &dna3::TransformOffset::translation> {
        static const std::size_t kOffset = offsetof(dna3::TransformOffset, translation);
        static constexpr const char* name() {
            return "translation";
        }
    };
    struct Rotation : Field<dna3::TransformOffset, decltype(dna3::TransformOffset::rotation), &dna3::TransformOffset::rotation> {
        static const std::size_t kOffset = offsetof(dna3::TransformOffset, rotation);
        static constexpr const char* name() {
            return "rotation";
        }
    };
    struct Scale : Field<dna3::TransformOffset, decltype(dna3::TransformOffset::scale), &dna3::TransformOffset::scale> {
        static const std::size_t kOffset = offsetof(dna3::TransformOffset, scale);
        static constexpr const char* name() {
            return "scale";
        }
    };
    using Fields = reflect::FieldList<Translation, Rotation, Scale>;
};

template<>
struct Reflect<dna3::AnimatedMapMapping> {
    struct ControlId
        : Field<dna3::AnimatedMapMapping, decltype(dna3::AnimatedMapMapping::controlId), &dna3::AnimatedMapMapping::controlId> {
        using Column = RefColumn<ControlId>;
        using Reference = ReferenceSpec<CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::AnimatedMapMapping, controlId);
        static constexpr const char* name() {
            return "controlId";
        }
    };
    struct AnimatedMapId : Field<dna3::AnimatedMapMapping,
                                 decltype(dna3::AnimatedMapMapping::animatedMapId),
                                 &dna3::AnimatedMapMapping::animatedMapId> {
        using Column = RefColumn<AnimatedMapId>;
        using Reference = ReferenceSpec<Target<dna3::format::AnimatedMapIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::AnimatedMapMapping, animatedMapId);
        static constexpr const char* name() {
            return "animatedMapId";
        }
    };
    struct FromValue
        : Field<dna3::AnimatedMapMapping, decltype(dna3::AnimatedMapMapping::fromValue), &dna3::AnimatedMapMapping::fromValue> {
        static const std::size_t kOffset = offsetof(dna3::AnimatedMapMapping, fromValue);
        static constexpr const char* name() {
            return "fromValue";
        }
    };
    struct ToValue
        : Field<dna3::AnimatedMapMapping, decltype(dna3::AnimatedMapMapping::toValue), &dna3::AnimatedMapMapping::toValue> {
        static const std::size_t kOffset = offsetof(dna3::AnimatedMapMapping, toValue);
        static constexpr const char* name() {
            return "toValue";
        }
    };
    struct Slope : Field<dna3::AnimatedMapMapping, decltype(dna3::AnimatedMapMapping::slope), &dna3::AnimatedMapMapping::slope> {
        static const std::size_t kOffset = offsetof(dna3::AnimatedMapMapping, slope);
        static constexpr const char* name() {
            return "slope";
        }
    };
    struct Cut : Field<dna3::AnimatedMapMapping, decltype(dna3::AnimatedMapMapping::cut), &dna3::AnimatedMapMapping::cut> {
        static const std::size_t kOffset = offsetof(dna3::AnimatedMapMapping, cut);
        static constexpr const char* name() {
            return "cut";
        }
    };
    using Fields = reflect::FieldList<ControlId, AnimatedMapId, FromValue, ToValue, Slope, Cut>;
};

template<>
struct Reflect<dna3::ExpressionPhaseMeshDeformation> {
    struct ExpressionPhaseId : Field<dna3::ExpressionPhaseMeshDeformation,
                                     decltype(dna3::ExpressionPhaseMeshDeformation::expressionPhaseId),
                                     &dna3::ExpressionPhaseMeshDeformation::expressionPhaseId> {
        using Column = RefColumn<ExpressionPhaseId>;
        using Reference = ReferenceSpec<Target<dna3::format::ExpressionPhaseIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::ExpressionPhaseMeshDeformation, expressionPhaseId);
        static constexpr const char* name() {
            return "expressionPhaseId";
        }
    };
    struct MeshId : Field<dna3::ExpressionPhaseMeshDeformation,
                          decltype(dna3::ExpressionPhaseMeshDeformation::meshId),
                          &dna3::ExpressionPhaseMeshDeformation::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::ExpressionPhaseMeshDeformation, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct DeformationTypeField : Field<dna3::ExpressionPhaseMeshDeformation,
                                        decltype(dna3::ExpressionPhaseMeshDeformation::deformationType),
                                        &dna3::ExpressionPhaseMeshDeformation::deformationType> {
        static const std::size_t kOffset = offsetof(dna3::ExpressionPhaseMeshDeformation, deformationType);
        static constexpr const char* name() {
            return "deformationType";
        }
    };
    using Fields = reflect::FieldList<ExpressionPhaseId, MeshId, DeformationTypeField>;
};

template<>
struct Reflect<dna3::GUIToRawMapping> {
    struct GuiId : Field<dna3::GUIToRawMapping, decltype(dna3::GUIToRawMapping::guiId), &dna3::GUIToRawMapping::guiId> {
        using Column = RefColumn<GuiId>;
        using Reference = ReferenceSpec<Target<dna3::format::GUIIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::GUIToRawMapping, guiId);
        static constexpr const char* name() {
            return "guiId";
        }
    };
    struct GuiControlId
        : Field<dna3::GUIToRawMapping, decltype(dna3::GUIToRawMapping::guiControlId), &dna3::GUIToRawMapping::guiControlId> {
        using Column = RefColumn<GuiControlId>;
        using Reference = ReferenceSpec<Target<dna3::format::GUIControlIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::GUIToRawMapping, guiControlId);
        static constexpr const char* name() {
            return "guiControlId";
        }
    };
    struct RawControlId
        : Field<dna3::GUIToRawMapping, decltype(dna3::GUIToRawMapping::rawControlId), &dna3::GUIToRawMapping::rawControlId> {
        using Column = RefColumn<RawControlId>;
        using Reference = ReferenceSpec<Target<dna3::format::RawControlIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::GUIToRawMapping, rawControlId);
        static constexpr const char* name() {
            return "rawControlId";
        }
    };
    struct FromValue
        : Field<dna3::GUIToRawMapping, decltype(dna3::GUIToRawMapping::fromValue), &dna3::GUIToRawMapping::fromValue> {
        static const std::size_t kOffset = offsetof(dna3::GUIToRawMapping, fromValue);
        static constexpr const char* name() {
            return "fromValue";
        }
    };
    struct ToValue : Field<dna3::GUIToRawMapping, decltype(dna3::GUIToRawMapping::toValue), &dna3::GUIToRawMapping::toValue> {
        static const std::size_t kOffset = offsetof(dna3::GUIToRawMapping, toValue);
        static constexpr const char* name() {
            return "toValue";
        }
    };
    struct Slope : Field<dna3::GUIToRawMapping, decltype(dna3::GUIToRawMapping::slope), &dna3::GUIToRawMapping::slope> {
        static const std::size_t kOffset = offsetof(dna3::GUIToRawMapping, slope);
        static constexpr const char* name() {
            return "slope";
        }
    };
    struct Cut : Field<dna3::GUIToRawMapping, decltype(dna3::GUIToRawMapping::cut), &dna3::GUIToRawMapping::cut> {
        static const std::size_t kOffset = offsetof(dna3::GUIToRawMapping, cut);
        static constexpr const char* name() {
            return "cut";
        }
    };
    using Fields = reflect::FieldList<GuiId, GuiControlId, RawControlId, FromValue, ToValue, Slope, Cut>;
};

template<>
struct Reflect<dna3::MeshBlendShapeChannelMapping> {
    struct MeshId : Field<dna3::MeshBlendShapeChannelMapping,
                          decltype(dna3::MeshBlendShapeChannelMapping::meshId),
                          &dna3::MeshBlendShapeChannelMapping::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::MeshBlendShapeChannelMapping, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct BlendShapeChannelId : Field<dna3::MeshBlendShapeChannelMapping,
                                       decltype(dna3::MeshBlendShapeChannelMapping::blendShapeChannelId),
                                       &dna3::MeshBlendShapeChannelMapping::blendShapeChannelId> {
        using Column = RefColumn<BlendShapeChannelId>;
        using Reference = ReferenceSpec<Target<dna3::format::BlendShapeChannelIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::MeshBlendShapeChannelMapping, blendShapeChannelId);
        static constexpr const char* name() {
            return "blendShapeChannelId";
        }
    };
    using Fields = reflect::FieldList<MeshId, BlendShapeChannelId>;
};

template<>
struct Reflect<dna3::MeshShaderAssignment> {
    struct MeshId
        : Field<dna3::MeshShaderAssignment, decltype(dna3::MeshShaderAssignment::meshId), &dna3::MeshShaderAssignment::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::MeshShaderAssignment, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct ShaderId : Field<dna3::MeshShaderAssignment,
                            decltype(dna3::MeshShaderAssignment::shaderId),
                            &dna3::MeshShaderAssignment::shaderId> {
        using Column = RefColumn<ShaderId>;
        using Reference = ReferenceSpec<Target<dna3::format::ShaderIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::MeshShaderAssignment, shaderId);
        static constexpr const char* name() {
            return "shaderId";
        }
    };
    using Fields = reflect::FieldList<MeshId, ShaderId>;
};

}  // namespace n2io

static_assert(sizeof(tdm::fvec2) == 8u, "tdm::fvec2 changed shape - update its Reflect specialization's field list");
static_assert(sizeof(tdm::fvec3) == 12u, "tdm::fvec3 changed shape - update its Reflect specialization's field list");
static_assert(sizeof(tdm::fvec4) == 16u, "tdm::fvec4 changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::JointAttribute3) == 3u,
              "dna3::JointAttribute3 changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::JointAttribute4) == 4u,
              "dna3::JointAttribute4 changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::VertexLayout) == 12u,
              "dna3::VertexLayout changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::TwistWeight) == 8u,
              "dna3::TwistWeight changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::TransformOffset) == 40u,
              "dna3::TransformOffset changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::AnimatedMapMapping) == 48u,
              "dna3::AnimatedMapMapping changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::ExpressionPhaseMeshDeformation) == 40u,
              "dna3::ExpressionPhaseMeshDeformation changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::GUIToRawMapping) == 64u,
              "dna3::GUIToRawMapping changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::MeshBlendShapeChannelMapping) == 32u,
              "dna3::MeshBlendShapeChannelMapping changed shape - update its Reflect specialization's field list");
static_assert(sizeof(dna3::MeshShaderAssignment) == 32u,
              "dna3::MeshShaderAssignment changed shape - update its Reflect specialization's field list");

namespace dna3 {

// One delta group's rows at the enclosing LOD, a record of
// `DeltaBlockUnit`: `deltaGroupId` names the group (`DeltaGroupIdTableUnit`),
// `controlIds` the block's ordered columns (controls of any driving
// flavour: Raw, PSD, ML, RBF, Extension; each named once), `jointIds` the
// output joints with `attributes` parallel to them; `deltas` is the
// row-major [jointIds.length x controlIds.length] matrix whose row r
// belongs to (jointIds[r], attributes[r]) and whose column c to
// controlIds[c], shaped by the two anchors' cascade (a row goes with its
// joint, a column with its control). A group holds at most one block per
// unit; a group with no rows at a LOD needs no block there. Blocks of one
// group may differ in columns - no agreement across blocks is required or
// checked; the group's full column set is the join of its blocks in
// dna3algo::coarser order of their chunks' sets (dna3algo::deltaGroupControls).
// The attribute's family is the row's representation: a Euler row is an
// angle in the rig's rotation measure and order, a quaternion row a
// unit-quaternion component whose all-zero record reads as the identity
// rotation by rule (an elided column is the identity). One joint's rows of
// one component - translation, rotation or scale - live in one block of
// the fragment, so a component has one block writing it and a block's
// rotation rows are the joint's whole delta rotation, which a consumer
// holding quaternions converts from that block alone (Euler rows in two
// blocks would compose as two rotations where the sum of their angles is
// one). The table's fact, independent of the
// joint's `neutralRotationAttributes` (its neutral record); the evaluator
// converts between the two.
struct DeltaBlock {
    n2io::PersistentId deltaGroupId;
    n2io::Array<n2io::PersistentId> jointIds;
    n2io::Array<dna3::JointAttribute> attributes;
    n2io::Array<n2io::PersistentId> controlIds;
    n2io::Array<float> deltas;
};
static_assert(sizeof(DeltaBlock) == 80u, "dna3::DeltaBlock changed shape - update its Reflect specialization's field list");

// Per-vertex symmetry for one mesh. `vertexPairings[v]` is the paired vertex
// (== v when unpaired); invariant `vertexPairings[vertexPairings[v]] == v`.
// Editor data.
struct MeshSymmetry {
    n2io::PersistentId meshId;
    n2io::Array<std::uint32_t> vertexPairings;
    n2io::Array<dna3::SymmetrySide> vertexSides;
};

// Per-vertex split-map weight mask for one (splitMap, mesh) pair; a splitMap
// may carry a distinct mask per mesh.
struct SplitMapMask {
    n2io::PersistentId splitMapId;
    n2io::PersistentId meshId;
    n2io::Array<float> weights;  // per-vertex, in [0, 1]
};

// All blend-shape targets of one mesh at one LOD, compressed-sparse like
// `MeshSkin`: target t is the `targetLengths[t]` entries starting at
// `targetOffsets[t]` in each pool and drives channel `blendShapeChannelIds[t]`
// (blendShapeChannelIds, targetOffsets and targetLengths are one anchor group, one
// entry per target). Contract, checked by dna3algo::validate: pools packed -
// `targetOffsets` is the exclusive prefix sum of `targetLengths` and
// `vertexIndices.length() == deltas.length() == sum(targetLengths)`
// (BlendShapeTargetPoolUnpacked, BlendShapeTargetColumnLength); every
// `vertexIndices` entry is a vertex of the mesh
// (BlendShapeTargetIndexRange) and is ascending within its target, so a
// sparse apply is one merge along the vertex axis
// (BlendShapeTargetVertexOrder). One entry per mesh rather than per
// (mesh, channel) so each pool is sized with one resize.
struct BlendShapeTarget {
    n2io::PersistentId meshId;
    n2io::Array<n2io::PersistentId> blendShapeChannelIds;
    n2io::Array<std::uint32_t> targetOffsets;
    n2io::Array<std::uint32_t> targetLengths;
    n2io::Array<std::uint32_t> vertexIndices;  // flat pool
    n2io::Array<tdm::fvec3> deltas;            // flat pool, parallel to vertexIndices
};

// Per-vertex skin influences of one mesh at one LOD. Compressed-sparse: flat
// `weights` / `jointIds` pools plus per-vertex (offset, length) lookup - vertex
// v's influences are the `influenceLengths[v]` entries starting at
// `influenceOffsets[v]`. Contract, checked by dna3algo::validate: pools
// packed - `influenceOffsets` is the exclusive prefix sum of
// `influenceLengths` and `weights.length() == jointIds.length() ==
// sum(influenceLengths)` (SkinWeightPoolUnpacked, SkinWeightColumnLength);
// one span per mesh vertex; each vertex's weights sum to 1.0, a warning only
// (SkinWeightSumNotNormalized) since consumers normalize. The layout stores
// exactly the influences present, gives O(1) access to a vertex's slice, and
// authors in a fixed number of resizes per mesh - a per-vertex nested array
// is O(vertices^2) in cross-unit shifts. The per-mesh influence cap lives on
// `MeshIdTableUnit` so it survives skin-weight filtering.
struct MeshSkin {
    n2io::PersistentId meshId;
    n2io::Array<std::uint32_t> influenceOffsets;  // length = vertex count
    n2io::Array<std::uint32_t> influenceLengths;  // length = vertex count
    n2io::Array<float> weights;                   // flat pool
    n2io::Array<n2io::PersistentId> jointIds;     // flat pool, parallel to weights; a removed joint's cell stays null,
                                                  // addressed by the CSR lookup, so reclaiming it is the consumer's
                                                  // pass over the four buffers
};

// All vertex data of one mesh at one LOD. Per-attribute record pools
// (`positions`, `normals`, `uvs`) are independently sized; `vertexLayouts`
// welds them. Faces are ragged n-gons in the `MeshSkin` compressed-sparse
// layout: face f is `faceVertexLayoutIndices[faceOffsets[f] .. +faceLengths[f])`,
// each entry an index into `vertexLayouts`. Contract, checked by
// dna3algo::validate: pool packed - `faceOffsets` is the exclusive prefix
// sum of `faceLengths` and `faceVertexLayoutIndices.length() ==
// sum(faceLengths)` (MeshGeometryPoolUnpacked).
struct MeshGeometry {
    n2io::PersistentId meshId;
    n2io::Array<tdm::fvec3> positions;
    n2io::Array<tdm::fvec3> normals;
    // The UV sets this mesh stores - any subset of the rig's, in any order,
    // each once.
    n2io::Array<n2io::PersistentId> uvSetIds;
    // `uvs[s]` is the pool of set `uvSetIds[s]`; all pools of equal length,
    // every set indexed by the one `VertexLayout.uvIndex`.
    n2io::Array<n2io::Array<tdm::fvec2>> uvs;
    n2io::Array<dna3::VertexLayout> vertexLayouts;
    n2io::Array<std::uint32_t> faceOffsets;              // length = face count
    n2io::Array<std::uint32_t> faceLengths;              // length = face count
    n2io::Array<std::uint32_t> faceVertexLayoutIndices;  // flat pool
};

// One shader input slot: semantic name (e.g. "BaseColor") and the
// TextureMapType expected to satisfy it.
struct ShaderInput {
    n2io::String name;
    n2io::PersistentId textureMapTypeId;
    // The UV set the input samples.
    n2io::PersistentId uvSetId;
};

// One scalar shader uniform.
struct ShaderParameter {
    n2io::String name;
    float value;
};

// One network layer. `weights` is the row-major [numOutputs x numInputs]
// matrix (one input-weight vector per output unit); `biases` has one entry per
// output unit.
struct MLNetworkLayer {
    std::uint32_t numInputs;
    std::uint32_t numOutputs;
    dna3::MLActivationFunctionType activationFunction;
    n2io::Array<float> activationParams;
    n2io::Array<float> biases;
    n2io::Array<float> weights;
};

// The one ML object is the operation (MLOperationIdTableUnit); the five
// records below are its configuration rows, one per operation of the
// matching type, each keyed by `mlOperationId` - the owner the row is active
// with and erased with - and holding only that type's data. The row lives
// in the chunk whose operation table holds its owner.

// A Network operation's layers; its output vector is the last layer's
// numOutputs wide.
struct MLNetwork {
    n2io::PersistentId mlOperationId;
    n2io::Array<dna3::MLNetworkLayer> layers;
};

// A Gather operation's inputs: the controls (any driving flavour) whose
// values are copied into the operation's work buffer. Position i is column
// i of the first layer's weights of every network fed by this operation,
// so an edit never drops a position: a null input names no control and
// reads 0.0 at evaluation.
struct MLGather {
    n2io::PersistentId mlOperationId;
    n2io::Array<n2io::PersistentId> inputControlIds;
};

// A WeightedSum operation's weights, one per entry of the operation's
// `dependencyOperationIds` (position k weights dependency k; a null element
// adds no term, its weight unread). The operation's output is as wide as
// its first named dependency's output - empty when it names none; every
// named dependency produces that width.
struct MLWeightedSum {
    n2io::PersistentId mlOperationId;
    n2io::Array<float> weights;
};

// A ControlScatter operation's rows: row i reads position `sourceIndices[i]`
// of the work buffer the operation consumes - the output vector of the
// operation it depends on, a Gather, Network or WeightedSum - and lands on
// `outputMLControlIds[i]`, an ML control (the scatter writes that kind
// alone); `defaultValues[i]` is written instead when the operation's mask
// weight is zero. Rows are dense with an explicit source each (no null
// placeholders); several operations may read one producer, so a row's
// position is never implied by its index, and several rows may read one
// position (a copy). No output control is written by two rows of the
// fragment. An editing pass erases an output with its control - default
// and source along - and never nulls the cell.
struct MLControlScatter {
    n2io::PersistentId mlOperationId;
    n2io::Array<n2io::PersistentId> outputMLControlIds;
    n2io::Array<float> defaultValues;
    n2io::Array<std::uint32_t> sourceIndices;
};

// A TransformScatter operation's rows: row i reads position
// `sourceIndices[i]` of the consumed producer's output vector and lands on
// (`outputJointIds[i]`, `outputAttributes[i]`) as a delta from the joint's
// neutral in that component's sense (a quaternion component composes onto
// the neutral, as a DeltaGroup column does); the attributes are any
// component in any order (a model may emit one joint's quaternion beside
// another's Euler angle). Rows are dense with an explicit source each, the
// three lists parallel; several rows may read one position (a copy). No
// (joint, attribute) pair is written by two rows of the fragment: several
// delta groups may drive one joint attribute additively, scatter rows may
// not. With a zero mask weight the outputs are the identity of their
// component: there is no defaultValues list, the all-zero record IS
// identity. An editing pass erases an output with its joint - attribute
// and source along - and never nulls the cell.
//
// `coordinateSystem` / `rotationSequence` / `rotationSigns` /
// `translationMeasure` / `rotationMeasure` are the convention the
// operation's network was trained in - per operation because it is a
// property of the network that produced the outputs, not of the rig: no
// conversion of the rig rewrites it, and an evaluator converts the outputs
// from it to the descriptor's. `translationMeasure` is what the translation
// rows are numbers of, `rotationMeasure` what the Euler rows are;
// quaternion and scale rows carry no measure. They are MANDATORY, and the
// zero-init coordinateSystem (a non-spanning basis), rotationSigns (no
// sign) or measure (Invalid) means "never authored" (a malformed import);
// rotationSequence has no unauthored value (xyz is 0). A field an operation
// does not name leaves its rows unconvertible, so a conversion of the rig
// that would change what those rows mean refuses beside it.
struct MLTransformScatter {
    n2io::PersistentId mlOperationId;
    tdm::coord_sys coordinateSystem;
    tdm::rot_seq rotationSequence;
    tdm::rot_sign rotationSigns;
    dna3::TranslationMeasure translationMeasure;
    dna3::RotationMeasure rotationMeasure;
    n2io::Array<n2io::PersistentId> outputJointIds;
    n2io::Array<dna3::JointAttribute> outputAttributes;
    n2io::Array<std::uint32_t> sourceIndices;
};

// The target joint receives skinning accumulated from the source joints.
struct SkinTransferMapping {
    n2io::PersistentId targetJointId;
    n2io::Array<n2io::PersistentId> sourceJointIds;
};

// Routes skinning from `sourceMeshId` (proxy carrying the source skinning)
// through `targetMeshId` (joint-matching data) onto `meshId`, the mesh being
// deformed.
struct SkinTransfer {
    n2io::PersistentId meshId;
    n2io::PersistentId targetMeshId;
    n2io::PersistentId sourceMeshId;
    n2io::Array<dna3::SkinTransferMapping> mappings;
};

namespace format {

// Forward declarations: DependsOn lists reference siblings defined later.
struct FragmentMetadataUnit;
struct DescriptorUnit;
struct JointIdTableUnit;
struct DeltaBlockUnit;
struct RawControlIdTableUnit;
struct GUIControlIdTableUnit;
struct GUIIdTableUnit;
struct GUIToRawMappingUnit;
struct BlendShapeChannelIdTableUnit;
struct MeshBlendShapeChannelMappingUnit;
struct AnimatedMapIdTableUnit;
struct AnimatedMapMappingUnit;
struct ExpressionIdTableUnit;
struct ExpressionPhaseIdTableUnit;
struct SplitJointIdTableUnit;
struct PSDControlIdTableUnit;
struct PSDDefinitionIdTableUnit;
struct MeshIdTableUnit;
struct MeshGeometryUnit;
struct MeshSkinUnit;
struct BlendShapeTargetsUnit;
struct JointVisualMetadataUnit;
struct JointSymmetryUnit;
struct ExpressionPhaseMeshDeformationUnit;
struct MeshSymmetryUnit;
struct SplitMapIdTableUnit;
struct SplitMapMaskUnit;
struct ShaderIdTableUnit;
struct TextureMapTypeIdTableUnit;
struct TextureMapIdTableUnit;
struct TextureMaskIdTableUnit;
struct MeshShaderAssignmentUnit;
struct TwistIdTableUnit;
struct SwingIdTableUnit;
struct RBFSolverIdTableUnit;
struct RBFPoseIdTableUnit;
struct RBFControlIdTableUnit;
struct MLControlIdTableUnit;
struct ExtensionControlIdTableUnit;
struct MLNetworkUnit;
struct MLGatherUnit;
struct MLWeightedSumUnit;
struct MLControlScatterUnit;
struct MLGraphIdTableUnit;
struct MLOperationIdTableUnit;
struct MeshRegionIdTableUnit;
struct MLTransformScatterUnit;
struct MixRegionIdTableUnit;
struct MixRegionSetIdTableUnit;
struct SkinTransferUnit;
struct UVSetIdTableUnit;
struct PartIdTableUnit;
struct PartMembersUnit;
struct PartMemberRolesUnit;
struct CompositionIdTableUnit;
struct DeltaGroupIdTableUnit;
struct TransformConstraintIdTableUnit;
struct DirectionConstraintIdTableUnit;
struct ExternalObjectIdTableUnit;
struct VocabularyIdTableUnit;
struct PartTypeIdTableUnit;
struct PartRoleIdTableUnit;

// Each unit lives at a (UnitType, UnitId) coordinate: Singleton units at
// UnitId 0, Partitioned units at a chunk of the descriptor's LOD sets.
//
// A unit dependency keeps the target's units in every load that follows
// dependencies from the dependent. Beyond the descriptor and the fragment
// metadata, a unit depends on every
// unit an object one of its reference columns names can live in, whatever
// the column's flags but AllowUnresolved: the table of the column's Target; any of the five
// driving control tables where it declares none; every table but the
// parts' for a part member, whose kind its entry tells. The table whose
// entries an owner lists (an expression's phases) depends on the owner's.
// A column declaring AllowUnresolved names an object of another asset and
// gives no edge: a composition's four. The relation is the partitioning's:
// Same between Partitioned units, Singular onto a Singleton, Plural from a
// Singleton onto a Partitioned unit. Units that need each other declare
// both edges: an operation is computed from its configuration entry, whose
// unit names it as the owner. A role entry names a member its part's
// listing lists, so the role entries depend on the listings, which no
// column names. A reference whose unit declares no edge is a PID that
// dangles when a filter drops the target's unit.

// Per-ObjectType next-ordinal counters, advanced by Fragment::onIdsResized when
// a Buffer<PersistentId> grows. User-facing metadata lives in DescriptorUnit so
// this stays small.
struct FragmentMetadataUnit
    : n2io::UnitDef<dna3::units::fragmentMetadata, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton, n2io::Required> {
    static constexpr const char* unitLabel() {
        return "fragmentMetadata";
    }

    // One next-ordinal cell per core or extension kind: the array is
    // authored at this length and never grows. A kind past it has no cell:
    // a grow of such a kind preflight-refuses whole and a stored own-tagged
    // id of it is the OrdinalCounters gate's OrdinalCounterBehind.
    static constexpr n2io::LengthType kNextOrdinalCells = 1024u;
    static_assert(kNextOrdinalCells == static_cast<n2io::LengthType>(objects::kExtensionLast.value) + 1u,
                  "the extension range ends past the cells");

    n2io::Array<std::uint32_t> nextOrdinalByObjectType;

    using DependsOn = n2io::DependencyList<>;
};

// User-facing rig metadata.
struct DescriptorUnit
    : n2io::UnitDef<dna3::units::descriptor, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton, n2io::Required> {
    static constexpr const char* unitLabel() {
        return "descriptor";
    }

    // Independent of the wire `ImageHeader::databaseId`: renaming never
    // renumbers ids.
    n2io::String databaseName;
    n2io::String assetName;
    // Per-fragment label ("head", "arm_L") for body-part-split rigs.
    n2io::String fragmentName;
    // Free-form pairs (metadataKeys[i] / metadataValues[i]); archetype, gender,
    // age and tool tags live here rather than as dedicated fields.
    n2io::Array<n2io::String> metadataKeys;
    n2io::Array<n2io::String> metadataValues;
    // Fixed-size convention fields are raw struct members: addressed via
    // offsetof in the accessor impl and visited by the field walk like every
    // other field.
    dna3::TranslationMeasure translationMeasure;
    dna3::RotationMeasure rotationMeasure;
    tdm::coord_sys coordinateSystem;
    tdm::rot_seq rotationSequence;
    tdm::rot_sign rotationSigns;
    dna3::FaceWinding faceWindingOrder;
    // The rig's LOD-axis length - a property of the rig, NOT of residency:
    // a filtered or split container still declares the original count.
    // The fragments of one asset (a split asset, the fragments of one rig)
    // declare the same count, while assets attached together may differ - a head of 8 LODs and a body of 4 are
    // one character, and a composition's memberLods pairs their axes.
    // 0 = unauthored.
    std::uint32_t numLODs;
    // Chunk c states the LODs `lodSpans[c].first` through `lodSpans[c].last`
    // but its gaps, the `lodGapLengths[c]` ranges from `lodGapOffsets[c]` in
    // `lodGaps`; {1, 0} is its one spelling of no LOD. A Partitioned unit's
    // id is its chunk, and a chunk past `lodSpans` states no LOD. The gap
    // columns are empty where no chunk has a gap. The chunk
    // axis is shared by every Partitioned type of the fragment: a type holds
    // no unit at a chunk it does not use. Contract: every span first <= last
    // but {1, 0}, which has no gap; each gap first <= last, strictly inside
    // its span and past its predecessor by a LOD at least; the pool packed -
    // `lodGapOffsets` the exclusive prefix sum of `lodGapLengths`, `lodGaps`
    // their sum long, the two columns empty exactly when the pool is; every
    // span's last under numLODs; no two chunks state one non-empty set; no id
    // table holds an entry at an id past `lodSpans` (a reader finds a unit
    // there active at no LOD).
    n2io::Array<dna3::LODRange> lodSpans;
    n2io::Array<std::uint32_t> lodGapOffsets;
    n2io::Array<std::uint32_t> lodGapLengths;
    n2io::Array<dna3::LODRange> lodGaps;

    using DependsOn = n2io::DependencyList<n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

static_assert(offsetof(DescriptorUnit, lodSpans) == 120u, "the LOD columns follow numLODs with no padding");
static_assert(sizeof(DescriptorUnit) == 184u, "the Descriptor's fixed head is its fields and the four LOD columns");

// Id-table units: a SlotMap (ids + ordinalToSlot, maintained by
// Buffer<PersistentId>::resize) plus a parallel `names` column, then the
// per-unit columns. The leading pair is inlined into each unit rather than
// inherited so every unit stays standard-layout - required by the
// offsetof-based reflection binding.
//
// Placement is activity (every Partitioned id table): an object is stored
// once, at unit u, and its activity is the set the Descriptor's LOD
// columns state for chunk u - none past `lodSpans`: stored, active nowhere.
struct JointIdTableUnit : n2io::UnitDef<dna3::units::jointIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "joints";
    }

    n2io::SlotMap<dna3::objects::Joint.value> slotMap;
    n2io::Array<n2io::String> names;
    // Self-ref = root. Per-LOD because LOD-dropping collapses intermediate
    // joints: the parent is the closest surviving ancestor.
    n2io::Array<n2io::PersistentId> parentIds;
    n2io::Array<tdm::fvec3> neutralTranslations;
    // Per `neutralRotationAttributes[slot]`: quaternion XYZW, or Euler
    // angles in the Descriptor's rotation conventions with the fourth slot
    // unused.
    n2io::Array<tdm::fvec4> neutralRotations;
    n2io::Array<tdm::fvec3> neutralScales;
    // The attribute of each component of the joint's neutral records, slot
    // by slot (one record per value column).
    n2io::Array<dna3::JointAttribute3> neutralTranslationAttributes;
    n2io::Array<dna3::JointAttribute4> neutralRotationAttributes;
    n2io::Array<dna3::JointAttribute3> neutralScaleAttributes;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::ShaderParameter> {
    struct NameField : Field<dna3::ShaderParameter, decltype(dna3::ShaderParameter::name), &dna3::ShaderParameter::name> {
        static const std::size_t kOffset = offsetof(dna3::ShaderParameter, name);
        static constexpr const char* name() {
            return "name";
        }
    };
    struct ValueField : Field<dna3::ShaderParameter, decltype(dna3::ShaderParameter::value), &dna3::ShaderParameter::value> {
        static const std::size_t kOffset = offsetof(dna3::ShaderParameter, value);
        static constexpr const char* name() {
            return "value";
        }
    };
    using Fields = reflect::FieldList<NameField, ValueField>;
};

template<>
struct Reflect<dna3::MLNetworkLayer> {
    struct NumInputs : Field<dna3::MLNetworkLayer, decltype(dna3::MLNetworkLayer::numInputs), &dna3::MLNetworkLayer::numInputs> {
        static const std::size_t kOffset = offsetof(dna3::MLNetworkLayer, numInputs);
        static constexpr const char* name() {
            return "numInputs";
        }
    };
    struct NumOutputs
        : Field<dna3::MLNetworkLayer, decltype(dna3::MLNetworkLayer::numOutputs), &dna3::MLNetworkLayer::numOutputs> {
        static const std::size_t kOffset = offsetof(dna3::MLNetworkLayer, numOutputs);
        static constexpr const char* name() {
            return "numOutputs";
        }
    };
    struct ActivationFunction : Field<dna3::MLNetworkLayer,
                                      decltype(dna3::MLNetworkLayer::activationFunction),
                                      &dna3::MLNetworkLayer::activationFunction> {
        static const std::size_t kOffset = offsetof(dna3::MLNetworkLayer, activationFunction);
        static constexpr const char* name() {
            return "activationFunction";
        }
    };
    struct ActivationParams
        : Field<dna3::MLNetworkLayer, decltype(dna3::MLNetworkLayer::activationParams), &dna3::MLNetworkLayer::activationParams> {
        static const std::size_t kOffset = offsetof(dna3::MLNetworkLayer, activationParams);
        static constexpr const char* name() {
            return "activationParams";
        }
    };
    struct Biases : Field<dna3::MLNetworkLayer, decltype(dna3::MLNetworkLayer::biases), &dna3::MLNetworkLayer::biases> {
        static const std::size_t kOffset = offsetof(dna3::MLNetworkLayer, biases);
        static constexpr const char* name() {
            return "biases";
        }
    };
    struct Weights : Field<dna3::MLNetworkLayer, decltype(dna3::MLNetworkLayer::weights), &dna3::MLNetworkLayer::weights> {
        static const std::size_t kOffset = offsetof(dna3::MLNetworkLayer, weights);
        static constexpr const char* name() {
            return "weights";
        }
    };
    using Fields = reflect::FieldList<NumInputs, NumOutputs, ActivationFunction, ActivationParams, Biases, Weights>;
};

template<>
struct Reflect<dna3::MLNetwork> {
    struct MlOperationId : Field<dna3::MLNetwork, decltype(dna3::MLNetwork::mlOperationId), &dna3::MLNetwork::mlOperationId> {
        using Column = RefColumn<MlOperationId>;
        using Reference = ReferenceSpec<Target<dna3::format::MLOperationIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::MLNetwork, mlOperationId);
        static constexpr const char* name() {
            return "mlOperationId";
        }
    };
    struct Layers : Field<dna3::MLNetwork, decltype(dna3::MLNetwork::layers), &dna3::MLNetwork::layers> {
        static const std::size_t kOffset = offsetof(dna3::MLNetwork, layers);
        static constexpr const char* name() {
            return "layers";
        }
    };
    using Fields = reflect::FieldList<MlOperationId, Layers>;
};

template<>
struct Reflect<dna3::MLGather> {
    struct MlOperationId : Field<dna3::MLGather, decltype(dna3::MLGather::mlOperationId), &dna3::MLGather::mlOperationId> {
        using Column = RefColumn<MlOperationId>;
        using Reference = ReferenceSpec<Target<dna3::format::MLOperationIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::MLGather, mlOperationId);
        static constexpr const char* name() {
            return "mlOperationId";
        }
    };
    struct InputControlIds : Field<dna3::MLGather, decltype(dna3::MLGather::inputControlIds), &dna3::MLGather::inputControlIds> {
        using Column = RefColumn<InputControlIds, Anchor>;
        using Reference = ReferenceSpec<CoActive>;
        static const std::size_t kOffset = offsetof(dna3::MLGather, inputControlIds);
        static constexpr const char* name() {
            return "inputControlIds";
        }
    };
    using Fields = reflect::FieldList<MlOperationId, InputControlIds>;
};

template<>
struct Reflect<dna3::MLControlScatter> {
    struct MlOperationId
        : Field<dna3::MLControlScatter, decltype(dna3::MLControlScatter::mlOperationId), &dna3::MLControlScatter::mlOperationId> {
        using Column = RefColumn<MlOperationId>;
        using Reference = ReferenceSpec<Target<dna3::format::MLOperationIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::MLControlScatter, mlOperationId);
        static constexpr const char* name() {
            return "mlOperationId";
        }
    };
    struct OutputMLControlIds : Field<dna3::MLControlScatter,
                                      decltype(dna3::MLControlScatter::outputMLControlIds),
                                      &dna3::MLControlScatter::outputMLControlIds> {
        using Column = RefColumn<OutputMLControlIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::MLControlIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::MLControlScatter, outputMLControlIds);
        static constexpr const char* name() {
            return "outputMLControlIds";
        }
    };
    struct DefaultValues
        : Field<dna3::MLControlScatter, decltype(dna3::MLControlScatter::defaultValues), &dna3::MLControlScatter::defaultValues> {
        using Column = DataColumn<DefaultValues, ParallelTo<OutputMLControlIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::MLControlScatter, defaultValues);
        static constexpr const char* name() {
            return "defaultValues";
        }
    };
    struct SourceIndices
        : Field<dna3::MLControlScatter, decltype(dna3::MLControlScatter::sourceIndices), &dna3::MLControlScatter::sourceIndices> {
        using Column = DataColumn<SourceIndices, ParallelTo<OutputMLControlIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::MLControlScatter, sourceIndices);
        static constexpr const char* name() {
            return "sourceIndices";
        }
    };
    using Fields = reflect::FieldList<MlOperationId, OutputMLControlIds, DefaultValues, SourceIndices>;
};

template<>
struct Reflect<dna3::MLTransformScatter> {
    struct MlOperationId : Field<dna3::MLTransformScatter,
                                 decltype(dna3::MLTransformScatter::mlOperationId),
                                 &dna3::MLTransformScatter::mlOperationId> {
        using Column = RefColumn<MlOperationId>;
        using Reference = ReferenceSpec<Target<dna3::format::MLOperationIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, mlOperationId);
        static constexpr const char* name() {
            return "mlOperationId";
        }
    };
    struct CoordinateSystem : Field<dna3::MLTransformScatter,
                                    decltype(dna3::MLTransformScatter::coordinateSystem),
                                    &dna3::MLTransformScatter::coordinateSystem> {
        using Column = DataColumn<CoordinateSystem>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, coordinateSystem);
        static constexpr const char* name() {
            return "coordinateSystem";
        }
    };
    struct RotationSequence : Field<dna3::MLTransformScatter,
                                    decltype(dna3::MLTransformScatter::rotationSequence),
                                    &dna3::MLTransformScatter::rotationSequence> {
        using Column = DataColumn<RotationSequence>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, rotationSequence);
        static constexpr const char* name() {
            return "rotationSequence";
        }
    };
    struct RotationSigns : Field<dna3::MLTransformScatter,
                                 decltype(dna3::MLTransformScatter::rotationSigns),
                                 &dna3::MLTransformScatter::rotationSigns> {
        using Column = DataColumn<RotationSigns>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, rotationSigns);
        static constexpr const char* name() {
            return "rotationSigns";
        }
    };
    struct TranslationMeasure : Field<dna3::MLTransformScatter,
                                      decltype(dna3::MLTransformScatter::translationMeasure),
                                      &dna3::MLTransformScatter::translationMeasure> {
        using Column = DataColumn<TranslationMeasure>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, translationMeasure);
        static constexpr const char* name() {
            return "translationMeasure";
        }
    };
    struct RotationMeasure : Field<dna3::MLTransformScatter,
                                   decltype(dna3::MLTransformScatter::rotationMeasure),
                                   &dna3::MLTransformScatter::rotationMeasure> {
        using Column = DataColumn<RotationMeasure>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, rotationMeasure);
        static constexpr const char* name() {
            return "rotationMeasure";
        }
    };
    struct OutputJointIds : Field<dna3::MLTransformScatter,
                                  decltype(dna3::MLTransformScatter::outputJointIds),
                                  &dna3::MLTransformScatter::outputJointIds> {
        using Column = RefColumn<OutputJointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, outputJointIds);
        static constexpr const char* name() {
            return "outputJointIds";
        }
    };
    struct OutputAttributes : Field<dna3::MLTransformScatter,
                                    decltype(dna3::MLTransformScatter::outputAttributes),
                                    &dna3::MLTransformScatter::outputAttributes> {
        using Column = DataColumn<OutputAttributes, ParallelTo<OutputJointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, outputAttributes);
        static constexpr const char* name() {
            return "outputAttributes";
        }
    };
    struct SourceIndices : Field<dna3::MLTransformScatter,
                                 decltype(dna3::MLTransformScatter::sourceIndices),
                                 &dna3::MLTransformScatter::sourceIndices> {
        using Column = DataColumn<SourceIndices, ParallelTo<OutputJointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::MLTransformScatter, sourceIndices);
        static constexpr const char* name() {
            return "sourceIndices";
        }
    };
    using Fields = reflect::FieldList<MlOperationId,
                                      CoordinateSystem,
                                      RotationSequence,
                                      RotationSigns,
                                      TranslationMeasure,
                                      RotationMeasure,
                                      OutputJointIds,
                                      OutputAttributes,
                                      SourceIndices>;
};

template<>
struct Reflect<dna3::format::FragmentMetadataUnit> {
    struct NextOrdinalByObjectType : Field<dna3::format::FragmentMetadataUnit,
                                           decltype(dna3::format::FragmentMetadataUnit::nextOrdinalByObjectType),
                                           &dna3::format::FragmentMetadataUnit::nextOrdinalByObjectType> {
        static const std::size_t kOffset = offsetof(dna3::format::FragmentMetadataUnit, nextOrdinalByObjectType);
        static constexpr const char* name() {
            return "nextOrdinalByObjectType";
        }
    };
    using Fields = reflect::FieldList<NextOrdinalByObjectType>;
};

template<>
struct Reflect<dna3::LODRange> {
    struct First : Field<dna3::LODRange, decltype(dna3::LODRange::first), &dna3::LODRange::first> {
        static const std::size_t kOffset = offsetof(dna3::LODRange, first);
        static constexpr const char* name() {
            return "first";
        }
    };
    struct Last : Field<dna3::LODRange, decltype(dna3::LODRange::last), &dna3::LODRange::last> {
        static const std::size_t kOffset = offsetof(dna3::LODRange, last);
        static constexpr const char* name() {
            return "last";
        }
    };
    using Fields = reflect::FieldList<First, Last>;
};

template<>
struct Reflect<dna3::format::DescriptorUnit> {
    struct DatabaseName : Field<dna3::format::DescriptorUnit,
                                decltype(dna3::format::DescriptorUnit::databaseName),
                                &dna3::format::DescriptorUnit::databaseName> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, databaseName);
        static constexpr const char* name() {
            return "databaseName";
        }
    };
    struct AssetName : Field<dna3::format::DescriptorUnit,
                             decltype(dna3::format::DescriptorUnit::assetName),
                             &dna3::format::DescriptorUnit::assetName> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, assetName);
        static constexpr const char* name() {
            return "assetName";
        }
    };
    struct FragmentName : Field<dna3::format::DescriptorUnit,
                                decltype(dna3::format::DescriptorUnit::fragmentName),
                                &dna3::format::DescriptorUnit::fragmentName> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, fragmentName);
        static constexpr const char* name() {
            return "fragmentName";
        }
    };
    struct MetadataKeys : Field<dna3::format::DescriptorUnit,
                                decltype(dna3::format::DescriptorUnit::metadataKeys),
                                &dna3::format::DescriptorUnit::metadataKeys> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, metadataKeys);
        static constexpr const char* name() {
            return "metadataKeys";
        }
    };
    struct MetadataValues : Field<dna3::format::DescriptorUnit,
                                  decltype(dna3::format::DescriptorUnit::metadataValues),
                                  &dna3::format::DescriptorUnit::metadataValues> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, metadataValues);
        static constexpr const char* name() {
            return "metadataValues";
        }
    };
    struct TranslationMeasure : Field<dna3::format::DescriptorUnit,
                                      decltype(dna3::format::DescriptorUnit::translationMeasure),
                                      &dna3::format::DescriptorUnit::translationMeasure> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, translationMeasure);
        static constexpr const char* name() {
            return "translationMeasure";
        }
    };
    struct RotationMeasure : Field<dna3::format::DescriptorUnit,
                                   decltype(dna3::format::DescriptorUnit::rotationMeasure),
                                   &dna3::format::DescriptorUnit::rotationMeasure> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, rotationMeasure);
        static constexpr const char* name() {
            return "rotationMeasure";
        }
    };
    struct CoordinateSystem : Field<dna3::format::DescriptorUnit,
                                    decltype(dna3::format::DescriptorUnit::coordinateSystem),
                                    &dna3::format::DescriptorUnit::coordinateSystem> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, coordinateSystem);
        static constexpr const char* name() {
            return "coordinateSystem";
        }
    };
    struct RotationSequence : Field<dna3::format::DescriptorUnit,
                                    decltype(dna3::format::DescriptorUnit::rotationSequence),
                                    &dna3::format::DescriptorUnit::rotationSequence> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, rotationSequence);
        static constexpr const char* name() {
            return "rotationSequence";
        }
    };
    struct RotationSigns : Field<dna3::format::DescriptorUnit,
                                 decltype(dna3::format::DescriptorUnit::rotationSigns),
                                 &dna3::format::DescriptorUnit::rotationSigns> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, rotationSigns);
        static constexpr const char* name() {
            return "rotationSigns";
        }
    };
    struct FaceWindingOrder : Field<dna3::format::DescriptorUnit,
                                    decltype(dna3::format::DescriptorUnit::faceWindingOrder),
                                    &dna3::format::DescriptorUnit::faceWindingOrder> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, faceWindingOrder);
        static constexpr const char* name() {
            return "faceWindingOrder";
        }
    };
    struct NumLODs : Field<dna3::format::DescriptorUnit,
                           decltype(dna3::format::DescriptorUnit::numLODs),
                           &dna3::format::DescriptorUnit::numLODs> {
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, numLODs);
        static constexpr const char* name() {
            return "numLODs";
        }
    };
    struct LODSpans : Field<dna3::format::DescriptorUnit,
                            decltype(dna3::format::DescriptorUnit::lodSpans),
                            &dna3::format::DescriptorUnit::lodSpans> {
        using Column = DataColumn<LODSpans, Anchor>;
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, lodSpans);
        static constexpr const char* name() {
            return "lodSpans";
        }
    };
    struct LODGapOffsets : Field<dna3::format::DescriptorUnit,
                                 decltype(dna3::format::DescriptorUnit::lodGapOffsets),
                                 &dna3::format::DescriptorUnit::lodGapOffsets> {
        using Column = DataColumn<LODGapOffsets, ParallelTo<LODSpans>>;
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, lodGapOffsets);
        static constexpr const char* name() {
            return "lodGapOffsets";
        }
    };
    struct LODGapLengths : Field<dna3::format::DescriptorUnit,
                                 decltype(dna3::format::DescriptorUnit::lodGapLengths),
                                 &dna3::format::DescriptorUnit::lodGapLengths> {
        using Column = DataColumn<LODGapLengths, ParallelTo<LODSpans>>;
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, lodGapLengths);
        static constexpr const char* name() {
            return "lodGapLengths";
        }
    };
    struct LODGaps : Field<dna3::format::DescriptorUnit,
                           decltype(dna3::format::DescriptorUnit::lodGaps),
                           &dna3::format::DescriptorUnit::lodGaps> {
        using Column = DataColumn<LODGaps, Pool>;
        static const std::size_t kOffset = offsetof(dna3::format::DescriptorUnit, lodGaps);
        static constexpr const char* name() {
            return "lodGaps";
        }
    };
    using Fields = reflect::FieldList<DatabaseName,
                                      AssetName,
                                      FragmentName,
                                      MetadataKeys,
                                      MetadataValues,
                                      TranslationMeasure,
                                      RotationMeasure,
                                      CoordinateSystem,
                                      RotationSequence,
                                      RotationSigns,
                                      FaceWindingOrder,
                                      NumLODs,
                                      LODSpans,
                                      LODGapOffsets,
                                      LODGapLengths,
                                      LODGaps>;
};

}  // namespace n2io

// Unit field descriptors (n2io/Columns.h): each field's `Column` classifies it
// once - identity key, payload, reference - with its local membership; a
// RefColumn's facts live in `Reference`, consumer annotations in `Metadata`.
// Every Array member of a keyed unit follows the key unless declared Pool.
// TestSchemaConformanceTables.cpp is the drift guard for the member enumeration.
namespace n2io {

template<>
struct Reflect<dna3::format::JointIdTableUnit> {
    struct SlotMapField : Field<dna3::format::JointIdTableUnit,
                                decltype(dna3::format::JointIdTableUnit::slotMap),
                                &dna3::format::JointIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::JointIdTableUnit,
                         decltype(dna3::format::JointIdTableUnit::names),
                         &dna3::format::JointIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct ParentIds : Field<dna3::format::JointIdTableUnit,
                             decltype(dna3::format::JointIdTableUnit::parentIds),
                             &dna3::format::JointIdTableUnit::parentIds> {
        using Column = RefColumn<ParentIds>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, SelfEdgeIsRoot, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, parentIds);
        static constexpr const char* name() {
            return "parentIds";
        }
    };
    struct NeutralTranslations : Field<dna3::format::JointIdTableUnit,
                                       decltype(dna3::format::JointIdTableUnit::neutralTranslations),
                                       &dna3::format::JointIdTableUnit::neutralTranslations> {
        using Column = DataColumn<NeutralTranslations>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, neutralTranslations);
        static constexpr const char* name() {
            return "neutralTranslations";
        }
    };
    struct NeutralRotations : Field<dna3::format::JointIdTableUnit,
                                    decltype(dna3::format::JointIdTableUnit::neutralRotations),
                                    &dna3::format::JointIdTableUnit::neutralRotations> {
        using Column = DataColumn<NeutralRotations>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, neutralRotations);
        static constexpr const char* name() {
            return "neutralRotations";
        }
    };
    struct NeutralScales : Field<dna3::format::JointIdTableUnit,
                                 decltype(dna3::format::JointIdTableUnit::neutralScales),
                                 &dna3::format::JointIdTableUnit::neutralScales> {
        using Column = DataColumn<NeutralScales>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, neutralScales);
        static constexpr const char* name() {
            return "neutralScales";
        }
    };
    struct NeutralTranslationAttributes : Field<dna3::format::JointIdTableUnit,
                                                decltype(dna3::format::JointIdTableUnit::neutralTranslationAttributes),
                                                &dna3::format::JointIdTableUnit::neutralTranslationAttributes> {
        using Column = DataColumn<NeutralTranslationAttributes>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, neutralTranslationAttributes);
        static constexpr const char* name() {
            return "neutralTranslationAttributes";
        }
    };
    struct NeutralRotationAttributes : Field<dna3::format::JointIdTableUnit,
                                             decltype(dna3::format::JointIdTableUnit::neutralRotationAttributes),
                                             &dna3::format::JointIdTableUnit::neutralRotationAttributes> {
        using Column = DataColumn<NeutralRotationAttributes>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, neutralRotationAttributes);
        static constexpr const char* name() {
            return "neutralRotationAttributes";
        }
    };
    struct NeutralScaleAttributes : Field<dna3::format::JointIdTableUnit,
                                          decltype(dna3::format::JointIdTableUnit::neutralScaleAttributes),
                                          &dna3::format::JointIdTableUnit::neutralScaleAttributes> {
        using Column = DataColumn<NeutralScaleAttributes>;
        static const std::size_t kOffset = offsetof(dna3::format::JointIdTableUnit, neutralScaleAttributes);
        static constexpr const char* name() {
            return "neutralScaleAttributes";
        }
    };
    using Fields = reflect::FieldList<SlotMapField,
                                      Names,
                                      ParentIds,
                                      NeutralTranslations,
                                      NeutralRotations,
                                      NeutralScales,
                                      NeutralTranslationAttributes,
                                      NeutralRotationAttributes,
                                      NeutralScaleAttributes>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// DeltaBlock: the delta groups' rows active at the
// LODs this chunk states, one block per group with rows here.
struct DeltaBlockUnit : n2io::UnitDef<dna3::units::deltaBlock, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "deltaBlocks";
    }

    n2io::Array<DeltaBlock> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DeltaGroupIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::DeltaBlockUnit> {
    struct Entries : Field<dna3::format::DeltaBlockUnit,
                           decltype(dna3::format::DeltaBlockUnit::entries),
                           &dna3::format::DeltaBlockUnit::entries> {
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// GUIControlIdTable: user-facing input handles mapped into Raw controls
// via GUIToRawMapping. min/max is the slider's natural domain, distinct from a
// mapping's per-band fromValue/toValue.
struct GUIControlIdTableUnit
    : n2io::UnitDef<dna3::units::guiControlIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "guiControls";
    }

    n2io::SlotMap<dna3::objects::GUIControl.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<float> minValues;
    n2io::Array<float> maxValues;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::GUIControlIdTableUnit> {
    struct SlotMapField : Field<dna3::format::GUIControlIdTableUnit,
                                decltype(dna3::format::GUIControlIdTableUnit::slotMap),
                                &dna3::format::GUIControlIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::GUIControlIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::GUIControlIdTableUnit,
                         decltype(dna3::format::GUIControlIdTableUnit::names),
                         &dna3::format::GUIControlIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::GUIControlIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct MinValues : Field<dna3::format::GUIControlIdTableUnit,
                             decltype(dna3::format::GUIControlIdTableUnit::minValues),
                             &dna3::format::GUIControlIdTableUnit::minValues> {
        using Column = DataColumn<MinValues>;
        static const std::size_t kOffset = offsetof(dna3::format::GUIControlIdTableUnit, minValues);
        static constexpr const char* name() {
            return "minValues";
        }
    };
    struct MaxValues : Field<dna3::format::GUIControlIdTableUnit,
                             decltype(dna3::format::GUIControlIdTableUnit::maxValues),
                             &dna3::format::GUIControlIdTableUnit::maxValues> {
        using Column = DataColumn<MaxValues>;
        static const std::size_t kOffset = offsetof(dna3::format::GUIControlIdTableUnit, maxValues);
        static constexpr const char* name() {
            return "maxValues";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, MinValues, MaxValues>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// GUIIdTable (rig-global singleton), identity alone: each GUI object is
// one complete GUI->Raw mapping (several describe alternate input layouts
// over the shared GUIControl / RawControl tables) whose entries are those
// naming it in the GUIToRawMapping units. Rig-global because a mapping
// spans the LOD axis; a mapping goes with its entries (their `guiId` is
// an OwnerRef).
struct GUIIdTableUnit : n2io::UnitDef<dna3::units::guiIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "guis";
    }

    n2io::SlotMap<dna3::objects::GUI.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// GUIToRawMapping: the entries of every GUI->Raw mapping. An
// entry is stored in the unit of the two controls it names.
struct GUIToRawMappingUnit : n2io::UnitDef<dna3::units::guiToRawMapping, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "guiToRawMappings";
    }

    n2io::Array<dna3::GUIToRawMapping> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<GUIControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<GUIIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::GUIIdTableUnit> {
    struct SlotMapField : Field<dna3::format::GUIIdTableUnit,
                                decltype(dna3::format::GUIIdTableUnit::slotMap),
                                &dna3::format::GUIIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::GUIIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::GUIIdTableUnit,
                         decltype(dna3::format::GUIIdTableUnit::names),
                         &dna3::format::GUIIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::GUIIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

template<>
struct Reflect<dna3::format::GUIToRawMappingUnit> {
    struct Entries : Field<dna3::format::GUIToRawMappingUnit,
                           decltype(dna3::format::GUIToRawMappingUnit::entries),
                           &dna3::format::GUIToRawMappingUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::GUIToRawMappingUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

struct RawControlIdTableUnit
    : n2io::UnitDef<dna3::units::rawControlIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "rawControls";
    }

    n2io::SlotMap<dna3::objects::RawControl.value> slotMap;
    n2io::Array<n2io::String> names;
    // Control flavour (Raw / PSD / ML / RBF / Extension / GUI) is the PID's objectType -
    // each flavour has its own id table, so no `types` column.
    n2io::Array<float> minValues;
    n2io::Array<float> maxValues;
    n2io::Array<std::uint32_t> flags;  // dna3::objectFlags bitmask

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::RawControlIdTableUnit> {
    struct SlotMapField : Field<dna3::format::RawControlIdTableUnit,
                                decltype(dna3::format::RawControlIdTableUnit::slotMap),
                                &dna3::format::RawControlIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::RawControlIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::RawControlIdTableUnit,
                         decltype(dna3::format::RawControlIdTableUnit::names),
                         &dna3::format::RawControlIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::RawControlIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct MinValues : Field<dna3::format::RawControlIdTableUnit,
                             decltype(dna3::format::RawControlIdTableUnit::minValues),
                             &dna3::format::RawControlIdTableUnit::minValues> {
        using Column = DataColumn<MinValues>;
        static const std::size_t kOffset = offsetof(dna3::format::RawControlIdTableUnit, minValues);
        static constexpr const char* name() {
            return "minValues";
        }
    };
    struct MaxValues : Field<dna3::format::RawControlIdTableUnit,
                             decltype(dna3::format::RawControlIdTableUnit::maxValues),
                             &dna3::format::RawControlIdTableUnit::maxValues> {
        using Column = DataColumn<MaxValues>;
        static const std::size_t kOffset = offsetof(dna3::format::RawControlIdTableUnit, maxValues);
        static constexpr const char* name() {
            return "maxValues";
        }
    };
    struct Flags : Field<dna3::format::RawControlIdTableUnit,
                         decltype(dna3::format::RawControlIdTableUnit::flags),
                         &dna3::format::RawControlIdTableUnit::flags> {
        using Column = DataColumn<Flags>;
        static const std::size_t kOffset = offsetof(dna3::format::RawControlIdTableUnit, flags);
        static constexpr const char* name() {
            return "flags";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, MinValues, MaxValues, Flags>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// BlendShapeChannelIdTable: channel identity and, per slot, the
// control driving the channel (`controlIds[s]`, null = undriven). No
// linear-band transform: a channel follows its driving control 1:1 within
// the channel's domain.
struct BlendShapeChannelIdTableUnit
    : n2io::UnitDef<dna3::units::blendShapeChannelIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "blendShapeChannels";
    }

    n2io::SlotMap<dna3::objects::BlendShapeChannel.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> controlIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::BlendShapeChannelIdTableUnit> {
    struct SlotMapField : Field<dna3::format::BlendShapeChannelIdTableUnit,
                                decltype(dna3::format::BlendShapeChannelIdTableUnit::slotMap),
                                &dna3::format::BlendShapeChannelIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::BlendShapeChannelIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::BlendShapeChannelIdTableUnit,
                         decltype(dna3::format::BlendShapeChannelIdTableUnit::names),
                         &dna3::format::BlendShapeChannelIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::BlendShapeChannelIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct ControlIds : Field<dna3::format::BlendShapeChannelIdTableUnit,
                              decltype(dna3::format::BlendShapeChannelIdTableUnit::controlIds),
                              &dna3::format::BlendShapeChannelIdTableUnit::controlIds> {
        using Column = RefColumn<ControlIds>;
        using Reference = ReferenceSpec<CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::BlendShapeChannelIdTableUnit, controlIds);
        static constexpr const char* name() {
            return "controlIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, ControlIds>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MeshBlendShapeChannelMapping: (mesh, channel) usage pairs - the one
// home of which blend-shape channels each mesh is authored against.
// Independent of BlendShapeTargetsUnit so it survives filters dropping the
// target payload and is present even for rigs with no baked deltas (ML-only
// rigs); a target's blendShapeChannelIds is its payload's key, and dna3algo::validate
// holds every resident target's pair to an entry here.
struct MeshBlendShapeChannelMappingUnit
    : n2io::UnitDef<dna3::units::meshBlendShapeChannelMapping, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "meshBlendShapeChannelMappings";
    }

    n2io::Array<dna3::MeshBlendShapeChannelMapping> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<BlendShapeChannelIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// AnimatedMapIdTable: an animated map is one texture channel - the
// rig-logic output activating `textureMapIds[s]` over the one mask
// `textureMaskIds[s]` (both null = a channel without a texture binding, which is
// legal). Its driving rows live in AnimatedMapMapping at the same LOD,
// and the phases activating it are those rows' controlId cells read as
// phases' driving controls. Contract, checked by dna3algo::validate: a
// (texture map, mask) pair binds one map of a fragment.
struct AnimatedMapIdTableUnit
    : n2io::UnitDef<dna3::units::animatedMapIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "animatedMaps";
    }

    n2io::SlotMap<dna3::objects::AnimatedMap.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> textureMapIds;
    n2io::Array<n2io::PersistentId> textureMaskIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<TextureMapIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<TextureMaskIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MeshBlendShapeChannelMappingUnit> {
    struct Entries : Field<dna3::format::MeshBlendShapeChannelMappingUnit,
                           decltype(dna3::format::MeshBlendShapeChannelMappingUnit::entries),
                           &dna3::format::MeshBlendShapeChannelMappingUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MeshBlendShapeChannelMappingUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace n2io {

template<>
struct Reflect<dna3::format::AnimatedMapIdTableUnit> {
    struct SlotMapField : Field<dna3::format::AnimatedMapIdTableUnit,
                                decltype(dna3::format::AnimatedMapIdTableUnit::slotMap),
                                &dna3::format::AnimatedMapIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::AnimatedMapIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::AnimatedMapIdTableUnit,
                         decltype(dna3::format::AnimatedMapIdTableUnit::names),
                         &dna3::format::AnimatedMapIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::AnimatedMapIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct TextureMapIds : Field<dna3::format::AnimatedMapIdTableUnit,
                                 decltype(dna3::format::AnimatedMapIdTableUnit::textureMapIds),
                                 &dna3::format::AnimatedMapIdTableUnit::textureMapIds> {
        using Column = RefColumn<TextureMapIds>;
        using Reference = ReferenceSpec<Target<dna3::format::TextureMapIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::AnimatedMapIdTableUnit, textureMapIds);
        static constexpr const char* name() {
            return "textureMapIds";
        }
    };
    struct TextureMaskIds : Field<dna3::format::AnimatedMapIdTableUnit,
                                  decltype(dna3::format::AnimatedMapIdTableUnit::textureMaskIds),
                                  &dna3::format::AnimatedMapIdTableUnit::textureMaskIds> {
        using Column = RefColumn<TextureMaskIds>;
        using Reference = ReferenceSpec<Target<dna3::format::TextureMaskIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::AnimatedMapIdTableUnit, textureMaskIds);
        static constexpr const char* name() {
            return "textureMaskIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, TextureMapIds, TextureMaskIds>;
    using Bindings = BindingList<Binding<TextureMapIds, TextureMaskIds>>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// AnimatedMapMapping: per-mapping linear-band transform from a
// control to an animated map (same shape as GUIToRawMapping). Contract,
// checked by dna3algo::validate: a map's rows live in one unit of a
// fragment, active at the LODs its chunk's set states; a row of the map
// in a second unit is an Error.
struct AnimatedMapMappingUnit
    : n2io::UnitDef<dna3::units::animatedMapMapping, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "animatedMapMappings";
    }

    n2io::Array<dna3::AnimatedMapMapping> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<AnimatedMapIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::AnimatedMapMappingUnit> {
    struct Entries : Field<dna3::format::AnimatedMapMappingUnit,
                           decltype(dna3::format::AnimatedMapMappingUnit::entries),
                           &dna3::format::AnimatedMapMappingUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::AnimatedMapMappingUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// ExpressionIdTable (rig-global singleton): expression identity - SlotMap +
// names + parallel `types` + the ordered `expressionPhaseIds` the expression owns. An
// expression's VALUE surface is its phases (ExpressionPhaseIdTableUnit):
// every value reference names a phase.
struct ExpressionIdTableUnit : n2io::UnitDef<dna3::units::expressionIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "expressions";
    }

    n2io::SlotMap<dna3::objects::Expression.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<dna3::ExpressionType> types;
    // Phases in sequence order (one for a single-phase expression). Ownership
    // is exclusive: a phase is listed by exactly one expression.
    n2io::Array<n2io::Array<n2io::PersistentId>> expressionPhaseIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<ExpressionPhaseIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// ExpressionPhaseIdTable (rig-global singleton): the phases of every
// expression, owned and ordered through the expression's `expressionPhaseIds` list. Names
// are the exported, rig-facing ones.
struct ExpressionPhaseIdTableUnit
    : n2io::UnitDef<dna3::units::expressionPhaseIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "expressionPhases";
    }

    n2io::SlotMap<dna3::objects::ExpressionPhase.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<std::uint32_t> flags;  // dna3::objectFlags bitmask
    n2io::Array<n2io::PersistentId> drivingControlIds;
    n2io::Array<dna3::ExpressionFunctionType> functionTypes;
    n2io::Array<n2io::Array<n2io::PersistentId>> inputPhaseIds;
    n2io::Array<n2io::Array<float>> multipliers;
    n2io::Array<n2io::Array<n2io::PersistentId>> splitJointIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> splitMapIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<SplitJointIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<RawControlIdTableUnit, n2io::Plural>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Plural>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Plural>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Plural>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Plural>,
                                           n2io::Dependency<SplitMapIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<ExpressionIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::ExpressionIdTableUnit> {
    struct SlotMapField : Field<dna3::format::ExpressionIdTableUnit,
                                decltype(dna3::format::ExpressionIdTableUnit::slotMap),
                                &dna3::format::ExpressionIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::ExpressionIdTableUnit,
                         decltype(dna3::format::ExpressionIdTableUnit::names),
                         &dna3::format::ExpressionIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Types : Field<dna3::format::ExpressionIdTableUnit,
                         decltype(dna3::format::ExpressionIdTableUnit::types),
                         &dna3::format::ExpressionIdTableUnit::types> {
        using Column = DataColumn<Types>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionIdTableUnit, types);
        static constexpr const char* name() {
            return "types";
        }
    };
    struct ExpressionPhaseIds : Field<dna3::format::ExpressionIdTableUnit,
                                      decltype(dna3::format::ExpressionIdTableUnit::expressionPhaseIds),
                                      &dna3::format::ExpressionIdTableUnit::expressionPhaseIds> {
        using Column = RefColumn<ExpressionPhaseIds>;
        using Reference = ReferenceSpec<Target<dna3::format::ExpressionPhaseIdTableUnit>, n2io::OwnedList>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionIdTableUnit, expressionPhaseIds);
        static constexpr const char* name() {
            return "expressionPhaseIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Types, ExpressionPhaseIds>;
};

template<>
struct Reflect<dna3::format::ExpressionPhaseIdTableUnit> {
    struct SlotMapField : Field<dna3::format::ExpressionPhaseIdTableUnit,
                                decltype(dna3::format::ExpressionPhaseIdTableUnit::slotMap),
                                &dna3::format::ExpressionPhaseIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::ExpressionPhaseIdTableUnit,
                         decltype(dna3::format::ExpressionPhaseIdTableUnit::names),
                         &dna3::format::ExpressionPhaseIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Flags : Field<dna3::format::ExpressionPhaseIdTableUnit,
                         decltype(dna3::format::ExpressionPhaseIdTableUnit::flags),
                         &dna3::format::ExpressionPhaseIdTableUnit::flags> {
        using Column = DataColumn<Flags>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, flags);
        static constexpr const char* name() {
            return "flags";
        }
    };
    struct DrivingControlIds : Field<dna3::format::ExpressionPhaseIdTableUnit,
                                     decltype(dna3::format::ExpressionPhaseIdTableUnit::drivingControlIds),
                                     &dna3::format::ExpressionPhaseIdTableUnit::drivingControlIds> {
        using Column = RefColumn<DrivingControlIds>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, drivingControlIds);
        static constexpr const char* name() {
            return "drivingControlIds";
        }
    };
    struct FunctionTypes : Field<dna3::format::ExpressionPhaseIdTableUnit,
                                 decltype(dna3::format::ExpressionPhaseIdTableUnit::functionTypes),
                                 &dna3::format::ExpressionPhaseIdTableUnit::functionTypes> {
        using Column = DataColumn<FunctionTypes>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, functionTypes);
        static constexpr const char* name() {
            return "functionTypes";
        }
    };
    struct InputPhaseIds : Field<dna3::format::ExpressionPhaseIdTableUnit,
                                 decltype(dna3::format::ExpressionPhaseIdTableUnit::inputPhaseIds),
                                 &dna3::format::ExpressionPhaseIdTableUnit::inputPhaseIds> {
        using Column = RefColumn<InputPhaseIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::ExpressionPhaseIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, inputPhaseIds);
        static constexpr const char* name() {
            return "inputPhaseIds";
        }
    };
    struct Multipliers : Field<dna3::format::ExpressionPhaseIdTableUnit,
                               decltype(dna3::format::ExpressionPhaseIdTableUnit::multipliers),
                               &dna3::format::ExpressionPhaseIdTableUnit::multipliers> {
        using Column = DataColumn<Multipliers, ParallelTo<InputPhaseIds>>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, multipliers);
        static constexpr const char* name() {
            return "multipliers";
        }
    };
    struct SplitJointIds : Field<dna3::format::ExpressionPhaseIdTableUnit,
                                 decltype(dna3::format::ExpressionPhaseIdTableUnit::splitJointIds),
                                 &dna3::format::ExpressionPhaseIdTableUnit::splitJointIds> {
        using Column = RefColumn<SplitJointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::SplitJointIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, splitJointIds);
        static constexpr const char* name() {
            return "splitJointIds";
        }
    };
    struct SplitMapIds : Field<dna3::format::ExpressionPhaseIdTableUnit,
                               decltype(dna3::format::ExpressionPhaseIdTableUnit::splitMapIds),
                               &dna3::format::ExpressionPhaseIdTableUnit::splitMapIds> {
        using Column = RefColumn<SplitMapIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::SplitMapIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseIdTableUnit, splitMapIds);
        static constexpr const char* name() {
            return "splitMapIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField,
                                      Names,
                                      Flags,
                                      DrivingControlIds,
                                      FunctionTypes,
                                      InputPhaseIds,
                                      Multipliers,
                                      SplitJointIds,
                                      SplitMapIds>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// SplitJointIdTable (rig-global singleton): split joints with their own
// ObjectType so a Split-typed phase's `splitJointIds` address them by PID.
struct SplitJointIdTableUnit : n2io::UnitDef<dna3::units::splitJointIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "splitJoints";
    }

    n2io::SlotMap<dna3::objects::SplitJoint.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<float> multipliers;
    n2io::Array<tdm::fvec4> rotations;
    n2io::Array<dna3::JointAttribute4> rotationAttributes;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::SplitJointIdTableUnit> {
    struct SlotMapField : Field<dna3::format::SplitJointIdTableUnit,
                                decltype(dna3::format::SplitJointIdTableUnit::slotMap),
                                &dna3::format::SplitJointIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::SplitJointIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::SplitJointIdTableUnit,
                         decltype(dna3::format::SplitJointIdTableUnit::names),
                         &dna3::format::SplitJointIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::SplitJointIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Multipliers : Field<dna3::format::SplitJointIdTableUnit,
                               decltype(dna3::format::SplitJointIdTableUnit::multipliers),
                               &dna3::format::SplitJointIdTableUnit::multipliers> {
        using Column = DataColumn<Multipliers>;
        static const std::size_t kOffset = offsetof(dna3::format::SplitJointIdTableUnit, multipliers);
        static constexpr const char* name() {
            return "multipliers";
        }
    };
    struct Rotations : Field<dna3::format::SplitJointIdTableUnit,
                             decltype(dna3::format::SplitJointIdTableUnit::rotations),
                             &dna3::format::SplitJointIdTableUnit::rotations> {
        using Column = DataColumn<Rotations>;
        static const std::size_t kOffset = offsetof(dna3::format::SplitJointIdTableUnit, rotations);
        static constexpr const char* name() {
            return "rotations";
        }
    };
    struct RotationAttributes : Field<dna3::format::SplitJointIdTableUnit,
                                      decltype(dna3::format::SplitJointIdTableUnit::rotationAttributes),
                                      &dna3::format::SplitJointIdTableUnit::rotationAttributes> {
        using Column = DataColumn<RotationAttributes>;
        static const std::size_t kOffset = offsetof(dna3::format::SplitJointIdTableUnit, rotationAttributes);
        static constexpr const char* name() {
            return "rotationAttributes";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Multipliers, Rotations, RotationAttributes>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// PSDControlIdTable: one slot per PSD control. Names are empty when the
// source format has none. A PSD control is its own net: its value is
// product_i (inputControlIds[i].value * multipliers[i]) over controls of a
// driving flavour, no PSD control active with it among them (a control
// with no inputs is a constant), and the corrective phase it feeds names it in
// `drivingControlIds` like any control-driven phase. No link to the PSD
// definition it drives is stored.
struct PSDControlIdTableUnit
    : n2io::UnitDef<dna3::units::psdControlIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "psdControls";
    }

    n2io::SlotMap<dna3::objects::PSDControl.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::Array<n2io::PersistentId>> inputControlIds;
    n2io::Array<n2io::Array<float>> multipliers;

    using DependsOn = n2io::DependencyList<n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::PSDControlIdTableUnit> {
    struct SlotMapField : Field<dna3::format::PSDControlIdTableUnit,
                                decltype(dna3::format::PSDControlIdTableUnit::slotMap),
                                &dna3::format::PSDControlIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDControlIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::PSDControlIdTableUnit,
                         decltype(dna3::format::PSDControlIdTableUnit::names),
                         &dna3::format::PSDControlIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDControlIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct InputControlIds : Field<dna3::format::PSDControlIdTableUnit,
                                   decltype(dna3::format::PSDControlIdTableUnit::inputControlIds),
                                   &dna3::format::PSDControlIdTableUnit::inputControlIds> {
        using Column = RefColumn<InputControlIds, Anchor>;
        using Reference = ReferenceSpec<CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDControlIdTableUnit, inputControlIds);
        static constexpr const char* name() {
            return "inputControlIds";
        }
    };
    struct Multipliers : Field<dna3::format::PSDControlIdTableUnit,
                               decltype(dna3::format::PSDControlIdTableUnit::multipliers),
                               &dna3::format::PSDControlIdTableUnit::multipliers> {
        using Column = DataColumn<Multipliers, ParallelTo<InputControlIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDControlIdTableUnit, multipliers);
        static constexpr const char* name() {
            return "multipliers";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, InputControlIds, Multipliers>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// PSDDefinitionIdTable (rig-global singleton): a definition states one
// (complex, target, corrective) phase triplet, its triplet at offset 0. Its
// triplet at offset j is the phases j places past the stated ones, each
// along the first expression list of two phases or more holding its keyed
// stated phase: the complex's, the list's last where it holds fewer; the
// target's and the corrective's, none past the list's end, and none for a
// phase some definition states in that role. The first triplet holding a
// corrective phase - the stated ones in table order, then by definition
// and offset - stands for it. A role by position is no stored reference:
// referrers of such a phase does not name the definition. The controls
// computing a corrective are the PSD controls driving it
// (PSDControlIdTableUnit). The nesting layer is not stored: a triplet's is
// 1 + the deepest layer of the triplets below it, 1 where none is. A
// triplet is below another when the other's complex phase lists its
// corrective among its inputs, an input read through its Split source
// chain, or when its complex phase's base inputs - the keyed inputs whose
// chain ends at no triplet's corrective, compared as listed (a Split as
// itself, not its source), at least two - are a strict subset of the
// other's.
struct PSDDefinitionIdTableUnit
    : n2io::UnitDef<dna3::units::psdDefinitionIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "psdDefinitions";
    }

    n2io::SlotMap<dna3::objects::PSDDefinition.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> complexExpressionPhaseIds;
    n2io::Array<n2io::PersistentId> targetExpressionPhaseIds;
    n2io::Array<n2io::PersistentId> correctiveExpressionPhaseIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<ExpressionPhaseIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::PSDDefinitionIdTableUnit> {
    struct SlotMapField : Field<dna3::format::PSDDefinitionIdTableUnit,
                                decltype(dna3::format::PSDDefinitionIdTableUnit::slotMap),
                                &dna3::format::PSDDefinitionIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDDefinitionIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::PSDDefinitionIdTableUnit,
                         decltype(dna3::format::PSDDefinitionIdTableUnit::names),
                         &dna3::format::PSDDefinitionIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDDefinitionIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct ComplexExpressionPhaseIds : Field<dna3::format::PSDDefinitionIdTableUnit,
                                             decltype(dna3::format::PSDDefinitionIdTableUnit::complexExpressionPhaseIds),
                                             &dna3::format::PSDDefinitionIdTableUnit::complexExpressionPhaseIds> {
        using Column = RefColumn<ComplexExpressionPhaseIds>;
        using Reference = ReferenceSpec<Target<dna3::format::ExpressionPhaseIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDDefinitionIdTableUnit, complexExpressionPhaseIds);
        static constexpr const char* name() {
            return "complexExpressionPhaseIds";
        }
    };
    struct TargetExpressionPhaseIds : Field<dna3::format::PSDDefinitionIdTableUnit,
                                            decltype(dna3::format::PSDDefinitionIdTableUnit::targetExpressionPhaseIds),
                                            &dna3::format::PSDDefinitionIdTableUnit::targetExpressionPhaseIds> {
        using Column = RefColumn<TargetExpressionPhaseIds>;
        using Reference = ReferenceSpec<Target<dna3::format::ExpressionPhaseIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDDefinitionIdTableUnit, targetExpressionPhaseIds);
        static constexpr const char* name() {
            return "targetExpressionPhaseIds";
        }
    };
    struct CorrectiveExpressionPhaseIds : Field<dna3::format::PSDDefinitionIdTableUnit,
                                                decltype(dna3::format::PSDDefinitionIdTableUnit::correctiveExpressionPhaseIds),
                                                &dna3::format::PSDDefinitionIdTableUnit::correctiveExpressionPhaseIds> {
        using Column = RefColumn<CorrectiveExpressionPhaseIds>;
        using Reference = ReferenceSpec<Target<dna3::format::ExpressionPhaseIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::PSDDefinitionIdTableUnit, correctiveExpressionPhaseIds);
        static constexpr const char* name() {
            return "correctiveExpressionPhaseIds";
        }
    };
    using Fields = reflect::
        FieldList<SlotMapField, Names, ComplexExpressionPhaseIds, TargetExpressionPhaseIds, CorrectiveExpressionPhaseIds>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MeshIdTable: renderable + proxy meshes: a mesh is one
// LOD's, stored in a chunk stating that LOD alone, and a load keeps every
// unit Same-bound to the mesh table at its chunk. Names are
// distinct per LOD ("head_lod0", "head_lod1"). Exported flag = rendered
// (vs proxy/calc-only).
struct MeshIdTableUnit : n2io::UnitDef<dna3::units::meshIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "meshes";
    }

    n2io::SlotMap<dna3::objects::Mesh.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<std::uint32_t> flags;  // dna3::objectFlags bitmask
    // The mesh's declared shape, authored by every converter whether or not
    // a geometry payload is resident (zero is the value of a file no
    // converter wrote): its vertex count, the UV count of the set named
    // "uv0", else of its first listed set (the one channel DNA and RDF
    // carry), its face count and the cap on one vertex's skin influences.
    // numVertices is the one record of the mesh's vertex count: no
    // per-vertex table of the mesh stores its own, and dna3algo::validate
    // checks each against it wherever in the asset the table lives; a mesh
    // no validated mesh table holds is not checked.
    n2io::Array<std::uint32_t> numVertices;
    n2io::Array<std::uint32_t> numUVs;
    n2io::Array<std::uint32_t> numFaces;
    n2io::Array<std::uint32_t> maxInfluencesPerVertex;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MeshIdTableUnit> {
    struct SlotMapField : Field<dna3::format::MeshIdTableUnit,
                                decltype(dna3::format::MeshIdTableUnit::slotMap),
                                &dna3::format::MeshIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::MeshIdTableUnit,
                         decltype(dna3::format::MeshIdTableUnit::names),
                         &dna3::format::MeshIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Flags : Field<dna3::format::MeshIdTableUnit,
                         decltype(dna3::format::MeshIdTableUnit::flags),
                         &dna3::format::MeshIdTableUnit::flags> {
        using Column = DataColumn<Flags>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshIdTableUnit, flags);
        static constexpr const char* name() {
            return "flags";
        }
    };
    struct NumVertices : Field<dna3::format::MeshIdTableUnit,
                               decltype(dna3::format::MeshIdTableUnit::numVertices),
                               &dna3::format::MeshIdTableUnit::numVertices> {
        using Column = DataColumn<NumVertices>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshIdTableUnit, numVertices);
        static constexpr const char* name() {
            return "numVertices";
        }
    };
    struct NumUVs : Field<dna3::format::MeshIdTableUnit,
                          decltype(dna3::format::MeshIdTableUnit::numUVs),
                          &dna3::format::MeshIdTableUnit::numUVs> {
        using Column = DataColumn<NumUVs>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshIdTableUnit, numUVs);
        static constexpr const char* name() {
            return "numUVs";
        }
    };
    struct NumFaces : Field<dna3::format::MeshIdTableUnit,
                            decltype(dna3::format::MeshIdTableUnit::numFaces),
                            &dna3::format::MeshIdTableUnit::numFaces> {
        using Column = DataColumn<NumFaces>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshIdTableUnit, numFaces);
        static constexpr const char* name() {
            return "numFaces";
        }
    };
    struct MaxInfluencesPerVertex : Field<dna3::format::MeshIdTableUnit,
                                          decltype(dna3::format::MeshIdTableUnit::maxInfluencesPerVertex),
                                          &dna3::format::MeshIdTableUnit::maxInfluencesPerVertex> {
        using Column = DataColumn<MaxInfluencesPerVertex>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshIdTableUnit, maxInfluencesPerVertex);
        static constexpr const char* name() {
            return "maxInfluencesPerVertex";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Flags, NumVertices, NumUVs, NumFaces, MaxInfluencesPerVertex>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MeshGeometry: `MeshGeometry` entries keyed by their `meshId` owner cell.
struct MeshGeometryUnit : n2io::UnitDef<dna3::units::meshGeometry, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "meshGeometries";
    }

    n2io::Array<dna3::MeshGeometry> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<UVSetIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// MeshSkin: `MeshSkin` entries keyed by their `meshId` owner cell.
struct MeshSkinUnit : n2io::UnitDef<dna3::units::meshSkin, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "meshSkins";
    }

    n2io::Array<dna3::MeshSkin> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// BlendShapeTargets: one `BlendShapeTarget` entry per mesh. Back-ref
// direction (meshId / blendShapeChannelIds on the entry) keeps the unit droppable without
// dangling refs - targets are the largest payload, so "geometry without blend
// targets" is a first-class load.
struct BlendShapeTargetsUnit
    : n2io::UnitDef<dna3::units::blendShapeTargets, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "blendShapeTargets";
    }

    n2io::Array<dna3::BlendShapeTarget> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<BlendShapeChannelIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// JointVisualMetadata: per-joint editor data, entries keyed by the
// `jointIds` owner column so runtime loads can filter the unit out. Separate
// from JointIdTable so visual changes never bump that unit's revision. Its
// entries share their joints' chunk: a LOD load holds the entries of the
// joints it holds.
struct JointVisualMetadataUnit
    : n2io::UnitDef<dna3::units::jointVisualMetadata, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "jointVisualMetadata";
    }

    n2io::Array<n2io::PersistentId> jointIds;
    // RGB as floats: 24-bit packing would lose sub-8-bit source precision on
    // round-trip.
    n2io::Array<tdm::fvec3> colors;
    n2io::Array<float> radii;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// JointSymmetry: per-joint mirror metadata keyed by the `jointIds` owner
// column, a joint's row in the chunk whose joint table holds it;
// `mirrorJointIds` self-ref = center / unpaired. Editor-only, droppable.
struct JointSymmetryUnit : n2io::UnitDef<dna3::units::jointSymmetry, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "jointSymmetries";
    }

    n2io::Array<n2io::PersistentId> jointIds;
    n2io::Array<n2io::PersistentId> mirrorJointIds;
    n2io::Array<dna3::SymmetrySide> sides;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::BlendShapeTargetsUnit> {
    struct Entries : Field<dna3::format::BlendShapeTargetsUnit,
                           decltype(dna3::format::BlendShapeTargetsUnit::entries),
                           &dna3::format::BlendShapeTargetsUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::BlendShapeTargetsUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

template<>
struct Reflect<dna3::format::MeshGeometryUnit> {
    struct Entries : Field<dna3::format::MeshGeometryUnit,
                           decltype(dna3::format::MeshGeometryUnit::entries),
                           &dna3::format::MeshGeometryUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MeshGeometryUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

template<>
struct Reflect<dna3::format::MeshSkinUnit> {
    struct Entries
        : Field<dna3::format::MeshSkinUnit, decltype(dna3::format::MeshSkinUnit::entries), &dna3::format::MeshSkinUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MeshSkinUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace n2io {

// Unkeyed: jointIds is the entries' owning identity, the other columns are
// entry-aligned with it.
template<>
struct Reflect<dna3::format::JointVisualMetadataUnit> {
    struct JointIds : Field<dna3::format::JointVisualMetadataUnit,
                            decltype(dna3::format::JointVisualMetadataUnit::jointIds),
                            &dna3::format::JointVisualMetadataUnit::jointIds> {
        using Column = RefColumn<JointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::JointVisualMetadataUnit, jointIds);
        static constexpr const char* name() {
            return "jointIds";
        }
    };
    struct Colors : Field<dna3::format::JointVisualMetadataUnit,
                          decltype(dna3::format::JointVisualMetadataUnit::colors),
                          &dna3::format::JointVisualMetadataUnit::colors> {
        using Column = DataColumn<Colors, ParallelTo<JointIds>>;
        static const std::size_t kOffset = offsetof(dna3::format::JointVisualMetadataUnit, colors);
        static constexpr const char* name() {
            return "colors";
        }
    };
    struct Radii : Field<dna3::format::JointVisualMetadataUnit,
                         decltype(dna3::format::JointVisualMetadataUnit::radii),
                         &dna3::format::JointVisualMetadataUnit::radii> {
        using Column = DataColumn<Radii, ParallelTo<JointIds>>;
        static const std::size_t kOffset = offsetof(dna3::format::JointVisualMetadataUnit, radii);
        static constexpr const char* name() {
            return "radii";
        }
    };
    using Fields = reflect::FieldList<JointIds, Colors, Radii>;
};

template<>
struct Reflect<dna3::format::JointSymmetryUnit> {
    struct JointIds : Field<dna3::format::JointSymmetryUnit,
                            decltype(dna3::format::JointSymmetryUnit::jointIds),
                            &dna3::format::JointSymmetryUnit::jointIds> {
        using Column = RefColumn<JointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::JointSymmetryUnit, jointIds);
        static constexpr const char* name() {
            return "jointIds";
        }
    };
    struct MirrorJointIds : Field<dna3::format::JointSymmetryUnit,
                                  decltype(dna3::format::JointSymmetryUnit::mirrorJointIds),
                                  &dna3::format::JointSymmetryUnit::mirrorJointIds> {
        using Column = RefColumn<MirrorJointIds, ParallelTo<JointIds, Required>>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::JointSymmetryUnit, mirrorJointIds);
        static constexpr const char* name() {
            return "mirrorJointIds";
        }
    };
    struct Sides : Field<dna3::format::JointSymmetryUnit,
                         decltype(dna3::format::JointSymmetryUnit::sides),
                         &dna3::format::JointSymmetryUnit::sides> {
        using Column = DataColumn<Sides, ParallelTo<JointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::JointSymmetryUnit, sides);
        static constexpr const char* name() {
            return "sides";
        }
    };
    using Fields = reflect::FieldList<JointIds, MirrorJointIds, Sides>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// ExpressionPhaseMeshDeformation: (phase, mesh, deformation type) join
// table, an entry in the unit holding its mesh.
struct ExpressionPhaseMeshDeformationUnit
    : n2io::UnitDef<dna3::units::expressionPhaseMeshDeformation, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "expressionPhaseMeshDeformations";
    }

    n2io::Array<dna3::ExpressionPhaseMeshDeformation> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExpressionPhaseIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// MeshSymmetry: per-mesh per-vertex symmetry pairings + side
// classification.
struct MeshSymmetryUnit : n2io::UnitDef<dna3::units::meshSymmetry, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "meshSymmetries";
    }

    n2io::Array<dna3::MeshSymmetry> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// SplitMapIdTable (rig-global singleton): identity table for split maps.
struct SplitMapIdTableUnit : n2io::UnitDef<dna3::units::splitMapIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "splitMaps";
    }

    n2io::SlotMap<dna3::objects::SplitMap.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::ExpressionPhaseMeshDeformationUnit> {
    struct Entries : Field<dna3::format::ExpressionPhaseMeshDeformationUnit,
                           decltype(dna3::format::ExpressionPhaseMeshDeformationUnit::entries),
                           &dna3::format::ExpressionPhaseMeshDeformationUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::ExpressionPhaseMeshDeformationUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

template<>
struct Reflect<dna3::format::MeshSymmetryUnit> {
    struct Entries : Field<dna3::format::MeshSymmetryUnit,
                           decltype(dna3::format::MeshSymmetryUnit::entries),
                           &dna3::format::MeshSymmetryUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MeshSymmetryUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace n2io {

template<>
struct Reflect<dna3::format::SplitMapIdTableUnit> {
    struct SlotMapField : Field<dna3::format::SplitMapIdTableUnit,
                                decltype(dna3::format::SplitMapIdTableUnit::slotMap),
                                &dna3::format::SplitMapIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::SplitMapIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::SplitMapIdTableUnit,
                         decltype(dna3::format::SplitMapIdTableUnit::names),
                         &dna3::format::SplitMapIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::SplitMapIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// SplitMapMask: one `SplitMapMask` entry per (splitMap, mesh) pair,
// in the chunk of the mesh's entry; back-ref direction keeps the unit
// droppable.
struct SplitMapMaskUnit : n2io::UnitDef<dna3::units::splitMapMask, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "splitMapMasks";
    }

    n2io::Array<dna3::SplitMapMask> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<SplitMapIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// TextureMapType (rig-global singleton): free-form semantic texture slot names
// ("BaseColor", "Normal", ...).
struct TextureMapTypeIdTableUnit
    : n2io::UnitDef<dna3::units::textureMapTypeIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "textureMapTypes";
    }

    n2io::SlotMap<dna3::objects::TextureMapType.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::SplitMapMaskUnit> {
    struct Entries : Field<dna3::format::SplitMapMaskUnit,
                           decltype(dna3::format::SplitMapMaskUnit::entries),
                           &dna3::format::SplitMapMaskUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::SplitMapMaskUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace n2io {

template<>
struct Reflect<dna3::format::TextureMapTypeIdTableUnit> {
    struct SlotMapField : Field<dna3::format::TextureMapTypeIdTableUnit,
                                decltype(dna3::format::TextureMapTypeIdTableUnit::slotMap),
                                &dna3::format::TextureMapTypeIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMapTypeIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::TextureMapTypeIdTableUnit,
                         decltype(dna3::format::TextureMapTypeIdTableUnit::names),
                         &dna3::format::TextureMapTypeIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMapTypeIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// TextureMap (rig-global singleton): concrete texture instances, each filling
// one TextureMapType slot.
struct TextureMapIdTableUnit : n2io::UnitDef<dna3::units::textureMapIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "textureMaps";
    }

    n2io::SlotMap<dna3::objects::TextureMap.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> textureMapTypeIds;
    n2io::Array<std::uint8_t> isBaseFlags;  // 1 = base texture, 0 = animated / expression-driven override

    using DependsOn = n2io::DependencyList<n2io::Dependency<TextureMapTypeIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::TextureMapIdTableUnit> {
    struct SlotMapField : Field<dna3::format::TextureMapIdTableUnit,
                                decltype(dna3::format::TextureMapIdTableUnit::slotMap),
                                &dna3::format::TextureMapIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMapIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::TextureMapIdTableUnit,
                         decltype(dna3::format::TextureMapIdTableUnit::names),
                         &dna3::format::TextureMapIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMapIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct TextureMapTypeIds : Field<dna3::format::TextureMapIdTableUnit,
                                     decltype(dna3::format::TextureMapIdTableUnit::textureMapTypeIds),
                                     &dna3::format::TextureMapIdTableUnit::textureMapTypeIds> {
        using Column = RefColumn<TextureMapTypeIds>;
        using Reference = ReferenceSpec<Target<dna3::format::TextureMapTypeIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMapIdTableUnit, textureMapTypeIds);
        static constexpr const char* name() {
            return "textureMapTypeIds";
        }
    };
    struct IsBaseFlags : Field<dna3::format::TextureMapIdTableUnit,
                               decltype(dna3::format::TextureMapIdTableUnit::isBaseFlags),
                               &dna3::format::TextureMapIdTableUnit::isBaseFlags> {
        using Column = DataColumn<IsBaseFlags>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMapIdTableUnit, isBaseFlags);
        static constexpr const char* name() {
            return "isBaseFlags";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, TextureMapTypeIds, IsBaseFlags>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// TextureMask (rig-global singleton): named activation regions an animated
// map's `textureMaskIds` cell names.
struct TextureMaskIdTableUnit
    : n2io::UnitDef<dna3::units::textureMaskIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "textureMasks";
    }

    n2io::SlotMap<dna3::objects::TextureMask.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::TextureMaskIdTableUnit> {
    struct SlotMapField : Field<dna3::format::TextureMaskIdTableUnit,
                                decltype(dna3::format::TextureMaskIdTableUnit::slotMap),
                                &dna3::format::TextureMaskIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMaskIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::TextureMaskIdTableUnit,
                         decltype(dna3::format::TextureMaskIdTableUnit::names),
                         &dna3::format::TextureMaskIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::TextureMaskIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// Shader (rig-global singleton): rendering shaders with per-shader inputs and
// parameters nested inline.
struct ShaderIdTableUnit : n2io::UnitDef<dna3::units::shaderIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "shaders";
    }

    n2io::SlotMap<dna3::objects::Shader.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<dna3::ShaderType> types;
    n2io::Array<n2io::Array<dna3::ShaderInput>> inputs;
    n2io::Array<n2io::Array<dna3::ShaderParameter>> parameters;

    using DependsOn = n2io::DependencyList<n2io::Dependency<TextureMapTypeIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<UVSetIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::ShaderIdTableUnit> {
    struct SlotMapField : Field<dna3::format::ShaderIdTableUnit,
                                decltype(dna3::format::ShaderIdTableUnit::slotMap),
                                &dna3::format::ShaderIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::ShaderIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::ShaderIdTableUnit,
                         decltype(dna3::format::ShaderIdTableUnit::names),
                         &dna3::format::ShaderIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::ShaderIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Types : Field<dna3::format::ShaderIdTableUnit,
                         decltype(dna3::format::ShaderIdTableUnit::types),
                         &dna3::format::ShaderIdTableUnit::types> {
        using Column = DataColumn<Types>;
        static const std::size_t kOffset = offsetof(dna3::format::ShaderIdTableUnit, types);
        static constexpr const char* name() {
            return "types";
        }
    };
    struct Inputs : Field<dna3::format::ShaderIdTableUnit,
                          decltype(dna3::format::ShaderIdTableUnit::inputs),
                          &dna3::format::ShaderIdTableUnit::inputs> {
        using Column = DataColumn<Inputs>;
        static const std::size_t kOffset = offsetof(dna3::format::ShaderIdTableUnit, inputs);
        static constexpr const char* name() {
            return "inputs";
        }
    };
    struct Parameters : Field<dna3::format::ShaderIdTableUnit,
                              decltype(dna3::format::ShaderIdTableUnit::parameters),
                              &dna3::format::ShaderIdTableUnit::parameters> {
        using Column = DataColumn<Parameters>;
        static const std::size_t kOffset = offsetof(dna3::format::ShaderIdTableUnit, parameters);
        static constexpr const char* name() {
            return "parameters";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Types, Inputs, Parameters>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MeshShaderAssignment: (mesh, shader) join; meshes may share a shader.
struct MeshShaderAssignmentUnit
    : n2io::UnitDef<dna3::units::meshShaderAssignment, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "meshShaderAssignments";
    }

    n2io::Array<dna3::MeshShaderAssignment> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ShaderIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// Twist: `inputJointIds[g]` lists the one driver joint (a second is a
// validation finding: no evaluator reads it). The driver's rotation - its
// local rotation, the delta from neutral - is read as swing * twist: twist
// is the rotation's component about `axes[g]` (the quaternion's coordinate
// along the axis with its scalar part, renormalized; the identity when both
// vanish) and is applied first, swing = rotation * inverse(twist) after it,
// so the axis is the driver's own local axis, not its parent's. The twist
// drives `outputJointIds[g]`. `blendWeights[g]` holds one record per output
// joint, a weight w per sign of the twist angle; the output receives
// base^(1 - w), the base named by `forms[g]`: CounterRotation - the outputs
// are children of the driver and inherit its twist; base = inverse(twist),
// so the child keeps twist^w (w = 1 keeps all of it, w = 0 cancels all of
// it). Direct - the driver is the outputs' child / end joint, so they
// inherit nothing; base = twist, so the output receives twist^(1 - w) (w =
// 0 follows the driver fully, w = 1 receives nothing). A symmetric twist
// authors both signs equal. Inputs are joints. Its chunk's set is the LODs
// its output joints are active at.
struct TwistIdTableUnit : n2io::UnitDef<dna3::units::twistIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "twists";
    }

    n2io::SlotMap<dna3::objects::Twist.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<dna3::TwistAxis> axes;
    n2io::Array<n2io::Array<n2io::PersistentId>> inputJointIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> outputJointIds;
    n2io::Array<n2io::Array<dna3::TwistWeight>> blendWeights;
    n2io::Array<dna3::BlendType> forms;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MeshShaderAssignmentUnit> {
    struct Entries : Field<dna3::format::MeshShaderAssignmentUnit,
                           decltype(dna3::format::MeshShaderAssignmentUnit::entries),
                           &dna3::format::MeshShaderAssignmentUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MeshShaderAssignmentUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace n2io {

template<>
struct Reflect<dna3::format::TwistIdTableUnit> {
    struct SlotMapField : Field<dna3::format::TwistIdTableUnit,
                                decltype(dna3::format::TwistIdTableUnit::slotMap),
                                &dna3::format::TwistIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::TwistIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::TwistIdTableUnit,
                         decltype(dna3::format::TwistIdTableUnit::names),
                         &dna3::format::TwistIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::TwistIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Axes : Field<dna3::format::TwistIdTableUnit,
                        decltype(dna3::format::TwistIdTableUnit::axes),
                        &dna3::format::TwistIdTableUnit::axes> {
        using Column = DataColumn<Axes>;
        static const std::size_t kOffset = offsetof(dna3::format::TwistIdTableUnit, axes);
        static constexpr const char* name() {
            return "axes";
        }
    };
    struct InputJointIds : Field<dna3::format::TwistIdTableUnit,
                                 decltype(dna3::format::TwistIdTableUnit::inputJointIds),
                                 &dna3::format::TwistIdTableUnit::inputJointIds> {
        using Column = RefColumn<InputJointIds>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::TwistIdTableUnit, inputJointIds);
        static constexpr const char* name() {
            return "inputJointIds";
        }
    };
    struct OutputJointIds : Field<dna3::format::TwistIdTableUnit,
                                  decltype(dna3::format::TwistIdTableUnit::outputJointIds),
                                  &dna3::format::TwistIdTableUnit::outputJointIds> {
        using Column = RefColumn<OutputJointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::TwistIdTableUnit, outputJointIds);
        static constexpr const char* name() {
            return "outputJointIds";
        }
    };
    struct BlendWeights : Field<dna3::format::TwistIdTableUnit,
                                decltype(dna3::format::TwistIdTableUnit::blendWeights),
                                &dna3::format::TwistIdTableUnit::blendWeights> {
        using Column = DataColumn<BlendWeights, ParallelTo<OutputJointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::TwistIdTableUnit, blendWeights);
        static constexpr const char* name() {
            return "blendWeights";
        }
    };
    struct Forms : Field<dna3::format::TwistIdTableUnit,
                         decltype(dna3::format::TwistIdTableUnit::forms),
                         &dna3::format::TwistIdTableUnit::forms> {
        using Column = DataColumn<Forms>;
        static const std::size_t kOffset = offsetof(dna3::format::TwistIdTableUnit, forms);
        static constexpr const char* name() {
            return "forms";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Axes, InputJointIds, OutputJointIds, BlendWeights, Forms>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// Swing: `inputJointIds[g]` lists the one driver joint (a second is a
// validation finding: no evaluator reads it); its rotation is read as swing
// * twist about `axes[g]`, the driver's own local axis, and the swing - the
// rotation with its twist removed - drives `outputJointIds[g]`.
// `blendWeights[g]` holds one float per output joint (the swing angle is
// non-negative, so one sign suffices), a weight w read in `forms[g]`:
// CounterRotation - the outputs are children of the driver and inherit its
// swing; the output receives inverse(twist) * inverse(swing)^(1 - w), so
// the child keeps swing^w and none of the driver's twist. Direct - the
// outputs are not the driver's children and receive swing^(1 - w): a
// follower outside the driver's subtree (a scapula taking part of the upper
// arm's swing) is unexpressible without it. Separate identity from Twist
// because rigs can have one without the other. Its chunk's set is the LODs
// its output joints are active at.
struct SwingIdTableUnit : n2io::UnitDef<dna3::units::swingIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "swings";
    }

    n2io::SlotMap<dna3::objects::Swing.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<dna3::TwistAxis> axes;
    n2io::Array<n2io::Array<n2io::PersistentId>> inputJointIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> outputJointIds;
    n2io::Array<n2io::Array<float>> blendWeights;
    n2io::Array<dna3::BlendType> forms;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::SwingIdTableUnit> {
    struct SlotMapField : Field<dna3::format::SwingIdTableUnit,
                                decltype(dna3::format::SwingIdTableUnit::slotMap),
                                &dna3::format::SwingIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::SwingIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::SwingIdTableUnit,
                         decltype(dna3::format::SwingIdTableUnit::names),
                         &dna3::format::SwingIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::SwingIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Axes : Field<dna3::format::SwingIdTableUnit,
                        decltype(dna3::format::SwingIdTableUnit::axes),
                        &dna3::format::SwingIdTableUnit::axes> {
        using Column = DataColumn<Axes>;
        static const std::size_t kOffset = offsetof(dna3::format::SwingIdTableUnit, axes);
        static constexpr const char* name() {
            return "axes";
        }
    };
    struct InputJointIds : Field<dna3::format::SwingIdTableUnit,
                                 decltype(dna3::format::SwingIdTableUnit::inputJointIds),
                                 &dna3::format::SwingIdTableUnit::inputJointIds> {
        using Column = RefColumn<InputJointIds>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::SwingIdTableUnit, inputJointIds);
        static constexpr const char* name() {
            return "inputJointIds";
        }
    };
    struct OutputJointIds : Field<dna3::format::SwingIdTableUnit,
                                  decltype(dna3::format::SwingIdTableUnit::outputJointIds),
                                  &dna3::format::SwingIdTableUnit::outputJointIds> {
        using Column = RefColumn<OutputJointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::SwingIdTableUnit, outputJointIds);
        static constexpr const char* name() {
            return "outputJointIds";
        }
    };
    struct BlendWeights : Field<dna3::format::SwingIdTableUnit,
                                decltype(dna3::format::SwingIdTableUnit::blendWeights),
                                &dna3::format::SwingIdTableUnit::blendWeights> {
        using Column = DataColumn<BlendWeights, ParallelTo<OutputJointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::SwingIdTableUnit, blendWeights);
        static constexpr const char* name() {
            return "blendWeights";
        }
    };
    struct Forms : Field<dna3::format::SwingIdTableUnit,
                         decltype(dna3::format::SwingIdTableUnit::forms),
                         &dna3::format::SwingIdTableUnit::forms> {
        using Column = DataColumn<Forms>;
        static const std::size_t kOffset = offsetof(dna3::format::SwingIdTableUnit, forms);
        static constexpr const char* name() {
            return "forms";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Axes, InputJointIds, OutputJointIds, BlendWeights, Forms>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// The two constraint tables, TransformConstraint and DirectionConstraint, share
// one contract. For entry c, every joint read in the frame of the
// constrained joint's parent through the joint hierarchy, no world frame
// involved; along the hierarchy between a read joint and that frame
// rotations compose as a rigid chain, and a scale, non-uniform or mirroring
// included, scales the translations carried through it and enters no
// rotation:
//
//   J   = constrainedJointIds[c]             the constrained joint, which the entry belongs to
//   T_i = the transform of targetJointIds[c][i]
//   w_i = targetWeights[c][i] * control_i    control_i: the value of targetWeightControlIds[c][i], 1 where it is null
//   R   = the entry's result, defined per table; J's neutral where sum(w_i) = 0
//   J's attributes[c] = R                    as J's local transform, every other attribute staying J's own
//
// `targetWeights[c][i]` is any finite value, zero included, no sign or sum
// rule; the control is of any driving flavour, and an empty
// `targetWeightControlIds[c]` is null for every target. A (joint, attribute)
// has ONE absolute writer across both tables, the twist and swing outputs
// and the ML transform scatter outputs, and no delta group row: writers are
// exclusive, never composed (an Euler attribute and the quaternion are one
// rotation, so a quaternion writer excludes every rotation attribute of the
// joint and an Euler writer excludes the quaternion). Nothing orders the
// entries: the consumer derives its evaluation order from the joints an
// entry reads - its references and the hierarchy between them and the
// constrained joint's parent frame; a cycle in that dependency is
// EvaluationDependencyCycle's. An entry is active only where the
// constrained joint and every joint it names are; where one is absent it is
// not listed at that LOD, never re-targeted. Its chunk's set is the LODs its
// constrained joint is active at. Quaternions are XYZW; translations are in the
// descriptor's translation measure.

// TransformConstraint: the weighted blend of the targets' transforms.
//
//   T_i'          = T_i * targetOffsets[c][i]          the offset in target i's frame
//   B             = blend(T_1' .. T_n'; w_1 .. w_n)    rotations by interpolationModes[c]
//   R.translation = B.translation + offsets[c].translation
//   R.rotation    = B.rotation * offsets[c].rotation   right-multiplied
//   R.scale       = B.scale * offsets[c].scale         per element
//
// `attributes[c]` lists any of the thirteen attributes, each once, a
// quaternion whole, Euler and quaternion never together (an empty list is a
// validation finding). An empty `targetOffsets[c]` is the identity for every
// target. `offsetSources[c]` names the one of `targetOffsets[c]` and
// `offsets[c]` the consumer derives, if either. `interpolationModes[c]` is
// read when a rotation attribute is listed.
struct TransformConstraintIdTableUnit
    : n2io::UnitDef<dna3::units::transformConstraintIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "transformConstraints";
    }

    n2io::SlotMap<dna3::objects::TransformConstraint.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> constrainedJointIds;
    n2io::Array<n2io::Array<dna3::JointAttribute>> attributes;
    n2io::Array<n2io::Array<n2io::PersistentId>> targetJointIds;
    n2io::Array<n2io::Array<float>> targetWeights;
    n2io::Array<n2io::Array<n2io::PersistentId>> targetWeightControlIds;
    n2io::Array<n2io::Array<dna3::TransformOffset>> targetOffsets;
    n2io::Array<dna3::TransformOffset> offsets;
    n2io::Array<dna3::OffsetSource> offsetSources;
    n2io::Array<dna3::InterpolationMode> interpolationModes;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::TransformConstraintIdTableUnit> {
    struct SlotMapField : Field<dna3::format::TransformConstraintIdTableUnit,
                                decltype(dna3::format::TransformConstraintIdTableUnit::slotMap),
                                &dna3::format::TransformConstraintIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::TransformConstraintIdTableUnit,
                         decltype(dna3::format::TransformConstraintIdTableUnit::names),
                         &dna3::format::TransformConstraintIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct ConstrainedJointIds : Field<dna3::format::TransformConstraintIdTableUnit,
                                       decltype(dna3::format::TransformConstraintIdTableUnit::constrainedJointIds),
                                       &dna3::format::TransformConstraintIdTableUnit::constrainedJointIds> {
        using Column = RefColumn<ConstrainedJointIds>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, constrainedJointIds);
        static constexpr const char* name() {
            return "constrainedJointIds";
        }
    };
    struct Attributes : Field<dna3::format::TransformConstraintIdTableUnit,
                              decltype(dna3::format::TransformConstraintIdTableUnit::attributes),
                              &dna3::format::TransformConstraintIdTableUnit::attributes> {
        using Column = DataColumn<Attributes, Anchor>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, attributes);
        static constexpr const char* name() {
            return "attributes";
        }
    };
    struct TargetJointIds : Field<dna3::format::TransformConstraintIdTableUnit,
                                  decltype(dna3::format::TransformConstraintIdTableUnit::targetJointIds),
                                  &dna3::format::TransformConstraintIdTableUnit::targetJointIds> {
        using Column = RefColumn<TargetJointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, targetJointIds);
        static constexpr const char* name() {
            return "targetJointIds";
        }
    };
    struct TargetWeights : Field<dna3::format::TransformConstraintIdTableUnit,
                                 decltype(dna3::format::TransformConstraintIdTableUnit::targetWeights),
                                 &dna3::format::TransformConstraintIdTableUnit::targetWeights> {
        using Column = DataColumn<TargetWeights, ParallelTo<TargetJointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, targetWeights);
        static constexpr const char* name() {
            return "targetWeights";
        }
    };
    struct TargetWeightControlIds : Field<dna3::format::TransformConstraintIdTableUnit,
                                          decltype(dna3::format::TransformConstraintIdTableUnit::targetWeightControlIds),
                                          &dna3::format::TransformConstraintIdTableUnit::targetWeightControlIds> {
        using Column = RefColumn<TargetWeightControlIds, ParallelTo<TargetJointIds>>;
        using Reference = ReferenceSpec<CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, targetWeightControlIds);
        static constexpr const char* name() {
            return "targetWeightControlIds";
        }
    };
    struct TargetOffsets : Field<dna3::format::TransformConstraintIdTableUnit,
                                 decltype(dna3::format::TransformConstraintIdTableUnit::targetOffsets),
                                 &dna3::format::TransformConstraintIdTableUnit::targetOffsets> {
        using Column = DataColumn<TargetOffsets, ParallelTo<TargetJointIds>>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, targetOffsets);
        static constexpr const char* name() {
            return "targetOffsets";
        }
    };
    struct Offsets : Field<dna3::format::TransformConstraintIdTableUnit,
                           decltype(dna3::format::TransformConstraintIdTableUnit::offsets),
                           &dna3::format::TransformConstraintIdTableUnit::offsets> {
        using Column = DataColumn<Offsets>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, offsets);
        static constexpr const char* name() {
            return "offsets";
        }
    };
    struct OffsetSources : Field<dna3::format::TransformConstraintIdTableUnit,
                                 decltype(dna3::format::TransformConstraintIdTableUnit::offsetSources),
                                 &dna3::format::TransformConstraintIdTableUnit::offsetSources> {
        using Column = DataColumn<OffsetSources>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, offsetSources);
        static constexpr const char* name() {
            return "offsetSources";
        }
    };
    struct InterpolationModes : Field<dna3::format::TransformConstraintIdTableUnit,
                                      decltype(dna3::format::TransformConstraintIdTableUnit::interpolationModes),
                                      &dna3::format::TransformConstraintIdTableUnit::interpolationModes> {
        using Column = DataColumn<InterpolationModes>;
        static const std::size_t kOffset = offsetof(dna3::format::TransformConstraintIdTableUnit, interpolationModes);
        static constexpr const char* name() {
            return "interpolationModes";
        }
    };
    using Fields = reflect::FieldList<SlotMapField,
                                      Names,
                                      ConstrainedJointIds,
                                      Attributes,
                                      TargetJointIds,
                                      TargetWeights,
                                      TargetWeightControlIds,
                                      TargetOffsets,
                                      Offsets,
                                      OffsetSources,
                                      InterpolationModes>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// DirectionConstraint: the direction solve over the contract's J, T_i and
// w_i.
//
//   g = blend(t_1 .. t_n; w_1 .. w_n)        t_i: the translation of T_i
//   d = normalize(g - t_J)                   t_J: the translation of J
//   U = upObjectJointIds[c]
//   u = by worldUpModes[c]:
//         Object          t_U - t_J                           t_U: the translation of U
//         ObjectRotation  worldUpVectors[c] rotated by r_U    r_U: the rotation of U
//         NoUp            none
//   A = the rotation taking aimVectors[c] onto d, its roll about d the one bringing upVectors[c] closest to u;
//       under NoUp the roll is the evaluator's; where u is zero or parallel to d, A is the one NoUp gives the entry
//   R.rotation = A * offsets[c].rotation     right-multiplied, the offset in J's local frame
//   R = J's neutral where g = t_J
//
// `attributes[c]` lists rotation attributes - Euler elements, any subset, or
// the quaternion whole (a translation or scale attribute is a validation
// finding: an aim solves a rotation). `aimVectors[c]` and `upVectors[c]` are
// unit vectors of J's local frame, not parallel. `upObjectJointIds[c]` and
// `worldUpVectors[c]` are unread outside the modes that name them, the
// translation and scale fields of `offsets[c]` in every mode.
// `offsetSources[c]` is Stored or BindPoseOffset (BindPoseTargetOffsets is
// a validation finding: an aim has no per-target offsets).
struct DirectionConstraintIdTableUnit
    : n2io::UnitDef<dna3::units::directionConstraintIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "directionConstraints";
    }

    n2io::SlotMap<dna3::objects::DirectionConstraint.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> constrainedJointIds;
    n2io::Array<n2io::Array<dna3::JointAttribute>> attributes;
    n2io::Array<n2io::Array<n2io::PersistentId>> targetJointIds;
    n2io::Array<n2io::Array<float>> targetWeights;
    n2io::Array<n2io::Array<n2io::PersistentId>> targetWeightControlIds;
    n2io::Array<tdm::fvec3> aimVectors;
    n2io::Array<tdm::fvec3> upVectors;
    n2io::Array<dna3::WorldUpMode> worldUpModes;
    n2io::Array<n2io::PersistentId> upObjectJointIds;
    n2io::Array<tdm::fvec3> worldUpVectors;
    n2io::Array<dna3::TransformOffset> offsets;
    n2io::Array<dna3::OffsetSource> offsetSources;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::DirectionConstraintIdTableUnit> {
    struct SlotMapField : Field<dna3::format::DirectionConstraintIdTableUnit,
                                decltype(dna3::format::DirectionConstraintIdTableUnit::slotMap),
                                &dna3::format::DirectionConstraintIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::DirectionConstraintIdTableUnit,
                         decltype(dna3::format::DirectionConstraintIdTableUnit::names),
                         &dna3::format::DirectionConstraintIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct ConstrainedJointIds : Field<dna3::format::DirectionConstraintIdTableUnit,
                                       decltype(dna3::format::DirectionConstraintIdTableUnit::constrainedJointIds),
                                       &dna3::format::DirectionConstraintIdTableUnit::constrainedJointIds> {
        using Column = RefColumn<ConstrainedJointIds>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, constrainedJointIds);
        static constexpr const char* name() {
            return "constrainedJointIds";
        }
    };
    struct Attributes : Field<dna3::format::DirectionConstraintIdTableUnit,
                              decltype(dna3::format::DirectionConstraintIdTableUnit::attributes),
                              &dna3::format::DirectionConstraintIdTableUnit::attributes> {
        using Column = DataColumn<Attributes, Anchor>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, attributes);
        static constexpr const char* name() {
            return "attributes";
        }
    };
    struct TargetJointIds : Field<dna3::format::DirectionConstraintIdTableUnit,
                                  decltype(dna3::format::DirectionConstraintIdTableUnit::targetJointIds),
                                  &dna3::format::DirectionConstraintIdTableUnit::targetJointIds> {
        using Column = RefColumn<TargetJointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, targetJointIds);
        static constexpr const char* name() {
            return "targetJointIds";
        }
    };
    struct TargetWeights : Field<dna3::format::DirectionConstraintIdTableUnit,
                                 decltype(dna3::format::DirectionConstraintIdTableUnit::targetWeights),
                                 &dna3::format::DirectionConstraintIdTableUnit::targetWeights> {
        using Column = DataColumn<TargetWeights, ParallelTo<TargetJointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, targetWeights);
        static constexpr const char* name() {
            return "targetWeights";
        }
    };
    struct TargetWeightControlIds : Field<dna3::format::DirectionConstraintIdTableUnit,
                                          decltype(dna3::format::DirectionConstraintIdTableUnit::targetWeightControlIds),
                                          &dna3::format::DirectionConstraintIdTableUnit::targetWeightControlIds> {
        using Column = RefColumn<TargetWeightControlIds, ParallelTo<TargetJointIds>>;
        using Reference = ReferenceSpec<CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, targetWeightControlIds);
        static constexpr const char* name() {
            return "targetWeightControlIds";
        }
    };
    struct AimVectors : Field<dna3::format::DirectionConstraintIdTableUnit,
                              decltype(dna3::format::DirectionConstraintIdTableUnit::aimVectors),
                              &dna3::format::DirectionConstraintIdTableUnit::aimVectors> {
        using Column = DataColumn<AimVectors>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, aimVectors);
        static constexpr const char* name() {
            return "aimVectors";
        }
    };
    struct UpVectors : Field<dna3::format::DirectionConstraintIdTableUnit,
                             decltype(dna3::format::DirectionConstraintIdTableUnit::upVectors),
                             &dna3::format::DirectionConstraintIdTableUnit::upVectors> {
        using Column = DataColumn<UpVectors>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, upVectors);
        static constexpr const char* name() {
            return "upVectors";
        }
    };
    struct WorldUpModes : Field<dna3::format::DirectionConstraintIdTableUnit,
                                decltype(dna3::format::DirectionConstraintIdTableUnit::worldUpModes),
                                &dna3::format::DirectionConstraintIdTableUnit::worldUpModes> {
        using Column = DataColumn<WorldUpModes>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, worldUpModes);
        static constexpr const char* name() {
            return "worldUpModes";
        }
    };
    struct UpObjectJointIds : Field<dna3::format::DirectionConstraintIdTableUnit,
                                    decltype(dna3::format::DirectionConstraintIdTableUnit::upObjectJointIds),
                                    &dna3::format::DirectionConstraintIdTableUnit::upObjectJointIds> {
        using Column = RefColumn<UpObjectJointIds>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, upObjectJointIds);
        static constexpr const char* name() {
            return "upObjectJointIds";
        }
    };
    struct WorldUpVectors : Field<dna3::format::DirectionConstraintIdTableUnit,
                                  decltype(dna3::format::DirectionConstraintIdTableUnit::worldUpVectors),
                                  &dna3::format::DirectionConstraintIdTableUnit::worldUpVectors> {
        using Column = DataColumn<WorldUpVectors>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, worldUpVectors);
        static constexpr const char* name() {
            return "worldUpVectors";
        }
    };
    struct Offsets : Field<dna3::format::DirectionConstraintIdTableUnit,
                           decltype(dna3::format::DirectionConstraintIdTableUnit::offsets),
                           &dna3::format::DirectionConstraintIdTableUnit::offsets> {
        using Column = DataColumn<Offsets>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, offsets);
        static constexpr const char* name() {
            return "offsets";
        }
    };
    struct OffsetSources : Field<dna3::format::DirectionConstraintIdTableUnit,
                                 decltype(dna3::format::DirectionConstraintIdTableUnit::offsetSources),
                                 &dna3::format::DirectionConstraintIdTableUnit::offsetSources> {
        using Column = DataColumn<OffsetSources>;
        static const std::size_t kOffset = offsetof(dna3::format::DirectionConstraintIdTableUnit, offsetSources);
        static constexpr const char* name() {
            return "offsetSources";
        }
    };
    using Fields = reflect::FieldList<SlotMapField,
                                      Names,
                                      ConstrainedJointIds,
                                      Attributes,
                                      TargetJointIds,
                                      TargetWeights,
                                      TargetWeightControlIds,
                                      AimVectors,
                                      UpVectors,
                                      WorldUpModes,
                                      UpObjectJointIds,
                                      WorldUpVectors,
                                      Offsets,
                                      OffsetSources>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// RBFControl: identity only (`objects::RBFControl`).
struct RBFControlIdTableUnit
    : n2io::UnitDef<dna3::units::rbfControlIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "rbfControls";
    }

    n2io::SlotMap<dna3::objects::RBFControl.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::RBFControlIdTableUnit> {
    struct SlotMapField : Field<dna3::format::RBFControlIdTableUnit,
                                decltype(dna3::format::RBFControlIdTableUnit::slotMap),
                                &dna3::format::RBFControlIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFControlIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::RBFControlIdTableUnit,
                         decltype(dna3::format::RBFControlIdTableUnit::names),
                         &dna3::format::RBFControlIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFControlIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// RBFPose: `scales[p]` scales the pose's output weight before blending;
// `inputControlIds[p]` are optional extra control multipliers on it (any
// driving flavour);
// `outputRBFControlIds[p]` are the RBF controls the pose drives (the kind
// the solvers write; the RDF converter bridges them to RDF's output
// expressions), weighted by `outputControlWeights[p]`.
// Its chunk's set holds every LOD a referencing solver is active at.
struct RBFPoseIdTableUnit : n2io::UnitDef<dna3::units::rbfPoseIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "rbfPoses";
    }

    n2io::SlotMap<dna3::objects::RBFPose.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<float> scales;
    n2io::Array<n2io::Array<n2io::PersistentId>> inputControlIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> outputRBFControlIds;
    n2io::Array<n2io::Array<float>> outputControlWeights;

    using DependsOn = n2io::DependencyList<n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::RBFPoseIdTableUnit> {
    struct SlotMapField : Field<dna3::format::RBFPoseIdTableUnit,
                                decltype(dna3::format::RBFPoseIdTableUnit::slotMap),
                                &dna3::format::RBFPoseIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFPoseIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::RBFPoseIdTableUnit,
                         decltype(dna3::format::RBFPoseIdTableUnit::names),
                         &dna3::format::RBFPoseIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFPoseIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Scales : Field<dna3::format::RBFPoseIdTableUnit,
                          decltype(dna3::format::RBFPoseIdTableUnit::scales),
                          &dna3::format::RBFPoseIdTableUnit::scales> {
        using Column = DataColumn<Scales>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFPoseIdTableUnit, scales);
        static constexpr const char* name() {
            return "scales";
        }
    };
    struct InputControlIds : Field<dna3::format::RBFPoseIdTableUnit,
                                   decltype(dna3::format::RBFPoseIdTableUnit::inputControlIds),
                                   &dna3::format::RBFPoseIdTableUnit::inputControlIds> {
        using Column = RefColumn<InputControlIds>;
        using Reference = ReferenceSpec<CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFPoseIdTableUnit, inputControlIds);
        static constexpr const char* name() {
            return "inputControlIds";
        }
    };
    struct OutputRBFControlIds : Field<dna3::format::RBFPoseIdTableUnit,
                                       decltype(dna3::format::RBFPoseIdTableUnit::outputRBFControlIds),
                                       &dna3::format::RBFPoseIdTableUnit::outputRBFControlIds> {
        using Column = RefColumn<OutputRBFControlIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::RBFControlIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFPoseIdTableUnit, outputRBFControlIds);
        static constexpr const char* name() {
            return "outputRBFControlIds";
        }
    };
    struct OutputControlWeights : Field<dna3::format::RBFPoseIdTableUnit,
                                        decltype(dna3::format::RBFPoseIdTableUnit::outputControlWeights),
                                        &dna3::format::RBFPoseIdTableUnit::outputControlWeights> {
        using Column = DataColumn<OutputControlWeights, ParallelTo<OutputRBFControlIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFPoseIdTableUnit, outputControlWeights);
        static constexpr const char* name() {
            return "outputControlWeights";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Scales, InputControlIds, OutputRBFControlIds, OutputControlWeights>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// RBFSolver: hyperparameters and the solver's driver rows in the
// DeltaGroup row vocabulary: row r is (jointIds[r], attributes[r]), its
// attribute's family its representation, and `deltas` is the row-major
// [rows x rbfPoseIds.length] matrix of its values or absent (the solver's
// definition alone, as an RDF file holds it), one column per pose, each
// a delta from the joint's neutral in its family's sense (a quaternion
// family's column composes onto the neutral, as a DeltaGroup's does). Rows
// are sparse (a single-component driver is
// legal) and a conversion never elides a row: a basis change relabels a
// translation, scale or quaternion row to the component its value lands on
// (these families permute 1:1) and, for a Euler rotation family, which
// re-expresses as a whole, keeps the rows and appends one after the
// authored rows for each component it newly populates. An editing pass
// erases a row with its joint and a column with its pose - attributes and
// the matrix along - and never nulls the cell.
struct RBFSolverIdTableUnit : n2io::UnitDef<dna3::units::rbfSolverIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "rbfSolvers";
    }

    n2io::SlotMap<dna3::objects::RBFSolver.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<dna3::RBFSolverType> solverTypes;
    n2io::Array<dna3::RBFDistanceMethod> distanceMethods;
    n2io::Array<dna3::RBFFunctionType> functionTypes;
    n2io::Array<dna3::RBFNormalizeMethod> normalizeMethods;
    n2io::Array<dna3::AutomaticRadiusMode> automaticRadiusModes;
    n2io::Array<dna3::TwistAxis> axes;
    // The kernel radius, a number in the descriptor's rotationMeasure
    // whatever distanceMethods says: an evaluator converts it to radians as
    // an angle and compares the distance with it (radians under Quaternion,
    // SwingAngle and TwistAngle; the rows' values as stored under
    // Euclidean); unread under automaticRadiusModes On, the mean distance
    // between pairs of targets taking its place.
    n2io::Array<float> radii;
    n2io::Array<float> weightThresholds;
    n2io::Array<n2io::Array<n2io::PersistentId>> jointIds;
    n2io::Array<n2io::Array<dna3::JointAttribute>> attributes;
    n2io::Array<n2io::Array<n2io::PersistentId>> rbfPoseIds;
    n2io::Array<n2io::Array<float>> deltas;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFPoseIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::RBFSolverIdTableUnit> {
    struct SlotMapField : Field<dna3::format::RBFSolverIdTableUnit,
                                decltype(dna3::format::RBFSolverIdTableUnit::slotMap),
                                &dna3::format::RBFSolverIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::RBFSolverIdTableUnit,
                         decltype(dna3::format::RBFSolverIdTableUnit::names),
                         &dna3::format::RBFSolverIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct SolverTypes : Field<dna3::format::RBFSolverIdTableUnit,
                               decltype(dna3::format::RBFSolverIdTableUnit::solverTypes),
                               &dna3::format::RBFSolverIdTableUnit::solverTypes> {
        using Column = DataColumn<SolverTypes>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, solverTypes);
        static constexpr const char* name() {
            return "solverTypes";
        }
    };
    struct DistanceMethods : Field<dna3::format::RBFSolverIdTableUnit,
                                   decltype(dna3::format::RBFSolverIdTableUnit::distanceMethods),
                                   &dna3::format::RBFSolverIdTableUnit::distanceMethods> {
        using Column = DataColumn<DistanceMethods>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, distanceMethods);
        static constexpr const char* name() {
            return "distanceMethods";
        }
    };
    struct FunctionTypes : Field<dna3::format::RBFSolverIdTableUnit,
                                 decltype(dna3::format::RBFSolverIdTableUnit::functionTypes),
                                 &dna3::format::RBFSolverIdTableUnit::functionTypes> {
        using Column = DataColumn<FunctionTypes>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, functionTypes);
        static constexpr const char* name() {
            return "functionTypes";
        }
    };
    struct NormalizeMethods : Field<dna3::format::RBFSolverIdTableUnit,
                                    decltype(dna3::format::RBFSolverIdTableUnit::normalizeMethods),
                                    &dna3::format::RBFSolverIdTableUnit::normalizeMethods> {
        using Column = DataColumn<NormalizeMethods>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, normalizeMethods);
        static constexpr const char* name() {
            return "normalizeMethods";
        }
    };
    struct AutomaticRadiusModes : Field<dna3::format::RBFSolverIdTableUnit,
                                        decltype(dna3::format::RBFSolverIdTableUnit::automaticRadiusModes),
                                        &dna3::format::RBFSolverIdTableUnit::automaticRadiusModes> {
        using Column = DataColumn<AutomaticRadiusModes>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, automaticRadiusModes);
        static constexpr const char* name() {
            return "automaticRadiusModes";
        }
    };
    struct Axes : Field<dna3::format::RBFSolverIdTableUnit,
                        decltype(dna3::format::RBFSolverIdTableUnit::axes),
                        &dna3::format::RBFSolverIdTableUnit::axes> {
        using Column = DataColumn<Axes>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, axes);
        static constexpr const char* name() {
            return "axes";
        }
    };
    struct Radii : Field<dna3::format::RBFSolverIdTableUnit,
                         decltype(dna3::format::RBFSolverIdTableUnit::radii),
                         &dna3::format::RBFSolverIdTableUnit::radii> {
        using Column = DataColumn<Radii>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, radii);
        static constexpr const char* name() {
            return "radii";
        }
    };
    struct WeightThresholds : Field<dna3::format::RBFSolverIdTableUnit,
                                    decltype(dna3::format::RBFSolverIdTableUnit::weightThresholds),
                                    &dna3::format::RBFSolverIdTableUnit::weightThresholds> {
        using Column = DataColumn<WeightThresholds>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, weightThresholds);
        static constexpr const char* name() {
            return "weightThresholds";
        }
    };
    struct JointIds : Field<dna3::format::RBFSolverIdTableUnit,
                            decltype(dna3::format::RBFSolverIdTableUnit::jointIds),
                            &dna3::format::RBFSolverIdTableUnit::jointIds> {
        using Column = RefColumn<JointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, jointIds);
        static constexpr const char* name() {
            return "jointIds";
        }
    };
    struct Attributes : Field<dna3::format::RBFSolverIdTableUnit,
                              decltype(dna3::format::RBFSolverIdTableUnit::attributes),
                              &dna3::format::RBFSolverIdTableUnit::attributes> {
        using Column = DataColumn<Attributes, ParallelTo<JointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, attributes);
        static constexpr const char* name() {
            return "attributes";
        }
    };
    struct RbfPoseIds : Field<dna3::format::RBFSolverIdTableUnit,
                              decltype(dna3::format::RBFSolverIdTableUnit::rbfPoseIds),
                              &dna3::format::RBFSolverIdTableUnit::rbfPoseIds> {
        using Column = RefColumn<RbfPoseIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::RBFPoseIdTableUnit>, OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, rbfPoseIds);
        static constexpr const char* name() {
            return "rbfPoseIds";
        }
    };
    struct Deltas : Field<dna3::format::RBFSolverIdTableUnit,
                          decltype(dna3::format::RBFSolverIdTableUnit::deltas),
                          &dna3::format::RBFSolverIdTableUnit::deltas> {
        using Column = DataColumn<Deltas, Matrix<JointIds, RbfPoseIds>>;
        static const std::size_t kOffset = offsetof(dna3::format::RBFSolverIdTableUnit, deltas);
        static constexpr const char* name() {
            return "deltas";
        }
    };
    using Fields = reflect::FieldList<SlotMapField,
                                      Names,
                                      SolverTypes,
                                      DistanceMethods,
                                      FunctionTypes,
                                      NormalizeMethods,
                                      AutomaticRadiusModes,
                                      Axes,
                                      Radii,
                                      WeightThresholds,
                                      JointIds,
                                      Attributes,
                                      RbfPoseIds,
                                      Deltas>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MLControl: identity only (`objects::MLControl`).
struct MLControlIdTableUnit : n2io::UnitDef<dna3::units::mlControlIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mlControls";
    }

    n2io::SlotMap<dna3::objects::MLControl.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MLControlIdTableUnit> {
    struct SlotMapField : Field<dna3::format::MLControlIdTableUnit,
                                decltype(dna3::format::MLControlIdTableUnit::slotMap),
                                &dna3::format::MLControlIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::MLControlIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::MLControlIdTableUnit,
                         decltype(dna3::format::MLControlIdTableUnit::names),
                         &dna3::format::MLControlIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::MLControlIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// ExtensionControl: identity only (`objects::ExtensionControl`). A
// schema extension that computes controls names them here, so built-in
// consumers reference them like any driving flavour and every core
// validator knows the table.
struct ExtensionControlIdTableUnit
    : n2io::UnitDef<dna3::units::extensionControlIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "extensionControls";
    }

    n2io::SlotMap<dna3::objects::ExtensionControl.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::ExtensionControlIdTableUnit> {
    struct SlotMapField : Field<dna3::format::ExtensionControlIdTableUnit,
                                decltype(dna3::format::ExtensionControlIdTableUnit::slotMap),
                                &dna3::format::ExtensionControlIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::ExtensionControlIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::ExtensionControlIdTableUnit,
                         decltype(dna3::format::ExtensionControlIdTableUnit::names),
                         &dna3::format::ExtensionControlIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::ExtensionControlIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MLNetwork: the Network operations' configuration rows.
struct MLNetworkUnit : n2io::UnitDef<dna3::units::mlNetwork, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mlNetworks";
    }

    n2io::Array<dna3::MLNetwork> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MLOperationIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MLNetworkUnit> {
    struct Entries : Field<dna3::format::MLNetworkUnit,
                           decltype(dna3::format::MLNetworkUnit::entries),
                           &dna3::format::MLNetworkUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MLNetworkUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MLGather: the Gather operations' configuration rows.
struct MLGatherUnit : n2io::UnitDef<dna3::units::mlGather, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mlGathers";
    }

    n2io::Array<dna3::MLGather> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<RBFControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<ExtensionControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLOperationIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MLGatherUnit> {
    struct Entries
        : Field<dna3::format::MLGatherUnit, decltype(dna3::format::MLGatherUnit::entries), &dna3::format::MLGatherUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MLGatherUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MLWeightedSum: the WeightedSum operations' configuration rows.
struct MLWeightedSumUnit : n2io::UnitDef<dna3::units::mlWeightedSum, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mlWeightedSums";
    }

    n2io::Array<dna3::MLWeightedSum> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MLOperationIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// MLControlScatter: the ControlScatter operations' configuration rows.
struct MLControlScatterUnit : n2io::UnitDef<dna3::units::mlControlScatter, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mlControlScatters";
    }

    n2io::Array<dna3::MLControlScatter> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MLControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLOperationIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MLWeightedSumUnit> {
    struct Entries : Field<dna3::format::MLWeightedSumUnit,
                           decltype(dna3::format::MLWeightedSumUnit::entries),
                           &dna3::format::MLWeightedSumUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MLWeightedSumUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

template<>
struct Reflect<dna3::format::MLControlScatterUnit> {
    struct Entries : Field<dna3::format::MLControlScatterUnit,
                           decltype(dna3::format::MLControlScatterUnit::entries),
                           &dna3::format::MLControlScatterUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MLControlScatterUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MLGraph (rig-global singleton): distinct ML operation graphs (DNA's
// `mlTypeIndex`, e.g. face vs body); a graph spans the LOD axis, its ops
// placed per LOD. Its operations name it through their `mlGraphIds` cell;
// their evaluation order is derived, never stored: within a unit a
// topological order over `dependencyOperationIds`, ties broken by table
// order; between units a producer ahead of its reader - the unit that
// writes a control, or holds an operation another unit's operation depends
// on, runs first.
struct MLGraphIdTableUnit : n2io::UnitDef<dna3::units::mlGraphIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "mlGraphs";
    }

    n2io::SlotMap<dna3::objects::MLGraph.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MLGraphIdTableUnit> {
    struct SlotMapField : Field<dna3::format::MLGraphIdTableUnit,
                                decltype(dna3::format::MLGraphIdTableUnit::slotMap),
                                &dna3::format::MLGraphIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::MLGraphIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::MLGraphIdTableUnit,
                         decltype(dna3::format::MLGraphIdTableUnit::names),
                         &dna3::format::MLGraphIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::MLGraphIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MLOperation: `mlGraphIds[slot]` names the graph the op belongs to
// (exactly one; null = a detached op, member of no graph).
// `types[slot]` is the op's kind; its configuration is the row keyed by the
// op in the unit that kind selects (mlNetworks for Network, mlGathers,
// mlWeightedSums, mlControlScatters, mlTransformScatters), exactly one.
// `meshRegionIds` are scope AND mask source, active wherever this op is
// (CoActive): the effective mask weight is the PRODUCT of the listed
// regions' activations (empty = 1.0; any zero
// short-circuits - a ControlScatter op writes its defaultValues, a
// TransformScatter op its families' identities, other kinds skip).
// `dependencyOperationIds` name the ops whose outputs feed this one - a
// Gather takes no input from an op, so its entries are order edges alone:
// it is evaluated behind each op it names - ops of the same graph, acyclic,
// and active wherever this op is (CoActive), so a dependency is held in a
// chunk whose set holds every LOD of this op's and a LOD load has it
// resident.
struct MLOperationIdTableUnit
    : n2io::UnitDef<dna3::units::mlOperationIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mlOperations";
    }

    n2io::SlotMap<dna3::objects::MLOperation.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> mlGraphIds;
    n2io::Array<dna3::MLOperationType> types;
    n2io::Array<n2io::Array<n2io::PersistentId>> meshRegionIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> dependencyOperationIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MLGraphIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<MLNetworkUnit, n2io::Same>,
                                           n2io::Dependency<MLGatherUnit, n2io::Same>,
                                           n2io::Dependency<MLWeightedSumUnit, n2io::Same>,
                                           n2io::Dependency<MLControlScatterUnit, n2io::Same>,
                                           n2io::Dependency<MLTransformScatterUnit, n2io::Same>,
                                           n2io::Dependency<MeshRegionIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MLOperationIdTableUnit> {
    struct SlotMapField : Field<dna3::format::MLOperationIdTableUnit,
                                decltype(dna3::format::MLOperationIdTableUnit::slotMap),
                                &dna3::format::MLOperationIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::MLOperationIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::MLOperationIdTableUnit,
                         decltype(dna3::format::MLOperationIdTableUnit::names),
                         &dna3::format::MLOperationIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::MLOperationIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct MlGraphIds : Field<dna3::format::MLOperationIdTableUnit,
                              decltype(dna3::format::MLOperationIdTableUnit::mlGraphIds),
                              &dna3::format::MLOperationIdTableUnit::mlGraphIds> {
        using Column = RefColumn<MlGraphIds>;
        using Reference = ReferenceSpec<Target<dna3::format::MLGraphIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::format::MLOperationIdTableUnit, mlGraphIds);
        static constexpr const char* name() {
            return "mlGraphIds";
        }
    };
    struct Types : Field<dna3::format::MLOperationIdTableUnit,
                         decltype(dna3::format::MLOperationIdTableUnit::types),
                         &dna3::format::MLOperationIdTableUnit::types> {
        using Column = DataColumn<Types>;
        static const std::size_t kOffset = offsetof(dna3::format::MLOperationIdTableUnit, types);
        static constexpr const char* name() {
            return "types";
        }
    };
    struct MeshRegionIds : Field<dna3::format::MLOperationIdTableUnit,
                                 decltype(dna3::format::MLOperationIdTableUnit::meshRegionIds),
                                 &dna3::format::MLOperationIdTableUnit::meshRegionIds> {
        using Column = RefColumn<MeshRegionIds>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshRegionIdTableUnit>, ErasedWithTarget, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::MLOperationIdTableUnit, meshRegionIds);
        static constexpr const char* name() {
            return "meshRegionIds";
        }
    };
    // Position k is weight k of a WeightedSum op's weights row, so an edit
    // never drops a position: a null element names no producer. A Network
    // op's named dependencies are, in list order, the spans of its first
    // layer's inputs; a null element adds no span.
    struct DependencyOperationIds : Field<dna3::format::MLOperationIdTableUnit,
                                          decltype(dna3::format::MLOperationIdTableUnit::dependencyOperationIds),
                                          &dna3::format::MLOperationIdTableUnit::dependencyOperationIds> {
        using Column = RefColumn<DependencyOperationIds>;
        using Reference = ReferenceSpec<Target<dna3::format::MLOperationIdTableUnit>, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::MLOperationIdTableUnit, dependencyOperationIds);
        static constexpr const char* name() {
            return "dependencyOperationIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, MlGraphIds, Types, MeshRegionIds, DependencyOperationIds>;
};

// Placed after the operation table's Reflect: its weights column names that
// table's DependencyOperationIds.
template<>
struct Reflect<dna3::MLWeightedSum> {
    struct MlOperationId
        : Field<dna3::MLWeightedSum, decltype(dna3::MLWeightedSum::mlOperationId), &dna3::MLWeightedSum::mlOperationId> {
        using Column = RefColumn<MlOperationId>;
        using Reference = ReferenceSpec<Target<dna3::format::MLOperationIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::MLWeightedSum, mlOperationId);
        static constexpr const char* name() {
            return "mlOperationId";
        }
    };
    struct Weights : Field<dna3::MLWeightedSum, decltype(dna3::MLWeightedSum::weights), &dna3::MLWeightedSum::weights> {
        using Column = DataColumn<Weights, Anchor>;
        using Metadata = MetadataList<CorrespondsTo<Reflect<dna3::format::MLOperationIdTableUnit>::DependencyOperationIds,
                                                    Via<Forward, MlOperationId>,
                                                    WholeField,
                                                    EntryValue>>;
        static const std::size_t kOffset = offsetof(dna3::MLWeightedSum, weights);
        static constexpr const char* name() {
            return "weights";
        }
    };
    using Fields = reflect::FieldList<MlOperationId, Weights>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// The rig's UV sets.
struct UVSetIdTableUnit : n2io::UnitDef<dna3::units::uvSetIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "uvSets";
    }

    n2io::SlotMap<dna3::objects::UVSet.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::UVSetIdTableUnit> {
    struct SlotMapField : Field<dna3::format::UVSetIdTableUnit,
                                decltype(dna3::format::UVSetIdTableUnit::slotMap),
                                &dna3::format::UVSetIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::UVSetIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::UVSetIdTableUnit,
                         decltype(dna3::format::UVSetIdTableUnit::names),
                         &dna3::format::UVSetIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::UVSetIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// The part-type lists the asset carries, one entry each. A list's identity
// is its (`names`, `versions`) pair: `versions` is opaque, compared for
// equality alone and never ordered, and an empty version is one. The core
// reads the meaning of neither. A list's types and roles are stored in the
// fragment of its entry: their tables depend on this unit, so a load
// keeping a list's words pulls the lists beside them, and a list read
// without words stored elsewhere would be read incomplete.
struct VocabularyIdTableUnit : n2io::UnitDef<dna3::units::vocabularyIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "vocabularies";
    }

    n2io::SlotMap<dna3::objects::Vocabulary.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::String> versions;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// The part types of the asset's lists: `names` is the type word, unique
// within the list `vocabularyIds` names. A type's id is identity inside one
// asset; the same type across two assets is the same word under the same
// list name and version, never the same id. The columns after
// `vocabularyIds` are the list's rules for a part of the type, each
// undeclared where unauthored - an empty list, the Invalid cell; the core
// reads none.
struct PartTypeIdTableUnit : n2io::UnitDef<dna3::units::partTypeIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "partTypes";
    }

    n2io::SlotMap<dna3::objects::PartType.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> vocabularyIds;
    // The types of the parts a part of this type may be attached under. A
    // null element is data - attached under nothing, the part may be a
    // root - so an element goes with the type it names instead of being
    // nulled; a list the removals empty reads undeclared. A type may name
    // itself, and the types may name each other in a cycle.
    n2io::Array<n2io::Array<n2io::PersistentId>> allowedParentIds;
    n2io::Array<dna3::PartTypeRequirement> requirements;
    // The sides a part of this type may declare in PartIdTableUnit.sides: a
    // list of its own, parallel to no other column.
    n2io::Array<n2io::Array<dna3::SymmetrySide>> allowedSides;

    using DependsOn = n2io::DependencyList<n2io::Dependency<VocabularyIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// The roles of the asset's lists: `names` is the role's word, unique
// within the list `vocabularyIds` names, and `types` what the role means
// to the code. No word is reserved: the meaning is the `types` cell alone.
// A role's id is identity inside one asset.
struct PartRoleIdTableUnit : n2io::UnitDef<dna3::units::partRoleIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "partRoles";
    }

    n2io::SlotMap<dna3::objects::PartRole.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> vocabularyIds;
    n2io::Array<dna3::PartRoleType> types;

    using DependsOn = n2io::DependencyList<n2io::Dependency<VocabularyIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::VocabularyIdTableUnit> {
    struct SlotMapField : Field<dna3::format::VocabularyIdTableUnit,
                                decltype(dna3::format::VocabularyIdTableUnit::slotMap),
                                &dna3::format::VocabularyIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::VocabularyIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::VocabularyIdTableUnit,
                         decltype(dna3::format::VocabularyIdTableUnit::names),
                         &dna3::format::VocabularyIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName>;
        static const std::size_t kOffset = offsetof(dna3::format::VocabularyIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Versions : Field<dna3::format::VocabularyIdTableUnit,
                            decltype(dna3::format::VocabularyIdTableUnit::versions),
                            &dna3::format::VocabularyIdTableUnit::versions> {
        using Column = DataColumn<Versions>;
        static const std::size_t kOffset = offsetof(dna3::format::VocabularyIdTableUnit, versions);
        static constexpr const char* name() {
            return "versions";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Versions>;
};

template<>
struct Reflect<dna3::format::PartTypeIdTableUnit> {
    struct SlotMapField : Field<dna3::format::PartTypeIdTableUnit,
                                decltype(dna3::format::PartTypeIdTableUnit::slotMap),
                                &dna3::format::PartTypeIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::PartTypeIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::PartTypeIdTableUnit,
                         decltype(dna3::format::PartTypeIdTableUnit::names),
                         &dna3::format::PartTypeIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName>;
        static const std::size_t kOffset = offsetof(dna3::format::PartTypeIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct VocabularyIds : Field<dna3::format::PartTypeIdTableUnit,
                                 decltype(dna3::format::PartTypeIdTableUnit::vocabularyIds),
                                 &dna3::format::PartTypeIdTableUnit::vocabularyIds> {
        using Column = RefColumn<VocabularyIds>;
        using Reference = ReferenceSpec<Target<dna3::format::VocabularyIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::format::PartTypeIdTableUnit, vocabularyIds);
        static constexpr const char* name() {
            return "vocabularyIds";
        }
    };
    struct AllowedParentIds : Field<dna3::format::PartTypeIdTableUnit,
                                    decltype(dna3::format::PartTypeIdTableUnit::allowedParentIds),
                                    &dna3::format::PartTypeIdTableUnit::allowedParentIds> {
        using Column = RefColumn<AllowedParentIds>;
        using Reference = ReferenceSpec<Target<dna3::format::PartTypeIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::PartTypeIdTableUnit, allowedParentIds);
        static constexpr const char* name() {
            return "allowedParentIds";
        }
    };
    struct Requirements : Field<dna3::format::PartTypeIdTableUnit,
                                decltype(dna3::format::PartTypeIdTableUnit::requirements),
                                &dna3::format::PartTypeIdTableUnit::requirements> {
        using Column = DataColumn<Requirements>;
        static const std::size_t kOffset = offsetof(dna3::format::PartTypeIdTableUnit, requirements);
        static constexpr const char* name() {
            return "requirements";
        }
    };
    struct AllowedSides : Field<dna3::format::PartTypeIdTableUnit,
                                decltype(dna3::format::PartTypeIdTableUnit::allowedSides),
                                &dna3::format::PartTypeIdTableUnit::allowedSides> {
        using Column = DataColumn<AllowedSides, Anchor>;
        static const std::size_t kOffset = offsetof(dna3::format::PartTypeIdTableUnit, allowedSides);
        static constexpr const char* name() {
            return "allowedSides";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, VocabularyIds, AllowedParentIds, Requirements, AllowedSides>;
};

template<>
struct Reflect<dna3::format::PartRoleIdTableUnit> {
    struct SlotMapField : Field<dna3::format::PartRoleIdTableUnit,
                                decltype(dna3::format::PartRoleIdTableUnit::slotMap),
                                &dna3::format::PartRoleIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::PartRoleIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::PartRoleIdTableUnit,
                         decltype(dna3::format::PartRoleIdTableUnit::names),
                         &dna3::format::PartRoleIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName>;
        static const std::size_t kOffset = offsetof(dna3::format::PartRoleIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct VocabularyIds : Field<dna3::format::PartRoleIdTableUnit,
                                 decltype(dna3::format::PartRoleIdTableUnit::vocabularyIds),
                                 &dna3::format::PartRoleIdTableUnit::vocabularyIds> {
        using Column = RefColumn<VocabularyIds>;
        using Reference = ReferenceSpec<Target<dna3::format::VocabularyIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::format::PartRoleIdTableUnit, vocabularyIds);
        static constexpr const char* name() {
            return "vocabularyIds";
        }
    };
    struct Types : Field<dna3::format::PartRoleIdTableUnit,
                         decltype(dna3::format::PartRoleIdTableUnit::types),
                         &dna3::format::PartRoleIdTableUnit::types> {
        using Column = DataColumn<Types>;
        static const std::size_t kOffset = offsetof(dna3::format::PartRoleIdTableUnit, types);
        static constexpr const char* name() {
            return "types";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, VocabularyIds, Types>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// The characterisation part forest: the semantic parts of a character,
// each typed by a part type (`partTypeIds`; null = untyped) and named per
// instance (`arm` / `arm_l`; names may repeat - identity is the id). A part
// has at most one parent; a null parent makes it a root, and several roots
// are legal. `mirrorIds` pairs sided parts (null = unpaired). `sides`
// declares a part's side (Left / Right / Center; NoSymmetry, and the fresh
// cell's Invalid, = unsided): a mirror pair that declares both sides reads
// Left <-> Right, and the member joints' symmetry never stands in for an
// undeclared side. `vocabularyIds` names, on a root, the list its subtree
// is typed against: null = undeclared, and null on a non-root. Either list
// may live in another fragment of the asset. Membership lives in
// PartMembersUnit, member roles in PartMemberRolesUnit.
struct PartIdTableUnit : n2io::UnitDef<dna3::units::partIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "parts";
    }

    n2io::SlotMap<dna3::objects::Part.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> partTypeIds;
    // ParentRef, unlike JointIdTableUnit.parentIds: a kept part keeps its
    // subtree (a part contains its descendants' listings). A parent may be
    // a part of another fragment of the set.
    n2io::Array<n2io::PersistentId> parentIds;
    n2io::Array<n2io::PersistentId> mirrorIds;
    n2io::Array<dna3::SymmetrySide> sides;
    n2io::Array<n2io::PersistentId> vocabularyIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<PartTypeIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<VocabularyIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// The tables a part member can be of - an object of any kind but a Part -
// as the edges of a Singleton naming members, behind `TEdges`.
template<class... TEdges>
using WithPartMemberTables = n2io::DependencyList<TEdges...,
                                                  n2io::Dependency<JointIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<MeshIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<BlendShapeChannelIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<AnimatedMapIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<ExpressionIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<PSDDefinitionIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<SplitJointIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<SplitMapIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<ShaderIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<TextureMapTypeIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<TextureMapIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<TextureMaskIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<RawControlIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<PSDControlIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<MLControlIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<RBFControlIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<GUIControlIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<GUIIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<TwistIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<SwingIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<RBFSolverIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<RBFPoseIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<MixRegionIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<MeshRegionIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<MLGraphIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<MixRegionSetIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<MLOperationIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<ExpressionPhaseIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<ExtensionControlIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<UVSetIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<CompositionIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<DeltaGroupIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<TransformConstraintIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<DirectionConstraintIdTableUnit, n2io::Plural>,
                                                  n2io::Dependency<ExternalObjectIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<VocabularyIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<PartTypeIdTableUnit, n2io::Singular>,
                                                  n2io::Dependency<PartRoleIdTableUnit, n2io::Singular>>;

// Part membership: entry `i` lists, in ORDER (a chain reads shoulder ->
// wrist), the objects of type `objectTypes[i]` (an ObjectType value) that
// belong to part `partIds[i]`. An object is listed on the finest part that
// holds it, so what a part contains is its own lists plus its descendants';
// one object may be listed on several parts, a split joint on one alone.
// Authoring writes one entry per (part, object type); readers concatenate
// the entries of a pair in stored order. A part may have no entry, and a
// Part is never a member: the forest is the parentIds column. A null member
// is a placeholder - an object the author could not resolve, or one an
// editing pass took: the slot stays, since a Positional correspondence
// pairs two listings position by position, and reclaiming it is the
// consumer's pass.
struct PartMembersUnit : n2io::UnitDef<dna3::units::partMembers, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "partMembers";
    }

    n2io::Array<n2io::PersistentId> partIds;
    n2io::Array<n2io::ObjectType> objectTypes;
    n2io::Array<n2io::Array<n2io::PersistentId>> memberIds;

    using DependsOn = WithPartMemberTables<n2io::Dependency<PartIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// Member roles: entry `i` gives `memberIds[i]`, a member part `partIds[i]`
// lists (PartMembersUnit), the role `partRoleIds[i]`, an entry of the list the
// part's root names. The member's id carries its object type. Entries are
// sparse: a member carries any number of roles and most carry none. An
// entry goes with its part, with its member and with its role. Nothing
// references an entry. The role list may live in another fragment of the
// asset.
struct PartMemberRolesUnit : n2io::UnitDef<dna3::units::partMemberRoles, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "partMemberRoles";
    }

    n2io::Array<n2io::PersistentId> partIds;
    n2io::Array<n2io::PersistentId> memberIds;
    n2io::Array<n2io::PersistentId> partRoleIds;

    using DependsOn = WithPartMemberTables<n2io::Dependency<PartIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<PartMembersUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

// A composition is one concrete character assembled from parts of other
// assets. Every cell of the four id columns is a Part id - an entry of
// some fragment's PartIdTableUnit, whose id already says which asset and
// fragment it lives in - so the composition names only parts, never
// joints or meshes, and an asset only in memberAssetIds. Two kinds of
// edge, each a group of inner lists parallel per composition:
//   attachmentChildPartIds[k]  the part being added, with its authored
//                          subtree (a ROOT part of the member asset);
//   attachmentParentPartIds[k] the part it hangs under, already in the
//                          character; null = top of the character.
//   followerPartIds[k]         the part whose joints are driven copies;
//   providerPartIds[k]         the part whose joints they copy;
//   correspondenceModes[k] how the follower's joints correspond to the
//                          provider's (dna3::CorrespondenceMode).
// Every id cell may name a part of a fragment that is not resident (the
// members need not be loaded with the composition, which is why the unit
// depends on no parts table and a filter keeping it pulls none), so a
// member asset stays byte-identical and composition-unaware. Everything
// else but the LOD correspondence is derived from the edges, never
// stored. A part appears once per composition, a child has one parent
// edge, and any number of compositions may include one part. `names` is
// presentation; nothing reads it.
//   memberAssetIds[a]      a member asset - one a cell names - listed
//                          once; the order carries no meaning
//                          (first-appearance order of the cells is the
//                          converter's authoring convention);
//   memberLods[a][k]       the LOD of asset memberAssetIds[a] the character
//                          uses at its own LOD k, for every k of the
//                          composing ASSET's declared numLODs - the one a
//                          fragment of that asset declares; an entry's
//                          length is unchecked while none does (the member
//                          assets' axes differ from the character's and
//                          from each other). The cells of memberLods[a]
//                          never decrease: a coarser LOD of the character
//                          reads no finer LOD of a member.
//                          An asset without an entry - an empty
//                          memberLods[a], or no memberAssetIds cell - uses
//                          LOD k clamped to its last LOD. The composing
//                          asset is at the character's own LOD k: an
//                          entry of its own is not read.
struct CompositionIdTableUnit
    : n2io::UnitDef<dna3::units::compositionIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton, n2io::Required> {
    static constexpr const char* unitLabel() {
        return "compositions";
    }

    n2io::SlotMap<dna3::objects::Composition.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::Array<n2io::PersistentId>> attachmentParentPartIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> attachmentChildPartIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> followerPartIds;
    n2io::Array<n2io::Array<n2io::PersistentId>> providerPartIds;
    n2io::Array<n2io::Array<dna3::CorrespondenceMode>> correspondenceModes;
    n2io::Array<n2io::Array<n2io::AssetId>> memberAssetIds;
    n2io::Array<n2io::Array<n2io::Array<std::uint32_t>>> memberLods;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::PartIdTableUnit> {
    struct SlotMapField : Field<dna3::format::PartIdTableUnit,
                                decltype(dna3::format::PartIdTableUnit::slotMap),
                                &dna3::format::PartIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::PartIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::PartIdTableUnit,
                         decltype(dna3::format::PartIdTableUnit::names),
                         &dna3::format::PartIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName>;
        static const std::size_t kOffset = offsetof(dna3::format::PartIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct PartTypeIds : Field<dna3::format::PartIdTableUnit,
                               decltype(dna3::format::PartIdTableUnit::partTypeIds),
                               &dna3::format::PartIdTableUnit::partTypeIds> {
        using Column = RefColumn<PartTypeIds>;
        using Reference = ReferenceSpec<Target<dna3::format::PartTypeIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::PartIdTableUnit, partTypeIds);
        static constexpr const char* name() {
            return "partTypeIds";
        }
    };
    struct ParentIds : Field<dna3::format::PartIdTableUnit,
                             decltype(dna3::format::PartIdTableUnit::parentIds),
                             &dna3::format::PartIdTableUnit::parentIds> {
        using Column = RefColumn<ParentIds>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, n2io::ParentRef>;
        static const std::size_t kOffset = offsetof(dna3::format::PartIdTableUnit, parentIds);
        static constexpr const char* name() {
            return "parentIds";
        }
    };
    struct MirrorIds : Field<dna3::format::PartIdTableUnit,
                             decltype(dna3::format::PartIdTableUnit::mirrorIds),
                             &dna3::format::PartIdTableUnit::mirrorIds> {
        using Column = RefColumn<MirrorIds>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, n2io::Pairing>;
        static const std::size_t kOffset = offsetof(dna3::format::PartIdTableUnit, mirrorIds);
        static constexpr const char* name() {
            return "mirrorIds";
        }
    };
    struct Sides : Field<dna3::format::PartIdTableUnit,
                         decltype(dna3::format::PartIdTableUnit::sides),
                         &dna3::format::PartIdTableUnit::sides> {
        using Column = DataColumn<Sides>;
        static const std::size_t kOffset = offsetof(dna3::format::PartIdTableUnit, sides);
        static constexpr const char* name() {
            return "sides";
        }
    };
    struct VocabularyIds : Field<dna3::format::PartIdTableUnit,
                                 decltype(dna3::format::PartIdTableUnit::vocabularyIds),
                                 &dna3::format::PartIdTableUnit::vocabularyIds> {
        using Column = RefColumn<VocabularyIds>;
        using Reference = ReferenceSpec<Target<dna3::format::VocabularyIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::PartIdTableUnit, vocabularyIds);
        static constexpr const char* name() {
            return "vocabularyIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, PartTypeIds, ParentIds, MirrorIds, Sides, VocabularyIds>;
};

template<>
struct Reflect<dna3::format::PartMembersUnit> {
    struct PartIds : Field<dna3::format::PartMembersUnit,
                           decltype(dna3::format::PartMembersUnit::partIds),
                           &dna3::format::PartMembersUnit::partIds> {
        using Column = RefColumn<PartIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::format::PartMembersUnit, partIds);
        static constexpr const char* name() {
            return "partIds";
        }
    };
    struct ObjectTypes : Field<dna3::format::PartMembersUnit,
                               decltype(dna3::format::PartMembersUnit::objectTypes),
                               &dna3::format::PartMembersUnit::objectTypes> {
        using Column = DataColumn<ObjectTypes, ParallelTo<PartIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::PartMembersUnit, objectTypes);
        static constexpr const char* name() {
            return "objectTypes";
        }
    };
    struct MemberIds : Field<dna3::format::PartMembersUnit,
                             decltype(dna3::format::PartMembersUnit::memberIds),
                             &dna3::format::PartMembersUnit::memberIds> {
        using Column = RefColumn<MemberIds, ParallelTo<PartIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::PartMembersUnit, memberIds);
        static constexpr const char* name() {
            return "memberIds";
        }
    };
    using Fields = reflect::FieldList<PartIds, ObjectTypes, MemberIds>;
};

template<>
struct Reflect<dna3::format::PartMemberRolesUnit> {
    struct PartIds : Field<dna3::format::PartMemberRolesUnit,
                           decltype(dna3::format::PartMemberRolesUnit::partIds),
                           &dna3::format::PartMemberRolesUnit::partIds> {
        using Column = RefColumn<PartIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::format::PartMemberRolesUnit, partIds);
        static constexpr const char* name() {
            return "partIds";
        }
    };
    struct MemberIds : Field<dna3::format::PartMemberRolesUnit,
                             decltype(dna3::format::PartMemberRolesUnit::memberIds),
                             &dna3::format::PartMemberRolesUnit::memberIds> {
        using Column = RefColumn<MemberIds, ParallelTo<PartIds, Required>>;
        using Reference = ReferenceSpec<ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::PartMemberRolesUnit, memberIds);
        static constexpr const char* name() {
            return "memberIds";
        }
    };
    struct PartRoleIds : Field<dna3::format::PartMemberRolesUnit,
                               decltype(dna3::format::PartMemberRolesUnit::partRoleIds),
                               &dna3::format::PartMemberRolesUnit::partRoleIds> {
        using Column = RefColumn<PartRoleIds, ParallelTo<PartIds, Required>>;
        using Reference = ReferenceSpec<Target<dna3::format::PartRoleIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::PartMemberRolesUnit, partRoleIds);
        static constexpr const char* name() {
            return "partRoleIds";
        }
    };
    using Fields = reflect::FieldList<PartIds, MemberIds, PartRoleIds>;
};

template<>
struct Reflect<dna3::format::CompositionIdTableUnit> {
    struct SlotMapField : Field<dna3::format::CompositionIdTableUnit,
                                decltype(dna3::format::CompositionIdTableUnit::slotMap),
                                &dna3::format::CompositionIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::CompositionIdTableUnit,
                         decltype(dna3::format::CompositionIdTableUnit::names),
                         &dna3::format::CompositionIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct AttachmentParentPartIds : Field<dna3::format::CompositionIdTableUnit,
                                           decltype(dna3::format::CompositionIdTableUnit::attachmentParentPartIds),
                                           &dna3::format::CompositionIdTableUnit::attachmentParentPartIds> {
        using Column = RefColumn<AttachmentParentPartIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, AllowUnresolved>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, attachmentParentPartIds);
        static constexpr const char* name() {
            return "attachmentParentPartIds";
        }
    };
    struct AttachmentChildPartIds : Field<dna3::format::CompositionIdTableUnit,
                                          decltype(dna3::format::CompositionIdTableUnit::attachmentChildPartIds),
                                          &dna3::format::CompositionIdTableUnit::attachmentChildPartIds> {
        using Column = RefColumn<AttachmentChildPartIds, ParallelTo<AttachmentParentPartIds, Required>>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, AllowUnresolved>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, attachmentChildPartIds);
        static constexpr const char* name() {
            return "attachmentChildPartIds";
        }
    };
    struct FollowerPartIds : Field<dna3::format::CompositionIdTableUnit,
                                   decltype(dna3::format::CompositionIdTableUnit::followerPartIds),
                                   &dna3::format::CompositionIdTableUnit::followerPartIds> {
        using Column = RefColumn<FollowerPartIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, AllowUnresolved>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, followerPartIds);
        static constexpr const char* name() {
            return "followerPartIds";
        }
    };
    struct ProviderPartIds : Field<dna3::format::CompositionIdTableUnit,
                                   decltype(dna3::format::CompositionIdTableUnit::providerPartIds),
                                   &dna3::format::CompositionIdTableUnit::providerPartIds> {
        using Column = RefColumn<ProviderPartIds, ParallelTo<FollowerPartIds, Required>>;
        using Reference = ReferenceSpec<Target<dna3::format::PartIdTableUnit>, AllowUnresolved>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, providerPartIds);
        static constexpr const char* name() {
            return "providerPartIds";
        }
    };
    struct CorrespondenceModes : Field<dna3::format::CompositionIdTableUnit,
                                       decltype(dna3::format::CompositionIdTableUnit::correspondenceModes),
                                       &dna3::format::CompositionIdTableUnit::correspondenceModes> {
        using Column = DataColumn<CorrespondenceModes, ParallelTo<FollowerPartIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, correspondenceModes);
        static constexpr const char* name() {
            return "correspondenceModes";
        }
    };
    struct MemberAssetIds : Field<dna3::format::CompositionIdTableUnit,
                                  decltype(dna3::format::CompositionIdTableUnit::memberAssetIds),
                                  &dna3::format::CompositionIdTableUnit::memberAssetIds> {
        using Column = DataColumn<MemberAssetIds, Anchor>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, memberAssetIds);
        static constexpr const char* name() {
            return "memberAssetIds";
        }
    };
    struct MemberLods : Field<dna3::format::CompositionIdTableUnit,
                              decltype(dna3::format::CompositionIdTableUnit::memberLods),
                              &dna3::format::CompositionIdTableUnit::memberLods> {
        using Column = DataColumn<MemberLods, ParallelTo<MemberAssetIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::CompositionIdTableUnit, memberLods);
        static constexpr const char* name() {
            return "memberLods";
        }
    };
    using Fields = reflect::FieldList<SlotMapField,
                                      Names,
                                      AttachmentParentPartIds,
                                      AttachmentChildPartIds,
                                      FollowerPartIds,
                                      ProviderPartIds,
                                      CorrespondenceModes,
                                      MemberAssetIds,
                                      MemberLods>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// The external objects: data that lives only in an external source (a USD
// material, shader network or texture prim) gets an identity here so a
// part can list it. `types` is an opaque tag naming the kind of external
// datum and `keys` the external identity (a prim path, an asset
// identifier); the core reads neither, and nothing here says whether the
// key names anything. Names may repeat: identity is the id.
struct ExternalObjectIdTableUnit
    : n2io::UnitDef<dna3::units::externalObjectIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "externalObjects";
    }

    n2io::SlotMap<dna3::objects::ExternalObject.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::String> types;
    n2io::Array<n2io::String> keys;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::ExternalObjectIdTableUnit> {
    struct SlotMapField : Field<dna3::format::ExternalObjectIdTableUnit,
                                decltype(dna3::format::ExternalObjectIdTableUnit::slotMap),
                                &dna3::format::ExternalObjectIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::ExternalObjectIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::ExternalObjectIdTableUnit,
                         decltype(dna3::format::ExternalObjectIdTableUnit::names),
                         &dna3::format::ExternalObjectIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName>;
        static const std::size_t kOffset = offsetof(dna3::format::ExternalObjectIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct Types : Field<dna3::format::ExternalObjectIdTableUnit,
                         decltype(dna3::format::ExternalObjectIdTableUnit::types),
                         &dna3::format::ExternalObjectIdTableUnit::types> {
        using Column = DataColumn<Types>;
        static const std::size_t kOffset = offsetof(dna3::format::ExternalObjectIdTableUnit, types);
        static constexpr const char* name() {
            return "types";
        }
    };
    struct Keys : Field<dna3::format::ExternalObjectIdTableUnit,
                        decltype(dna3::format::ExternalObjectIdTableUnit::keys),
                        &dna3::format::ExternalObjectIdTableUnit::keys> {
        using Column = DataColumn<Keys>;
        static const std::size_t kOffset = offsetof(dna3::format::ExternalObjectIdTableUnit, keys);
        static constexpr const char* name() {
            return "keys";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, Types, Keys>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// The rig's delta groups, identity alone: a group's rows and columns live
// in the DeltaBlock units, each LOD's exclusive rows in that unit's
// `DeltaBlock`; a group without a block drives nothing. Rig-global because
// a group spans the LOD axis; a group goes with its blocks (their
// `deltaGroupId` is an OwnerRef). `names` is presentation (a DNA joint group
// has none); nothing reads it.
struct DeltaGroupIdTableUnit : n2io::UnitDef<dna3::units::deltaGroupIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "deltaGroups";
    }

    n2io::SlotMap<dna3::objects::DeltaGroup.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::DeltaGroupIdTableUnit> {
    struct SlotMapField : Field<dna3::format::DeltaGroupIdTableUnit,
                                decltype(dna3::format::DeltaGroupIdTableUnit::slotMap),
                                &dna3::format::DeltaGroupIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::DeltaGroupIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::DeltaGroupIdTableUnit,
                         decltype(dna3::format::DeltaGroupIdTableUnit::names),
                         &dna3::format::DeltaGroupIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName>;
        static const std::size_t kOffset = offsetof(dna3::format::DeltaGroupIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MeshRegion: each region belongs to one mesh and sits in its mesh's
// chunk; a region stored in another unit than its mesh's is
// InactiveReferenceAtLOD. Ops point at their regions via
// `MLOperation.meshRegionIds` (regions own no op list).
struct MeshRegionIdTableUnit
    : n2io::UnitDef<dna3::units::meshRegionIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "meshRegions";
    }

    n2io::SlotMap<dna3::objects::MeshRegion.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::PersistentId> meshIds;
    // The split map weighting the region's vertices; null = the region is a
    // name alone. The weights are the `weights` of the `SplitMapMask` entry
    // of that split map on the region's mesh, in the region's chunk.
    n2io::Array<n2io::PersistentId> splitMapIds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<SplitMapIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MeshRegionIdTableUnit> {
    struct SlotMapField : Field<dna3::format::MeshRegionIdTableUnit,
                                decltype(dna3::format::MeshRegionIdTableUnit::slotMap),
                                &dna3::format::MeshRegionIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshRegionIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::MeshRegionIdTableUnit,
                         decltype(dna3::format::MeshRegionIdTableUnit::names),
                         &dna3::format::MeshRegionIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshRegionIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct MeshIds : Field<dna3::format::MeshRegionIdTableUnit,
                           decltype(dna3::format::MeshRegionIdTableUnit::meshIds),
                           &dna3::format::MeshRegionIdTableUnit::meshIds> {
        using Column = RefColumn<MeshIds>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshRegionIdTableUnit, meshIds);
        static constexpr const char* name() {
            return "meshIds";
        }
    };
    struct SplitMapIds : Field<dna3::format::MeshRegionIdTableUnit,
                               decltype(dna3::format::MeshRegionIdTableUnit::splitMapIds),
                               &dna3::format::MeshRegionIdTableUnit::splitMapIds> {
        using Column = RefColumn<SplitMapIds>;
        using Reference = ReferenceSpec<Target<dna3::format::SplitMapIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::format::MeshRegionIdTableUnit, splitMapIds);
        static constexpr const char* name() {
            return "splitMapIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, MeshIds, SplitMapIds>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MLTransformScatter: the TransformScatter operations' configuration rows.
struct MLTransformScatterUnit
    : n2io::UnitDef<dna3::units::mlTransformScatter, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mlTransformScatters";
    }

    n2io::Array<dna3::MLTransformScatter> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MLOperationIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MLTransformScatterUnit> {
    struct Entries : Field<dna3::format::MLTransformScatterUnit,
                           decltype(dna3::format::MLTransformScatterUnit::entries),
                           &dna3::format::MLTransformScatterUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::MLTransformScatterUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// MixRegion: per-region joint membership with weights, SplitMap refs
// and the owning set. RDF's weight invariants (per-joint and per-vertex
// sums to 1.0 across regions) are NOT schema-enforced.
struct MixRegionIdTableUnit : n2io::UnitDef<dna3::units::mixRegionIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "mixRegions";
    }

    n2io::SlotMap<dna3::objects::MixRegion.value> slotMap;
    n2io::Array<n2io::String> names;
    n2io::Array<n2io::Array<n2io::PersistentId>> jointIds;
    n2io::Array<n2io::Array<float>> jointWeights;
    n2io::Array<n2io::Array<n2io::PersistentId>> splitMapIds;
    n2io::Array<n2io::PersistentId> mixRegionSetIds;  // the owning MixRegionSet, one per region: a region goes with its set

    using DependsOn = n2io::DependencyList<n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<MixRegionSetIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<SplitMapIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MixRegionIdTableUnit> {
    struct SlotMapField : Field<dna3::format::MixRegionIdTableUnit,
                                decltype(dna3::format::MixRegionIdTableUnit::slotMap),
                                &dna3::format::MixRegionIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::MixRegionIdTableUnit,
                         decltype(dna3::format::MixRegionIdTableUnit::names),
                         &dna3::format::MixRegionIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    struct JointIds : Field<dna3::format::MixRegionIdTableUnit,
                            decltype(dna3::format::MixRegionIdTableUnit::jointIds),
                            &dna3::format::MixRegionIdTableUnit::jointIds> {
        using Column = RefColumn<JointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionIdTableUnit, jointIds);
        static constexpr const char* name() {
            return "jointIds";
        }
    };
    struct JointWeights : Field<dna3::format::MixRegionIdTableUnit,
                                decltype(dna3::format::MixRegionIdTableUnit::jointWeights),
                                &dna3::format::MixRegionIdTableUnit::jointWeights> {
        using Column = DataColumn<JointWeights, ParallelTo<JointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionIdTableUnit, jointWeights);
        static constexpr const char* name() {
            return "jointWeights";
        }
    };
    struct SplitMapIds : Field<dna3::format::MixRegionIdTableUnit,
                               decltype(dna3::format::MixRegionIdTableUnit::splitMapIds),
                               &dna3::format::MixRegionIdTableUnit::splitMapIds> {
        using Column = RefColumn<SplitMapIds>;
        using Reference = ReferenceSpec<Target<dna3::format::SplitMapIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionIdTableUnit, splitMapIds);
        static constexpr const char* name() {
            return "splitMapIds";
        }
    };
    struct MixRegionSetIds : Field<dna3::format::MixRegionIdTableUnit,
                                   decltype(dna3::format::MixRegionIdTableUnit::mixRegionSetIds),
                                   &dna3::format::MixRegionIdTableUnit::mixRegionSetIds> {
        using Column = RefColumn<MixRegionSetIds>;
        using Reference = ReferenceSpec<Target<dna3::format::MixRegionSetIdTableUnit>, OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionIdTableUnit, mixRegionSetIds);
        static constexpr const char* name() {
            return "mixRegionSetIds";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names, JointIds, JointWeights, SplitMapIds, MixRegionSetIds>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// The region-affiliation sets a fragment carries (one per source
// affiliation file); MixRegion.mixRegionSetIds resolve here. A Singleton: a set
// groups regions of every LOD.
struct MixRegionSetIdTableUnit
    : n2io::UnitDef<dna3::units::mixRegionSetIdTable, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "mixRegionSets";
    }

    n2io::SlotMap<dna3::objects::MixRegionSet.value> slotMap;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::MixRegionSetIdTableUnit> {
    struct SlotMapField : Field<dna3::format::MixRegionSetIdTableUnit,
                                decltype(dna3::format::MixRegionSetIdTableUnit::slotMap),
                                &dna3::format::MixRegionSetIdTableUnit::slotMap> {
        using Column = KeyColumn<SlotMapField>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionSetIdTableUnit, slotMap);
        static constexpr const char* name() {
            return "slotMap";
        }
    };
    struct Names : Field<dna3::format::MixRegionSetIdTableUnit,
                         decltype(dna3::format::MixRegionSetIdTableUnit::names),
                         &dna3::format::MixRegionSetIdTableUnit::names> {
        using Column = DataColumn<Names>;
        using Metadata = MetadataList<DisplayName, NamePolicy<NameUniqueness::PerObjectType>>;
        static const std::size_t kOffset = offsetof(dna3::format::MixRegionSetIdTableUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<SlotMapField, Names>;
};

}  // namespace n2io

namespace dna3 {
namespace format {

// SkinTransfer: one `SkinTransfer` entry per routed mesh.
struct SkinTransferUnit : n2io::UnitDef<dna3::units::skinTransfer, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned> {
    static constexpr const char* unitLabel() {
        return "skinTransfers";
    }

    n2io::Array<dna3::SkinTransfer> entries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<MeshIdTableUnit, n2io::Same>,
                                           n2io::Dependency<JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3

namespace n2io {

template<>
struct Reflect<dna3::format::SkinTransferUnit> {
    struct Entries : Field<dna3::format::SkinTransferUnit,
                           decltype(dna3::format::SkinTransferUnit::entries),
                           &dna3::format::SkinTransferUnit::entries> {
        static const std::size_t kOffset = offsetof(dna3::format::SkinTransferUnit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    using Fields = reflect::FieldList<Entries>;
};

}  // namespace n2io

// -- Record field descriptors ---------------------------------------------
//
// Records (structs reached through an Array member) are not parallel tables:
// their descriptors carry refs only. Owner marks the column holding the
// record's owning identity, which attributes its siblings and nested records.
namespace n2io {

template<>
struct Reflect<dna3::MeshGeometry> {
    struct MeshId : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::meshId), &dna3::MeshGeometry::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct Positions : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::positions), &dna3::MeshGeometry::positions> {
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, positions);
        static constexpr const char* name() {
            return "positions";
        }
    };
    struct Normals : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::normals), &dna3::MeshGeometry::normals> {
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, normals);
        static constexpr const char* name() {
            return "normals";
        }
    };
    struct UvSetIds : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::uvSetIds), &dna3::MeshGeometry::uvSetIds> {
        using Column = RefColumn<UvSetIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::UVSetIdTableUnit>, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, uvSetIds);
        static constexpr const char* name() {
            return "uvSetIds";
        }
    };
    struct Uvs : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::uvs), &dna3::MeshGeometry::uvs> {
        using Column = DataColumn<Uvs, ParallelTo<UvSetIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, uvs);
        static constexpr const char* name() {
            return "uvs";
        }
    };
    struct VertexLayouts
        : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::vertexLayouts), &dna3::MeshGeometry::vertexLayouts> {
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, vertexLayouts);
        static constexpr const char* name() {
            return "vertexLayouts";
        }
    };
    struct FaceOffsets : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::faceOffsets), &dna3::MeshGeometry::faceOffsets> {
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, faceOffsets);
        static constexpr const char* name() {
            return "faceOffsets";
        }
    };
    struct FaceLengths : Field<dna3::MeshGeometry, decltype(dna3::MeshGeometry::faceLengths), &dna3::MeshGeometry::faceLengths> {
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, faceLengths);
        static constexpr const char* name() {
            return "faceLengths";
        }
    };
    struct FaceVertexLayoutIndices : Field<dna3::MeshGeometry,
                                           decltype(dna3::MeshGeometry::faceVertexLayoutIndices),
                                           &dna3::MeshGeometry::faceVertexLayoutIndices> {
        static const std::size_t kOffset = offsetof(dna3::MeshGeometry, faceVertexLayoutIndices);
        static constexpr const char* name() {
            return "faceVertexLayoutIndices";
        }
    };
    using Fields = reflect::
        FieldList<MeshId, Positions, Normals, UvSetIds, Uvs, VertexLayouts, FaceOffsets, FaceLengths, FaceVertexLayoutIndices>;
};

// The vertex dimension has no PIDs by design: per-vertex columns describe
// their coupling to the correlated MeshGeometry entry's `positions` field-granularly
// (CorrespondsTo for per-vertex columns, IndicesInto for stored vertex
// indices), correlated through the entry's own meshId back-ref.
template<>
struct Reflect<dna3::MeshSkin> {
    struct MeshId : Field<dna3::MeshSkin, decltype(dna3::MeshSkin::meshId), &dna3::MeshSkin::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::MeshSkin, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct InfluenceOffsets
        : Field<dna3::MeshSkin, decltype(dna3::MeshSkin::influenceOffsets), &dna3::MeshSkin::influenceOffsets> {
        using Column = DataColumn<InfluenceOffsets, Anchor>;
        using Metadata =
            MetadataList<CorrespondsTo<Reflect<dna3::MeshGeometry>::Positions, Via<Forward, MeshId>, WholeField, WholeField>>;
        static const std::size_t kOffset = offsetof(dna3::MeshSkin, influenceOffsets);
        static constexpr const char* name() {
            return "influenceOffsets";
        }
    };
    struct InfluenceLengths
        : Field<dna3::MeshSkin, decltype(dna3::MeshSkin::influenceLengths), &dna3::MeshSkin::influenceLengths> {
        using Column = DataColumn<InfluenceLengths, ParallelTo<InfluenceOffsets, Required>>;
        using Metadata =
            MetadataList<CorrespondsTo<Reflect<dna3::MeshGeometry>::Positions, Via<Forward, MeshId>, WholeField, WholeField>>;
        static const std::size_t kOffset = offsetof(dna3::MeshSkin, influenceLengths);
        static constexpr const char* name() {
            return "influenceLengths";
        }
    };
    struct Weights : Field<dna3::MeshSkin, decltype(dna3::MeshSkin::weights), &dna3::MeshSkin::weights> {
        using Column = DataColumn<Weights, Pool>;
        static const std::size_t kOffset = offsetof(dna3::MeshSkin, weights);
        static constexpr const char* name() {
            return "weights";
        }
    };
    struct JointIds : Field<dna3::MeshSkin, decltype(dna3::MeshSkin::jointIds), &dna3::MeshSkin::jointIds> {
        using Column = RefColumn<JointIds, Pool>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::MeshSkin, jointIds);
        static constexpr const char* name() {
            return "jointIds";
        }
    };
    using Fields = reflect::FieldList<MeshId, InfluenceOffsets, InfluenceLengths, Weights, JointIds>;
};

template<>
struct Reflect<dna3::MeshSymmetry> {
    struct MeshId : Field<dna3::MeshSymmetry, decltype(dna3::MeshSymmetry::meshId), &dna3::MeshSymmetry::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::MeshSymmetry, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct VertexPairings
        : Field<dna3::MeshSymmetry, decltype(dna3::MeshSymmetry::vertexPairings), &dna3::MeshSymmetry::vertexPairings> {
        using Column = DataColumn<VertexPairings, Anchor>;
        using Metadata =
            MetadataList<CorrespondsTo<Reflect<dna3::MeshGeometry>::Positions, Via<Forward, MeshId>, WholeField, WholeField>,
                         IndicesInto<Reflect<dna3::MeshGeometry>::Positions, Via<Forward, MeshId>, WholeField, WholeField>>;
        static const std::size_t kOffset = offsetof(dna3::MeshSymmetry, vertexPairings);
        static constexpr const char* name() {
            return "vertexPairings";
        }
    };
    struct VertexSides : Field<dna3::MeshSymmetry, decltype(dna3::MeshSymmetry::vertexSides), &dna3::MeshSymmetry::vertexSides> {
        using Column = DataColumn<VertexSides, ParallelTo<VertexPairings, Required>>;
        using Metadata =
            MetadataList<CorrespondsTo<Reflect<dna3::MeshGeometry>::Positions, Via<Forward, MeshId>, WholeField, WholeField>>;
        static const std::size_t kOffset = offsetof(dna3::MeshSymmetry, vertexSides);
        static constexpr const char* name() {
            return "vertexSides";
        }
    };
    using Fields = reflect::FieldList<MeshId, VertexPairings, VertexSides>;
};

template<>
struct Reflect<dna3::BlendShapeTarget> {
    struct MeshId : Field<dna3::BlendShapeTarget, decltype(dna3::BlendShapeTarget::meshId), &dna3::BlendShapeTarget::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::BlendShapeTarget, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct BlendShapeChannelIds : Field<dna3::BlendShapeTarget,
                                        decltype(dna3::BlendShapeTarget::blendShapeChannelIds),
                                        &dna3::BlendShapeTarget::blendShapeChannelIds> {
        using Column = RefColumn<BlendShapeChannelIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::BlendShapeChannelIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::BlendShapeTarget, blendShapeChannelIds);
        static constexpr const char* name() {
            return "blendShapeChannelIds";
        }
    };
    struct TargetOffsets
        : Field<dna3::BlendShapeTarget, decltype(dna3::BlendShapeTarget::targetOffsets), &dna3::BlendShapeTarget::targetOffsets> {
        using Column = DataColumn<TargetOffsets, ParallelTo<BlendShapeChannelIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::BlendShapeTarget, targetOffsets);
        static constexpr const char* name() {
            return "targetOffsets";
        }
    };
    struct TargetLengths
        : Field<dna3::BlendShapeTarget, decltype(dna3::BlendShapeTarget::targetLengths), &dna3::BlendShapeTarget::targetLengths> {
        using Column = DataColumn<TargetLengths, ParallelTo<BlendShapeChannelIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::BlendShapeTarget, targetLengths);
        static constexpr const char* name() {
            return "targetLengths";
        }
    };
    struct VertexIndices
        : Field<dna3::BlendShapeTarget, decltype(dna3::BlendShapeTarget::vertexIndices), &dna3::BlendShapeTarget::vertexIndices> {
        using Column = DataColumn<VertexIndices, Pool>;
        using Metadata =
            MetadataList<IndicesInto<Reflect<dna3::MeshGeometry>::Positions, Via<Forward, MeshId>, WholeField, WholeField>>;
        static const std::size_t kOffset = offsetof(dna3::BlendShapeTarget, vertexIndices);
        static constexpr const char* name() {
            return "vertexIndices";
        }
    };
    struct Deltas : Field<dna3::BlendShapeTarget, decltype(dna3::BlendShapeTarget::deltas), &dna3::BlendShapeTarget::deltas> {
        using Column = DataColumn<Deltas, Pool>;
        static const std::size_t kOffset = offsetof(dna3::BlendShapeTarget, deltas);
        static constexpr const char* name() {
            return "deltas";
        }
    };
    using Fields = reflect::FieldList<MeshId, BlendShapeChannelIds, TargetOffsets, TargetLengths, VertexIndices, Deltas>;
};

template<>
struct Reflect<dna3::SkinTransfer> {
    struct MeshId : Field<dna3::SkinTransfer, decltype(dna3::SkinTransfer::meshId), &dna3::SkinTransfer::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::SkinTransfer, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct TargetMeshId
        : Field<dna3::SkinTransfer, decltype(dna3::SkinTransfer::targetMeshId), &dna3::SkinTransfer::targetMeshId> {
        using Column = RefColumn<TargetMeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::SkinTransfer, targetMeshId);
        static constexpr const char* name() {
            return "targetMeshId";
        }
    };
    struct SourceMeshId
        : Field<dna3::SkinTransfer, decltype(dna3::SkinTransfer::sourceMeshId), &dna3::SkinTransfer::sourceMeshId> {
        using Column = RefColumn<SourceMeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::SkinTransfer, sourceMeshId);
        static constexpr const char* name() {
            return "sourceMeshId";
        }
    };
    struct Mappings : Field<dna3::SkinTransfer, decltype(dna3::SkinTransfer::mappings), &dna3::SkinTransfer::mappings> {
        static const std::size_t kOffset = offsetof(dna3::SkinTransfer, mappings);
        static constexpr const char* name() {
            return "mappings";
        }
    };
    using Fields = reflect::FieldList<MeshId, TargetMeshId, SourceMeshId, Mappings>;
};

template<>
struct Reflect<dna3::SkinTransferMapping> {
    struct TargetJointId : Field<dna3::SkinTransferMapping,
                                 decltype(dna3::SkinTransferMapping::targetJointId),
                                 &dna3::SkinTransferMapping::targetJointId> {
        using Column = RefColumn<TargetJointId>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::SkinTransferMapping, targetJointId);
        static constexpr const char* name() {
            return "targetJointId";
        }
    };
    struct SourceJointIds : Field<dna3::SkinTransferMapping,
                                  decltype(dna3::SkinTransferMapping::sourceJointIds),
                                  &dna3::SkinTransferMapping::sourceJointIds> {
        using Column = RefColumn<SourceJointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::SkinTransferMapping, sourceJointIds);
        static constexpr const char* name() {
            return "sourceJointIds";
        }
    };
    using Fields = reflect::FieldList<TargetJointId, SourceJointIds>;
};

template<>
struct Reflect<dna3::SplitMapMask> {
    struct SplitMapId : Field<dna3::SplitMapMask, decltype(dna3::SplitMapMask::splitMapId), &dna3::SplitMapMask::splitMapId> {
        using Column = RefColumn<SplitMapId>;
        using Reference = ReferenceSpec<Target<dna3::format::SplitMapIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::SplitMapMask, splitMapId);
        static constexpr const char* name() {
            return "splitMapId";
        }
    };
    struct MeshId : Field<dna3::SplitMapMask, decltype(dna3::SplitMapMask::meshId), &dna3::SplitMapMask::meshId> {
        using Column = RefColumn<MeshId>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, CoActive, ErasedWithTarget>;
        static const std::size_t kOffset = offsetof(dna3::SplitMapMask, meshId);
        static constexpr const char* name() {
            return "meshId";
        }
    };
    struct Weights : Field<dna3::SplitMapMask, decltype(dna3::SplitMapMask::weights), &dna3::SplitMapMask::weights> {
        using Column = DataColumn<Weights, Anchor>;
        using Metadata =
            MetadataList<CorrespondsTo<Reflect<dna3::MeshGeometry>::Positions, Via<Forward, MeshId>, WholeField, WholeField>>;
        static const std::size_t kOffset = offsetof(dna3::SplitMapMask, weights);
        static constexpr const char* name() {
            return "weights";
        }
    };
    using Fields = reflect::FieldList<SplitMapId, MeshId, Weights>;
};

template<>
struct Reflect<dna3::ShaderInput> {
    struct TextureMapTypeId
        : Field<dna3::ShaderInput, decltype(dna3::ShaderInput::textureMapTypeId), &dna3::ShaderInput::textureMapTypeId> {
        using Column = RefColumn<TextureMapTypeId>;
        using Reference = ReferenceSpec<Target<dna3::format::TextureMapTypeIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::ShaderInput, textureMapTypeId);
        static constexpr const char* name() {
            return "textureMapTypeId";
        }
    };
    struct Name : Field<dna3::ShaderInput, decltype(dna3::ShaderInput::name), &dna3::ShaderInput::name> {
        static const std::size_t kOffset = offsetof(dna3::ShaderInput, name);
        static constexpr const char* name() {
            return "name";
        }
    };
    struct UvSetId : Field<dna3::ShaderInput, decltype(dna3::ShaderInput::uvSetId), &dna3::ShaderInput::uvSetId> {
        using Column = RefColumn<UvSetId>;
        using Reference = ReferenceSpec<Target<dna3::format::UVSetIdTableUnit>>;
        static const std::size_t kOffset = offsetof(dna3::ShaderInput, uvSetId);
        static constexpr const char* name() {
            return "uvSetId";
        }
    };
    using Fields = reflect::FieldList<Name, TextureMapTypeId, UvSetId>;
};

template<>
struct Reflect<dna3::DeltaBlock> {
    struct DeltaGroupId : Field<dna3::DeltaBlock, decltype(dna3::DeltaBlock::deltaGroupId), &dna3::DeltaBlock::deltaGroupId> {
        using Column = RefColumn<DeltaGroupId>;
        using Reference = ReferenceSpec<Target<dna3::format::DeltaGroupIdTableUnit>, n2io::OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3::DeltaBlock, deltaGroupId);
        static constexpr const char* name() {
            return "deltaGroupId";
        }
    };
    struct JointIds : Field<dna3::DeltaBlock, decltype(dna3::DeltaBlock::jointIds), &dna3::DeltaBlock::jointIds> {
        using Column = RefColumn<JointIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::JointIdTableUnit>, n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::DeltaBlock, jointIds);
        static constexpr const char* name() {
            return "jointIds";
        }
    };
    struct Attributes : Field<dna3::DeltaBlock, decltype(dna3::DeltaBlock::attributes), &dna3::DeltaBlock::attributes> {
        using Column = DataColumn<Attributes, ParallelTo<JointIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::DeltaBlock, attributes);
        static constexpr const char* name() {
            return "attributes";
        }
    };
    struct ControlIds : Field<dna3::DeltaBlock, decltype(dna3::DeltaBlock::controlIds), &dna3::DeltaBlock::controlIds> {
        using Column = RefColumn<ControlIds, Anchor>;
        using Reference = ReferenceSpec<n2io::OwnerRef, CoActive>;
        static const std::size_t kOffset = offsetof(dna3::DeltaBlock, controlIds);
        static constexpr const char* name() {
            return "controlIds";
        }
    };
    struct Deltas : Field<dna3::DeltaBlock, decltype(dna3::DeltaBlock::deltas), &dna3::DeltaBlock::deltas> {
        using Column = DataColumn<Deltas, Matrix<JointIds, ControlIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3::DeltaBlock, deltas);
        static constexpr const char* name() {
            return "deltas";
        }
    };
    using Fields = reflect::FieldList<DeltaGroupId, JointIds, Attributes, ControlIds, Deltas>;
};
}  // namespace n2io

namespace dna3 {
namespace format {

// The reference columns whose ids name objects of more than one kind - a
// control of any driving flavour (Raw, PSD, ML, RBF, Extension), a part's
// member of any object type, listed or given a role - so no Target is
// declared and ReferenceTargetMismatch never checks them; every other
// RefColumn names its Target.
using PolymorphicReferences = n2io::TypeList<n2io::Reflect<dna3::AnimatedMapMapping>::ControlId,
                                             n2io::Reflect<BlendShapeChannelIdTableUnit>::ControlIds,
                                             n2io::Reflect<ExpressionPhaseIdTableUnit>::DrivingControlIds,
                                             n2io::Reflect<RBFPoseIdTableUnit>::InputControlIds,
                                             n2io::Reflect<dna3::MLGather>::InputControlIds,
                                             n2io::Reflect<TransformConstraintIdTableUnit>::TargetWeightControlIds,
                                             n2io::Reflect<DirectionConstraintIdTableUnit>::TargetWeightControlIds,
                                             n2io::Reflect<PartMembersUnit>::MemberIds,
                                             n2io::Reflect<PartMemberRolesUnit>::MemberIds,
                                             n2io::Reflect<PSDControlIdTableUnit>::InputControlIds,
                                             n2io::Reflect<dna3::DeltaBlock>::ControlIds>;

}  // namespace format
}  // namespace dna3
