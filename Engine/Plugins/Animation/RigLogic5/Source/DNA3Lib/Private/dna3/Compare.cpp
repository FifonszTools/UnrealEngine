// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Compare.h"
#include "dna3/CompareImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

namespace dna3 {

DiffVisitor::~DiffVisitor() = default;

Result compare(const DNA& a, const DNA& b, DiffVisitor* sink, const DiffConfig* cfg) {
    return ext::compare<format::DNASchema>(a, b, sink, cfg);
}

Result compare(const Fragment& a, const Fragment& b, DiffVisitor* sink, const DiffConfig* cfg) {
    return ext::compare<format::DNASchema>(a, b, sink, cfg);
}

Result compare(const Fragment& a,
               const Fragment& b,
               n2io::UnitType type,
               n2io::UnitId id,
               DiffVisitor* sink,
               const DiffConfig* cfg) {
    return ext::compare<format::DNASchema>(a, b, type, id, sink, cfg);
}

}  // namespace dna3
