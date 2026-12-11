// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/FieldPath.h"
#include "UObject/UnrealType.h"

#include <atomic>

#include "UAFObjectFieldReference.generated.h"

/**
 * Names a property of a class or struct, such as a field of a data asset.
 * A call reads it only from an object of the class that declares it, or of a subclass, which have the same property.
 */
USTRUCT()
struct FUAFObjectFieldReference
{
	GENERATED_BODY()

	FUAFObjectFieldReference() = default;

	explicit FUAFObjectFieldReference(FProperty* InProperty)
		: Property(InProperty)
	{
	}

	// What the path resolved to belongs to this reference, so a copy resolves its own.
	// The path is copied as an FFieldPath, since copying a TFieldPath resolves the source, which other threads can be reading.
	UAF_API FUAFObjectFieldReference(const FUAFObjectFieldReference& InOther);
	UAF_API FUAFObjectFieldReference& operator=(const FUAFObjectFieldReference& InOther);

	/**
	 * The property, or null when the path doesn't resolve, such as after the property was renamed or removed.
	 * Any thread can call it. Once the path is resolved, it is read without a lock or a search.
	 */
	[[nodiscard]] UAF_API const FProperty* ResolveProperty() const;

	// Loading, including an undo, can change the path, so what it resolved to is dropped.
	UAF_API void PostSerialize(const FArchive& Ar);

	/** The property. Its owner is the class or struct that declares it. Read it through ResolveProperty wherever a call can run. */
	UPROPERTY(EditAnywhere, Category = "Field")
	TFieldPath<FProperty> Property;

private:
	// Drops what the path resolved to. Only called while no call can read this reference.
	void ResetResolved();

	// Instances on several threads evaluate the same asset, and TFieldPath::Get writes the path's own cache, so the path is resolved
	// through a copy and the result published here. Every thread that resolves the path stores the same result, then releases
	// ResolvedStamp last, so a thread that acquires a current stamp reads a complete result. A path that doesn't resolve is
	// remembered as broken, so it isn't searched again on every evaluation.
	mutable std::atomic<const FProperty*> ResolvedProperty{ nullptr };
	mutable std::atomic<bool> bResolvedBroken{ false };

#if WITH_EDITORONLY_DATA
	// The editor can recompile a class or struct in place, which destroys its properties. As TFieldPath does, a resolved path holds
	// while its owner keeps the field path serial number the stamp holds. A broken path holds until the next reinstancing, whose
	// count the stamp then holds. INDEX_NONE until the path is resolved.
	mutable std::atomic<int32> ResolvedStamp{ INDEX_NONE };

	// The owner as a weak object identity, its index in GUObjectArray and its object serial number, since the editor can delete a
	// Blueprint class and collect it, and a raw pointer would then be read after it is freed.
	mutable std::atomic<int32> ResolvedOwnerIndex{ INDEX_NONE };
	mutable std::atomic<int32> ResolvedOwnerSerialNumber{ 0 };
#else
	// Whether the result is published. Cooked classes don't change, so it holds from then on.
	mutable std::atomic<bool> ResolvedStamp{ false };
#endif
};

template<>
struct TStructOpsTypeTraits<FUAFObjectFieldReference> : public TStructOpsTypeTraitsBase2<FUAFObjectFieldReference>
{
	enum
	{
		WithPostSerialize = true,
	};
};
