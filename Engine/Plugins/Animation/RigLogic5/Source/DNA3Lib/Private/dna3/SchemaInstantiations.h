// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Extern declarations of the n2io Image templates bound to DNASchema,
// defined in SchemaInstantiationsImages.cpp.
//
// Not in the shipped SchemaTypeList.h: everything there is exported and
// linkable, these are not - their header-only bases (Image / ImageImpl)
// cannot be dll-interface, and DNA3API on the instantiation raises C4275
// in every consumer seeing the dllimport declaration. They stay
// declarations so library TUs link the members emitted once instead of
// emitting their own; an out-of-library TU naming one instantiates it
// locally, which is safe (no mutable static data).

#include "dna3/SchemaTypeList.h"

#include "n2io/ReadOnlyImage.h"
#include "n2io/ReadWriteImage.h"
#include "n2io/StreamingImage.h"

namespace n2io {

extern template class ReadWriteImage<dna3::format::DNASchema, dna3::format::ImageAllocator>;
extern template class ReadOnlyImage<dna3::format::DNASchema>;
extern template class StreamingImage<dna3::format::DNASchema, dna3::format::ImageAllocator>;

}  // namespace n2io
