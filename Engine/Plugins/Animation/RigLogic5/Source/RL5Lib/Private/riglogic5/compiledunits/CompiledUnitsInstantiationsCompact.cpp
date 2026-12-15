// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledUnitsInstantiations.h"

namespace n2io {

template CompactResult compact<rl5::impl::CompiledUnitsDelta, pma::PolyAllocator<char>>(ResidentImage*,
                                                                                        const pma::PolyAllocator<char>&);
template RemapResult remap<rl5::impl::CompiledUnitsDelta, pma::PolyAllocator<char>>(ResidentImage*,
                                                                                    DatabaseId,
                                                                                    AssetId,
                                                                                    FragmentId,
                                                                                    DatabaseId,
                                                                                    AssetId,
                                                                                    FragmentId,
                                                                                    const pma::PolyAllocator<char>&);

}  // namespace n2io
