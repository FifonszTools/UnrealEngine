// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledAnimatedMapsUnit.h"
#include "riglogic5/compiledunits/CompiledBlendShapeChannelsUnit.h"
#include "riglogic5/compiledunits/CompiledConstraintsUnit.h"
#include "riglogic5/compiledunits/CompiledGUIToRawSingletonUnit.h"
#include "riglogic5/compiledunits/CompiledGUIToRawUnit.h"
#include "riglogic5/compiledunits/CompiledJointsSingletonUnit.h"
#include "riglogic5/compiledunits/CompiledJointsUnit.h"
#include "riglogic5/compiledunits/CompiledMLUnit.h"
#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/compiledunits/CompiledPSDUnit.h"
#include "riglogic5/compiledunits/CompiledRBFUnit.h"
#include "riglogic5/compiledunits/CompiledTwistSwingUnit.h"

#include <dna3/Schema.h>
#include <dna3/SchemaTypeList.h>

#include <n2io/Schema.h>

namespace rl5 {

namespace format {

// A module's compiled unit, and its Singleton unit where it states one, is one line here.
struct CompiledUnitsSchema : n2io::ExtendedSchema<dna3::format::DNASchema,
                                                  CompiledMetadataUnit,
                                                  CompiledPSDUnit,
                                                  CompiledAnimatedMapsUnit,
                                                  CompiledBlendShapeChannelsUnit,
                                                  CompiledGUIToRawUnit,
                                                  CompiledJointsUnit,
                                                  CompiledTwistUnit,
                                                  CompiledSwingUnit,
                                                  CompiledConstraintsUnit,
                                                  CompiledMLUnit,
                                                  CompiledRBFUnit,
                                                  CompiledJointsSingletonUnit,
                                                  CompiledGUIToRawSingletonUnit> {};

}  // namespace format

}  // namespace rl5
