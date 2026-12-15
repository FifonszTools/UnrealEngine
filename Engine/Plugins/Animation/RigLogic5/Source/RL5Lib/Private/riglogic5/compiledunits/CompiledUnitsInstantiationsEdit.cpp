// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledUnitsInstantiations.h"

namespace n2io {

template OperationResult
resize<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, const LengthType*, LengthType, Propagation);
template OperationResult insert<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, LengthType, Propagation);
template OperationResult remove<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, LengthType, Propagation);
template OperationResult
move<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, AbsOffType, LengthType, LengthType, Propagation);
template OperationResult
copy<rl5::impl::CompiledUnitsDelta>(ResidentImage*, AbsOffType, LengthType, AbsOffType, LengthType, LengthType, Propagation);

}  // namespace n2io
