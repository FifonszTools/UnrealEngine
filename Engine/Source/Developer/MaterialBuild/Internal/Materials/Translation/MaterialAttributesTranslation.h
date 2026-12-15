// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "CoreMinimal.h"
#include "Materials/Translation/BroadcastPrimitive.h"
#include "MIR/MIRCommon.h"

class FMaterialEmitter;

#define UE_API MATERIALBUILD_API

// The MaterialAttributes expressions that build in MaterialBuild share these with the ones that still build in Engine, the
// Get and Set Material Attributes expressions.

// When the builder breaks an expression loop (see FMaterialModuleParams::bBreakLoopsPerOutput), the MaterialAttributes
// expressions can be built for a single attribute, like the legacy translator which compiles one attribute at a
// time. A slice is the part of the aggregate a build is for. It travels as the emitter's opaque build variant: the
// aggregate attribute index plus one, zero being the whole aggregate.
struct FMaterialAttributesSlice
{
	static FMaterialAttributesSlice Whole() { return FMaterialAttributesSlice(INDEX_NONE); }
	static FMaterialAttributesSlice Single(int32 AttributeIndex) { return FMaterialAttributesSlice(AttributeIndex); }
	static FMaterialAttributesSlice FromVariant(uint64 Variant) { return FMaterialAttributesSlice(int32(Variant) - 1); }

	uint64 ToVariant() const { return IsWhole() ? 0 : uint64(AttributeIndex) + 1; }
	bool IsWhole() const { return AttributeIndex == INDEX_NONE; }
	bool Includes(int32 Index) const { return IsWhole() || Index == AttributeIndex; }

	// The only attribute this slice covers, INDEX_NONE for the whole aggregate.
	int32 GetAttributeIndex() const { return AttributeIndex; }

private:
	explicit FMaterialAttributesSlice(int32 InAttributeIndex) : AttributeIndex(InAttributeIndex) {}

	int32 AttributeIndex;
};

namespace MaterialTranslation
{

// The value of the pin of the attribute at AttributeIndex of MaterialAttributes, an output of Break or Get Material
// Attributes. SubsurfaceColor is stored as a float4 whose w the material fills with the subsurface profile, but its pin is
// the float3 color, like the legacy translator.
UE_API MIR::FValueRef ReadMaterialAttributePin(FMaterialEmitter& Em, MIR::FValueRef MaterialAttributes, int32 AttributeIndex);

// Emits the type default of the MaterialAttributes attribute at AttributeIndex, ignoring the legacy special defaults
// applied when constructing a MaterialAttributes value. Custom outputs are left unset by construction, so use this
// where a value is needed.
UE_API MIR::FValueRef EmitMaterialAttributeTypeDefault(FMaterialEmitter& Em, int32 AttributeIndex);

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
