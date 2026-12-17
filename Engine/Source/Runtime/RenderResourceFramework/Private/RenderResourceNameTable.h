// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "DerivedDataBuildDefinition.h"
#include "DerivedDataBuildKey.h"
#include "IO/IoHash.h"
#include "RenderResourceEditorPayloadSource.h"
#include "RenderResourceHandle.h"

class UObject;

/**
 * The editor's name table: name -> { DDC key, build definition, location or none }, one entry per name a loaded asset publishes.
 * The location says where the payload of the current definition was when its build or cache query completed; it is cleared when the definition changes, and set again when the new build completes.
 *
 * The game thread is the only writer, and it changes an entry before it sends the notice for that change (NotifyChanged).
 * Other threads read under a lock.
 */
namespace UE::RenderResource::Private
{
	/** Where a name's current payload is cached, and what it is. */
	struct FNameLocation
	{
		FPayloadLocation Location;
		FIoHash PayloadHash;
		uint64 PayloadSize = 0;
		/** Given by SetLocation to each location it publishes, so a report about an earlier publish of the same record is told apart from one about the current. */
		uint64 PublishSerial = 0;

		bool HasSamePayload(const FNameLocation& Other) const
		{
			return Location.RecordKey == Other.Location.RecordKey && PayloadHash == Other.PayloadHash && PayloadSize == Other.PayloadSize;
		}

		bool operator==(const FNameLocation& Other) const
		{
			return HasSamePayload(Other) && PublishSerial == Other.PublishSerial;
		}
	};

	enum class EPublishResult : uint8
	{
		/** The publisher owns the entry, whose DDC key is unchanged. */
		Unchanged,
		/** The publisher owns the entry, new or with another DDC key; the caller then poisons the name, in the same game-thread call, which clears the location. */
		KeyChanged,
		/** Another object path owns the name (a sub-id collision); nothing changed, and the error is logged. */
		Refused,
	};

	/**
	 * Publishes the definition of the name's current source; Publisher owns the entry from then on. Game thread.
	 * A publisher of another source path than the entry's is refused while the entry's publisher is alive; one of the same path takes over, as a reloaded or replaced object does.
	 */
	EPublishResult PublishName(const FRenderResourceHandle& Name, const UE::DerivedData::FOptionalBuildDefinition& Definition, UObject* Publisher, FStringView SourcePath);

	/** Whether PublishName would accept Object, of SourcePath, for the name; logs the collision error when it would refuse. Game thread. */
	bool CanTakeName(const FRenderResourceHandle& Name, const UObject* Object, FStringView SourcePath);

	/**
	 * Makes Publisher the owner of the name's entry, by the rule of PublishName, before it has a definition to publish; an entry it adds has none. Game thread.
	 * For an object that is about to tell others of the name: nothing they do in response can take the name first.
	 * False, changing nothing and logging the collision error, when PublishName would refuse.
	 */
	bool ClaimName(const FRenderResourceHandle& Name, UObject* Publisher, FStringView SourcePath);

	/** Removes the name's entry if Publisher still owns it. True when the entry had a location. Game thread. */
	bool WithdrawName(const FRenderResourceHandle& Name, const UObject* Publisher);

	/** Clears the locations of Names under one lock; OutCleared receives the names that had one. Game thread. */
	void ClearLocations(TConstArrayView<FRenderResourceHandle> Names, TArray<FRenderResourceHandle>& OutCleared);

	/**
	 * Sets the location of a completed build of DdcKey. Game thread.
	 * False, changing nothing, when the name's DDC key is no longer DdcKey: the build is stale.
	 * bOutChanged tells whether the payload differs from the one the entry had; only then does the location get a new PublishSerial.
	 */
	bool SetLocation(const FRenderResourceHandle& Name, const UE::DerivedData::FBuildKey& DdcKey, const FNameLocation& Location, bool& bOutChanged);

	/** The DDC key of the name's current definition; false when no loaded asset publishes one. Any thread. */
	bool FindDdcKey(const FRenderResourceHandle& Name, UE::DerivedData::FBuildKey& OutDdcKey);

	/** The location of the name's current payload; false while there is none. Any thread. */
	bool FindLocation(const FRenderResourceHandle& Name, FNameLocation& OutLocation);

	/** Whether a loaded asset publishes the name; a name without an entry resolves elsewhere (cooked data). Any thread. */
	bool HasEntry(const FRenderResourceHandle& Name);

	/** The object that publishes the name, if it is still alive. Game thread. */
	UObject* FindPublisher(const FRenderResourceHandle& Name);
}

#endif
