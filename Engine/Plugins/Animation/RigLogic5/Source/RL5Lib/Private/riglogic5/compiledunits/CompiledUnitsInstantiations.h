// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataReader.h"

#include <n2io/Compact.h>
#include <n2io/Convert.h>
#include <n2io/Insert.h>
#include <n2io/Remap.h>
#include <n2io/Resize.h>
#include <n2io/Schema.h>
#include <n2io/Validation.h>

#include <pma/PolyAllocator.h>

// The n2io engines the extension's dispatch drives, defined by verb in CompiledUnitsInstantiations*.cpp so no object
// file carries them all: one object holding the whole extension exceeds the COFF section limit of an MSVC Debug build
// (C1128).
namespace n2io {

extern template UnitInsertStatus insert<rl5::impl::CompiledUnitsDelta>(ResidentImage*, const UnitKey*, LengthType);
extern template OperationResult allocate<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, SizeType);
extern template OperationResult deallocate<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType);
extern template ConvertResult convert<rl5::impl::CompiledUnitsDelta>(ResidentImage*, VersionType);
extern template OperationResult
resize<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, const LengthType*, LengthType, Propagation);
extern template OperationResult
insert<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, LengthType, Propagation);
extern template OperationResult
remove<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, LengthType, Propagation);
extern template OperationResult
move<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, AbsOffType, LengthType, LengthType, Propagation);
extern template OperationResult
copy<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, AbsOffType, LengthType, LengthType, Propagation);
extern template CompactResult compact<rl5::impl::CompiledUnitsDelta, pma::PolyAllocator<char>>(ResidentImage*,
                                                                                               const pma::PolyAllocator<char>&);
extern template RemapResult remap<rl5::impl::CompiledUnitsDelta, pma::PolyAllocator<char>>(ResidentImage*,
                                                                                           DatabaseId,
                                                                                           AssetId,
                                                                                           FragmentId,
                                                                                           DatabaseId,
                                                                                           AssetId,
                                                                                           FragmentId,
                                                                                           const pma::PolyAllocator<char>&);

namespace validation {

extern template bool isValidUnitLayout<rl5::impl::CompiledUnitsDelta>(const Image*, EntryScope);
extern template bool isValidPadding<rl5::impl::CompiledUnitsDelta>(const Image*, EntryScope);

}  // namespace validation

}  // namespace n2io
