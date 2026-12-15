// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Concepts/ConvertibleTo.h"
#include "Containers/Array.h"

/**
 * Owner of a view: the unique id of the object the view is for, or none (0).
 * The renderer matches it against the owner ids of primitives for owner-only and owner-hidden visibility.
 */
struct FSceneViewOwner
{
	FSceneViewOwner() = default;
	FSceneViewOwner(std::nullptr_t) {}

	/** The owner for an object with GetUniqueID(), or none for null. */
	template<typename TObject>
		requires requires(const TObject* InObject) { { InObject->GetUniqueID() } -> UE::CConvertibleTo<uint32>; }
	FSceneViewOwner(const TObject* InObject)
		: OwnerId(InObject ? InObject->GetUniqueID() : 0)
	{
	}

	/** The owner for an object held by a smart pointer with Get(), such as TObjectPtr. */
	template<typename TPointer>
		requires requires(const TPointer& InObject) { { InObject.Get()->GetUniqueID() } -> UE::CConvertibleTo<uint32>; }
	FSceneViewOwner(const TPointer& InObject)
		: FSceneViewOwner(InObject.Get())
	{
	}

	bool IsPartOf(const TArray<uint32>& InArray) const { return OwnerId ? InArray.Contains(OwnerId) : false; }
	bool IsSet() const { return OwnerId != 0; }
	bool operator==(const FSceneViewOwner&) const = default;

	uint32 OwnerId = 0;
};
