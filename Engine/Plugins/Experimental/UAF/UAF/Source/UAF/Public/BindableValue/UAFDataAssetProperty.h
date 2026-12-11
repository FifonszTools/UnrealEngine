// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/NotNull.h"
#include "UObject/NameTypes.h"

class FProperty;
class UClass;
struct FUAFObjectFieldReference;

namespace UE::UAF
{
	struct FNativeTypeContext;
}

/** The Data Asset Property native function, which reads a property of a data asset, of any type. */
namespace UE::UAF::DataAssetProperty
{
	/** The id the function is registered under. Assets store it. */
	inline const FName FunctionId(TEXT("DataAssetProperty"));

	/** The input that holds the asset to read. */
	inline const FName AssetInput(TEXT("Asset"));

	/** The input that names the property to read, an FUAFObjectFieldReference. */
	inline const FName FieldInput(TEXT("Field"));

}

#if WITH_EDITOR
/** Editor typing shared by the native functions that read a field of an object, such as Data Asset Property. */
namespace UE::UAF::ObjectField
{
	/**
	 * The class whose properties a call reads.
	 * A constant object in the input InObjectInput decides it, so a call with no object has no class.
	 * A bound object's class is the type it is bound to, when that type is specific. Otherwise InFieldClass decides it,
	 * the class of the field the call reads, since the object's class isn't known until the call runs.
	 */
	UAF_API const UClass* ResolveClass(const FNativeTypeContext& InContext, FName InObjectInput, const UClass* InFieldClass);

	/**
	 * Whether a call can read InProperty from the object in InObjectInput: ResolveClass's class is the class that declares the property,
	 * or a subclass, and the property is readable. A call reads nothing from an object of any other class.
	 */
	UAF_API bool CanReadProperty(const FNativeTypeContext& InContext, FName InObjectInput, TNotNull<const FProperty*> InProperty);

	/** Whether InClass says which properties an object has: it isn't a generic base, such as UObject or UDataAsset, that a variable of any asset can have. */
	UAF_API bool IsSpecificClass(const UClass* InClass);

	/** Whether the object in InObjectInput leaves the class to the field: it is bound to a type that isn't specific. */
	UAF_API bool NeedsFieldClass(const FNativeTypeContext& InContext, FName InObjectInput);

	/** The field in the input InFieldInput, or null when that argument isn't a constant field. */
	UAF_API const FUAFObjectFieldReference* FindField(const FNativeTypeContext& InContext, FName InFieldInput);

	/**
	 * Whether a call can read InProperty: it is editable or visible to Blueprints, cooked, not a fixed-size array, and of a type a bindable
	 * can take.
	 */
	UAF_API bool IsReadableProperty(TNotNull<const FProperty*> InProperty);
}
#endif
