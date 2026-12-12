// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "MaterialValueType.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialProperty.h"

#define UE_API MATERIALBUILD_API

// Aggregate APIs specific for the MaterialAttributes data type.
namespace MaterialAttributesAggregate
{

// Returns an array of all the MaterialAttributes properties.
UE_API const TConstArrayView<EMaterialProperty> GetMaterialProperties();

// Returns a reference to the global material attributes aggregate used by the engine.
UE_API const UMaterialAggregate* Get();

// Returns a single cached aggregate for the specified material property.
UE_API const FMaterialAggregateAttribute* GetAttribute(EMaterialProperty Property);

// Maps a material property to the corresponding attribute index in the aggregate.
UE_API int32 MaterialPropertyToAttributeIndex(EMaterialProperty Property);

// Maps an attribute index back to the corresponding material property.
UE_API EMaterialProperty AttributeIndexToMaterialProperty(int32 MaterialAttributeIndex);

// Returns whether specified material Property is enabled in a MaterialAttributes aggregate with given number of custom UVs enabled.
inline bool IsPropertyEnabled(EMaterialProperty Property)
{
	return MaterialPropertyToAttributeIndex(Property) != INDEX_NONE;
}

} // MaterialAttributesAggregate

namespace UE::MaterialAggregate
{

// Converts an aggregate attribute's type to a corresponding material value type.
UE_API EMaterialValueType ToMaterialValueType(const FMaterialAggregateAttribute& Attribute);

// Finds the index of an attribute in the aggregate by name.
UE_API int32 FindAttributeIndexByName(const UMaterialAggregate& Aggregate, FName Name);

} // namespace UE::MaterialAggregate

#undef UE_API

#endif // WITH_EDITOR
