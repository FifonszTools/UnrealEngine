// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include "n2io/Validation.h"

#include <cstddef>

namespace n2io {
namespace validation {

template DNA3API_TEMPLATE_FUNCTION_DEFN bool isValidHeader<dna3::format::DNASchema>(const char*, std::size_t);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool isValidUnitLayout<dna3::format::DNASchema>(const Image*);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool isValidUnitLayout<dna3::format::DNASchema>(const Image*, EntryScope);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool isValidPadding<dna3::format::DNASchema>(const Image*);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool isValidPadding<dna3::format::DNASchema>(const Image*, EntryScope);

}  // namespace validation
}  // namespace n2io
