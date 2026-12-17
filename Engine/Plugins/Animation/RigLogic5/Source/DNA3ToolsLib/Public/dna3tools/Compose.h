// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// dna3tools composition API: the library form of the `dna3-compose` tool -
// finds a composition by its presentation name across a database, validates
// it and resolves its joint bindings over the loaded members.

#include <dna3tools/Defs.h>
#include <dna3tools/ValidationVerdict.h>

#include <dna3algo/Characterization.h>
#include <dna3algo/Validation.h>

#include <dna3/DNA.h>

#include <arrayview/ArrayView.h>
#include <pma/MemoryResource.h>

#include <n2io/PersistentId.h>

namespace dna3tools {

// The composition whose `names` cell reads `name` byte for byte, over every
// loaded fragment of `database`; null when none or more than one does.
DNA3TOOLS_API n2io::PersistentId findComposition(const dna3::DNA& database, av::ConstArrayView<char> name);

// The composition `asset:fragment/ordinal` names, three decimal fields under
// the database's identity; null for any other spelling, a field past its id
// width (asset and fragment 24 bits, the ordinal n2io::kMaxOrdinal) or an empty database.
DNA3TOOLS_API n2io::PersistentId parseCompositionId(const dna3::DNA& database, av::ConstArrayView<char> text);

// The verdict on one composition: the composition it is on, the verdict of
// the validation every consumer of a stored fragment's meaning runs first,
// then the loaded set's completeness and the resolver's verdict. True when
// the validation passed, the set is Complete and the resolver answered Ok: a
// Cancelled or an Incomplete answer reads false, as a refusal does.
struct ComposeReport : ValidationVerdict {
    n2io::PersistentId composition;
    dna3algo::Result bindings;
    dna3algo::Completeness completeness;

    ComposeReport() :
        composition{},
        bindings{dna3algo::Status::Ok, 0u},
        completeness{dna3algo::Completeness::Complete} {
    }

    explicit operator bool() const {
        return validated() && completeness == dna3algo::Completeness::Complete && bindings.status == dna3algo::Status::Ok;
    }
};

// dna3algo::validate over the database under a scope over the compositions
// unit that admits, of its objects, `composition` alone - no other
// composition's finding is reported - with the writers type off, every
// Whole-extent finding dropped but StructuralInvalid, DuplicatePartition
// and the DescriptorMismatch naming `composition`, its members'
// conventions; the kept findings go to `sink`, which may be null, and the
// report counts what the walk delivered before `sink` stopped it and
// whether the walk reached a verdict. Then, only where the report is
// validated(), dna3algo::compositionComplete and dna3algo::bindingsOf, the
// bindings delivered to `enumerator` (null: to no one) - one that stops
// the delivery leaves `bindings` Cancelled. Where the validation refuses
// neither query runs: `bindings` reads ValidationFailed, nothing
// delivered, and `completeness` is as constructed.
DNA3TOOLS_API ComposeReport verifyComposition(const dna3::DNA& database,
                                              n2io::PersistentId composition,
                                              dna3algo::IssueSink* sink = nullptr,
                                              dna3algo::BindingEnumerator* enumerator = nullptr,
                                              pma::MemoryResource* memRes = nullptr);

}  // namespace dna3tools
