// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledUnitsInstantiations.h"

namespace n2io {
namespace validation {

template bool isValidUnitLayout<rl5::impl::CompiledUnitsDelta>(const Image*, EntryScope);
template bool isValidPadding<rl5::impl::CompiledUnitsDelta>(const Image*, EntryScope);

}  // namespace validation
}  // namespace n2io
