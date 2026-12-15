// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Measures.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/Conversions.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/MeasureColumns.h"

#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/views/Descriptor.h>
#include <dna3/views/Joints.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/SplitJoints.h>

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>

#include <tdm/Vec.h>

#include <cmath>
#include <cstdint>

namespace dna3algo {

namespace impl {

void scaleFloats(n2io::Buffer<float> values, float factor) {
    const auto length = values.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        values[i] *= factor;
    }
}

void scaleRecords(n2io::Buffer<tdm::fvec3> records, float factor) {
    const auto length = records.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        records[i] = records[i] * factor;
    }
}

void scaleRadii(const dna3::RBFSolvers<dna3::ReadOnly>& solvers, DistanceSpace space, n2io::Buffer<float> radii, float factor) {
    const auto length = radii.length();
    for (n2io::LengthType s = 0; s < length; ++s) {
        const RadiusRule rule = radiusRuleOf(solvers, s, space);
        if (rule.refused || rule.halfPowers == 0u) {
            continue;
        }
        float radius = radii[s];
        for (std::uint32_t whole = rule.halfPowers / 2u; whole != 0u; --whole) {
            radius *= factor;
        }
        if (rule.halfPowers % 2u != 0u) {
            radius *= std::sqrt(factor);
        }
        radii[s] = radius;
    }
}

void scaleOffsetTranslations(n2io::Buffer<dna3::TransformOffset> offsets, float factor) {
    const auto length = offsets.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        dna3::TransformOffset offset = offsets[i];
        offset.translation = offset.translation * factor;
        offsets[i] = offset;
    }
}

}  // namespace impl

