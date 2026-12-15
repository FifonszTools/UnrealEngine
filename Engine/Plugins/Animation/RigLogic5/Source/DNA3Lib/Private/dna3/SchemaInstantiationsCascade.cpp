// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include "n2io/Convert.h"
#include "n2io/Insert.h"
#include "n2io/Resize.h"

namespace n2io {

template DNA3API_TEMPLATE_FUNCTION_DEFN LengthType sortUnitKeys<dna3::format::DNASchema>(UnitKey*, LengthType);
template DNA3API_TEMPLATE_FUNCTION_DEFN UnitInsertStatus insert<dna3::format::DNASchema>(ResidentImage*,
                                                                                         const UnitKey*,
                                                                                         LengthType);
template DNA3API_TEMPLATE_FUNCTION_DEFN UnitInsertStatus insert<dna3::format::DNASchema>(ResidentImage*,
                                                                                         UnitType,
                                                                                         UnitId,
                                                                                         VersionType);
template DNA3API_TEMPLATE_FUNCTION_DEFN OperationResult allocate<dna3::format::DNASchema>(ResidentImage*, AbsOffType, SizeType);
template DNA3API_TEMPLATE_FUNCTION_DEFN OperationResult deallocate<dna3::format::DNASchema>(ResidentImage*, AbsOffType);
template DNA3API_TEMPLATE_FUNCTION_DEFN ConvertResult convert<dna3::format::DNASchema>(ResidentImage*, VersionType);

}  // namespace n2io
