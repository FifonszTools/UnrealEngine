// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include "n2io/Compact.h"
#include "n2io/Remap.h"

#include <pma/PolyAllocator.h>

namespace n2io {

template DNA3API_TEMPLATE_FUNCTION_DEFN CompactResult
compact<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*, const pma::PolyAllocator<char>&);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool hasNonZeroPadding<dna3::format::DNASchema>(const ResidentImage*);
template DNA3API_TEMPLATE_FUNCTION_DEFN RemapResult
remap<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*,
                                                         DatabaseId,
                                                         AssetId,
                                                         FragmentId,
                                                         DatabaseId,
                                                         AssetId,
                                                         FragmentId,
                                                         const pma::PolyAllocator<char>&);
template DNA3API_TEMPLATE_FUNCTION_DEFN RemapResult
remap<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*,
                                                         DatabaseId,
                                                         AssetId,
                                                         FragmentId,
                                                         const pma::PolyAllocator<char>&);

namespace impl {

template DNA3API_TEMPLATE_FUNCTION_DEFN CleanResult
clean<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*, const pma::PolyAllocator<char>&);
template DNA3API_TEMPLATE_FUNCTION_DEFN CleanResult
clean<dna3::format::DNASchema, dna3::format::ImageAllocator>(ResidentImage*, const dna3::format::ImageAllocator&);

}  // namespace impl

}  // namespace n2io
