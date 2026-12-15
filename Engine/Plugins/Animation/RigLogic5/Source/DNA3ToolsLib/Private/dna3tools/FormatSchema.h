// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "dna3tools/FormatLODSetUnit.h"
#include "dna3tools/FormatNameUnit.h"
#include "dna3tools/FormatOrderUnit.h"
#include "dna3tools/FormatSourceUnit.h"
#include "dna3tools/RDFMeshUnit.h"

#include <dna3tools/Format.h>

#include <dna3/Access.h>
#include <dna3/SchemaTypeList.h>

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>

#include <cstddef>

namespace dna3tools {

struct FormatSchema : n2io::ExtendedSchema<dna3::format::DNASchema,
                                           format::FormatSourceUnit,
                                           format::FormatOrderUnit,
                                           format::FormatNameUnit,
                                           format::FormatLODSetUnit,
                                           format::RDFMeshUnit> {};
using FormatDeltaSchema = n2io::DeltaSchema<FormatSchema, dna3::format::DNASchema>;
// The extension's units alone, spelled under the base's signature and
// version: what an operation names when it reaches only the units the base
// does not declare (the byte-order swap's undeclared-unit hand-off, which
// reads neither). The delta would not do: it derives from the full schema
// and instantiates every base unit's descriptor with it.
struct FormatUnitsSchema : n2io::ImageSchema<n2io::sid4("DNA "),
                                             n2io::rev(3, 0),
                                             format::FormatSourceUnit,
                                             format::FormatOrderUnit,
                                             format::FormatNameUnit,
                                             format::FormatLODSetUnit,
                                             format::RDFMeshUnit> {};

// A column of TUnit, the conversion's Singleton unit of the image. The
// read-write handle is unbound over a backing that is not Mutable and
// where no attached extension could create the unit: the engine's mutation
// guard, not a refusal, answers an edit through it.
template<class TUnit, class TElement, std::size_t kOffset>
n2io::Buffer<TElement> columnOf(n2io::ResidentImage* image) {
    if (image == nullptr || (image->traitsCached() & n2io::traits::Mutable) == 0u) {
        return {};
    }
    return n2io::bufferOf<TElement, n2io::MemberOf<TUnit, kOffset>>(image, n2io::UnitId{0u}, image->traitsCached());
}

template<class TUnit, class TElement, std::size_t kOffset>
n2io::Buffer<dna3::AccessAs<TElement, dna3::ReadOnly>> columnOf(const n2io::ResidentImage* image) {
    if (image == nullptr) {
        return {};
    }
    return n2io::bufferOf<TElement, n2io::MemberOf<TUnit, kOffset>>(image, n2io::UnitId{0u});
}

}  // namespace dna3tools