namespace {

// The Euler components of a Euler record - the slots whose tag resolves
// to the Euler family - rescale; a quaternion record keeps every slot
// whatever its other tags resolve to (a stray Euler tag there is the
// validator's finding, not an angle).
tdm::fvec4 scaleEuler(tdm::fvec4 value, const dna3::JointAttribute4& tags, float factor) {
    if (impl::storesQuaternion(tags)) {
        return value;
    }
    for (std::uint32_t k = 0; k < 4u; ++k) {
        if (impl::familyHolds(impl::kEulerFamily, impl::slotTag(tags.values[k], dna3::JointAttribute::EulerX, k))) {
            value.values[k] *= factor;
        }
    }
    return value;
}

// Whether every transform scatter op writing a row of `family` (the
// translation or the Euler one) names its measure of it.
bool scatterMeasuresAuthored(const dna3::Fragment& fragment, std::uint32_t family, const pma::PolyAllocator<char>& alloc) {
    const auto unnamed = [family](const n2io::Proxy<const dna3::MLTransformScatter>& scatter) {
        return family == impl::kTranslationFamily ? !impl::translationMeasureKnown(scatter.translationMeasure())
                                                  : !impl::rotationMeasureKnown(scatter.rotationMeasure());
    };
    return !impl::anyScatterRowOf(fragment, impl::chunkIds(fragment, alloc), family, unnamed);
}

// A rotation record column beside its tags: the Euler records rescaled,
// fetched mutable through `acquire` only when the column holds one.
template<typename TAcquire>
void scaleEulerColumn(n2io::Buffer<const tdm::fvec4> rows,
                      n2io::Buffer<const dna3::JointAttribute4> tags,
                      float factor,
                      TAcquire acquire) {
    const auto length = rows.length();
    bool anyEuler = false;
    for (n2io::LengthType i = 0; i < length && !anyEuler; ++i) {
        anyEuler = !impl::storesQuaternion(tags, i);
    }
    if (anyEuler) {
        auto mutableRows = acquire();
        for (n2io::LengthType i = 0; i < length; ++i) {
            mutableRows[i] = scaleEuler(mutableRows[i], impl::tagsAt(tags, i), factor);
        }
    }
}

// Every column in rotationMeasure: per resident chunk the Euler joint neutral
// rotations, every kernel radius and the Euler rows of the sparse delta
// matrices; once per rig the Euler split
// joint rotations. Quaternion components are dimensionless and never
// rescaled, so a table of quaternion records alone is never fetched
// mutable. The table's own tag column decides a neutral: a joint's neutral
// and its tag are one row of the fragment that assigns it (delta rows may
// name joints assigned elsewhere, hence their own family).
void rescaleRotationColumns(dna3::Fragment& fragment, float factor, const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& cfrag = fragment;
    const auto residentIds = impl::chunkIds(cfrag, alloc);
    impl::ScaleColumns scale{factor};
    for (const auto unitId : residentIds) {
        scaleEulerColumn(cfrag.joints(unitId).neutralRotations(),
                         cfrag.joints(unitId).neutralRotationAttributes(),
                         factor,
                         [&fragment, unitId] { return fragment.joints(unitId).neutralRotations(); });
        N2IO_UNUSED(impl::visitRadii(fragment, unitId, impl::DistanceSpace::Angle, scale));
        N2IO_UNUSED(impl::forEachFamilyRows(fragment, unitId, impl::kEulerFamily, scale));
    }

    scaleEulerColumn(cfrag.splitJoints().rotations(), cfrag.splitJoints().rotationAttributes(), factor, [&fragment] {
        return fragment.splitJoints().rotations();
    });
}

bool solverRadiiRescalable(const dna3::Fragment& fragment, impl::DistanceSpace space, const pma::PolyAllocator<char>& alloc) {
    const auto residentIds = impl::chunkIds(fragment, alloc);
    for (const auto unitId : residentIds) {
        const auto solvers = fragment.rbfSolvers(unitId);
        const auto numSolvers = solvers.ids().length();
        for (n2io::LengthType s = 0; s < numSolvers; ++s) {
            if (impl::radiusRuleOf(solvers, s, space).refused) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace

namespace impl {

bool rowTablesRescalable(const dna3::Fragment& fragment, DistanceSpace space, const pma::PolyAllocator<char>& alloc) {
    return deltaBlockShapesValid(fragment, alloc) && driverRowShapesValid(fragment, alloc) &&
           solverRadiiRescalable(fragment, space, alloc);
}

MeasureChange preflightTranslationMeasure(const dna3::Fragment& fragment,
                                          dna3::TranslationMeasure target,
                                          const pma::PolyAllocator<char>& alloc) {
    // Unknown units are refused BEFORE the equality shortcut - never a no-op,
    // never a fallback scale, never published.
    float targetToCM = 0.0f;
    if (!translationScale(target, targetToCM)) {
        return MeasureChange{Result{Status::InvalidTarget, 0u}, 1.0f};
    }
    const auto source = fragment.descriptor().translationMeasure();
    float sourceToCM = 0.0f;
    if (!translationScale(source, sourceToCM)) {
        return MeasureChange{Result{Status::InvalidSource, 0u}, 1.0f};
    }
    if (source == target) {
        return MeasureChange{Result{}, 1.0f};
    }
    if (!scatterMeasuresAuthored(fragment, kTranslationFamily, alloc)) {
        return MeasureChange{Result{Status::InvalidSource, 0u}, 1.0f};
    }
    if (!rowTablesRescalable(fragment, DistanceSpace::Length, alloc)) {
        return MeasureChange{Result{Status::InvalidDeltaRow, 0u}, 1.0f};
    }
    return MeasureChange{Result{Status::Ok, 1u}, sourceToCM / targetToCM};
}

MeasureChange preflightRotationMeasure(const dna3::Fragment& fragment,
                                       dna3::RotationMeasure target,
                                       const pma::PolyAllocator<char>& alloc) {
    float targetToDegrees = 0.0f;
    if (!rotationScale(target, targetToDegrees)) {
        return MeasureChange{Result{Status::InvalidTarget, 0u}, 1.0f};
    }
    const auto source = fragment.descriptor().rotationMeasure();
    float sourceToDegrees = 0.0f;
    if (!rotationScale(source, sourceToDegrees)) {
        return MeasureChange{Result{Status::InvalidSource, 0u}, 1.0f};
    }
    if (source == target) {
        return MeasureChange{Result{}, 1.0f};
    }
    if (!scatterMeasuresAuthored(fragment, kEulerFamily, alloc)) {
        return MeasureChange{Result{Status::InvalidSource, 0u}, 1.0f};
    }
    if (!rowTablesRescalable(fragment, DistanceSpace::Angle, alloc)) {
        return MeasureChange{Result{Status::InvalidDeltaRow, 0u}, 1.0f};
    }
    return MeasureChange{Result{Status::Ok, 1u}, sourceToDegrees / targetToDegrees};
}

}  // namespace impl

namespace {

// One fragment's conversion; refusals leave the fragment untouched.
Result convertTranslationMeasure(dna3::Fragment& fragment,
                                 dna3::TranslationMeasure target,
                                 const pma::PolyAllocator<char>& alloc) {
    const impl::MeasureChange change = impl::preflightTranslationMeasure(fragment, target, alloc);
    if (change.verdict.status == Status::Ok && change.verdict.data != 0u) {
        impl::ScaleColumns scale{change.factor};
        N2IO_UNUSED(impl::forEachLengthColumn(fragment, impl::chunkIds(fragment, alloc), scale));
        fragment.descriptor().setTranslationMeasure(target);
    }
    return change.verdict;
}

Result convertRotationMeasure(dna3::Fragment& fragment, dna3::RotationMeasure target, const pma::PolyAllocator<char>& alloc) {
    const impl::MeasureChange change = impl::preflightRotationMeasure(fragment, target, alloc);
    if (change.verdict.status == Status::Ok && change.verdict.data != 0u) {
        rescaleRotationColumns(fragment, change.factor, alloc);
        fragment.descriptor().setRotationMeasure(target);
    }
    return change.verdict;
}

}  // namespace

Result convertTranslationMeasure(dna3::Fragment* fragment, dna3::TranslationMeasure target, dna3::MemoryResource* memRes) {
    if (fragment == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (!impl::isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0u};
    }
    const pma::PolyAllocator<char> alloc{memRes};
    return convertTranslationMeasure(*fragment, target, alloc);
}

Result convertTranslationMeasure(dna3::DNA* dna, dna3::TranslationMeasure target, dna3::MemoryResource* memRes) {
    return impl::convertAcrossSet(
        dna,
        memRes,
        [target](const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
            return impl::preflightTranslationMeasure(fragment, target, alloc).verdict;
        },
        [target](dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
            return convertTranslationMeasure(fragment, target, alloc);
        });
}

Result convertRotationMeasure(dna3::Fragment* fragment, dna3::RotationMeasure target, dna3::MemoryResource* memRes) {
    if (fragment == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (!impl::isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0u};
    }
    const pma::PolyAllocator<char> alloc{memRes};
    return convertRotationMeasure(*fragment, target, alloc);
}

Result convertRotationMeasure(dna3::DNA* dna, dna3::RotationMeasure target, dna3::MemoryResource* memRes) {
    return impl::convertAcrossSet(
        dna,
        memRes,
        [target](const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
            return impl::preflightRotationMeasure(fragment, target, alloc).verdict;
        },
        [target](dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
            return convertRotationMeasure(fragment, target, alloc);
        });
}

}  // namespace dna3algo
