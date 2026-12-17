// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Compression/CompressedBuffer.h"
#include "Containers/SharedString.h"
#include "DerivedDataBuildDefinition.h"
#include "DerivedDataBuildKey.h"
#include "DerivedDataRequestOwner.h"
#include "RenderResourceEditorPayloadSource.h"
#include "RenderResourceCreation.h"
#include "RenderResourceNameTable.h"
#include "Serialization/DerivedData.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include <atomic>

class ITargetPlatform;
class URenderResourceAsset;

namespace UE::Cook
{
	class FCookEventContext;
}

namespace UE::RenderResource::Private
{
	/** A read of a build's payload value from its cache record. Destroying it cancels the read and waits for its callback. */
	struct FPayloadFetch
	{
		explicit FPayloadFetch(UE::DerivedData::EPriority Priority)
			: Owner(Priority)
		{
		}

		bool IsComplete() const
		{
			return bComplete.load(std::memory_order_acquire);
		}

		/** Null when no cache store holds it. Written by the read's callback before it completes. */
		FCompressedBuffer Payload;
		std::atomic<bool> bComplete = false;
		/** Last, so it is destroyed first and no callback writes to a destroyed member. */
		UE::DerivedData::FRequestOwner Owner;
	};

	/** Creation and cook of every URenderResourceAsset, from the build input its source makes. Game thread only, except the creation requests it starts. */
	class FAssetBuild
	{
	public:
		enum class EStart : uint8
		{
			Always,
			/** Unless the latest request of the asset is already for the same name and DDC key. */
			IfChanged,
		};

		/**
		 * Fetches or builds the asset's published definition for the editor.
		 * A completion that nothing superseded publishes the payload's location, notifies the renderer and broadcasts OnChanged with Built.
		 */
		void RequestEditorBuild(URenderResourceAsset& Asset, FBuildInput&& Input, EStart Start);

		/**
		 * The payload source found that MissedLocation, still the name's location, no longer holds the payload: a poison of that one name, rebuilt without querying the cache.
		 * A miss of a payload such a rebuild published leaves the name unavailable, with one error, until a new definition is published.
		 */
		void OnLocationMiss(const FRenderResourceHandle& Name, const FNameLocation& MissedLocation);

		/** Drops every pending request of the asset. */
		void OnDestroyed(URenderResourceAsset& Asset);

		void BeginCache(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform);
		/** True once the build is complete and, when it succeeded, its payload is read, so the package save does not wait for the cache. */
		bool IsCached(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform);

		/**
		 * The reference the asset's cooked export serializes for TargetPlatform: the payload of that target's build, which the package save stores with the package.
		 * It holds the payload's bytes, so the package save does not depend on the cache still holding the build's record; a payload the cache lost since the build is built again, once.
		 * Null when the build failed or its payload cannot be read. Waits for the build if the cook did not.
		 */
		UE::FDerivedData GetCookedPayload(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform);

		void ClearCache(URenderResourceAsset& Asset);
		/** Drops the asset's request, fetch and cooked payload for TargetPlatform only. */
		void ClearCache(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform);

		/**
		 * Declares what the asset's cook for Context's platform depends on beyond its own package, so an incremental cook recooks it when that changes: its build function's registered version.
		 * A kind whose definition reads platform config declares that dependency itself, in its asset's OnCookEvent.
		 * Does not begin the platform cache: the function name comes from the begun state, or from the source's build input.
		 */
		void AddCookDependencies(URenderResourceAsset& Asset, UE::Cook::FCookEventContext& Context);

	private:
		struct FEditorState
		{
			/** Only the latest request may publish; 0 before the first request. */
			uint64 Serial = 0;

			FRenderResourceHandle LastName;
			UE::DerivedData::FBuildKey LastBuildKey;
			/** The request that rebuilds a missed payload; 0 when none was started. */
			uint64 MissRebuildSerial = 0;
			/** The DDC key whose payload a miss rebuild published; a second miss of it is not rebuilt again. */
			UE::DerivedData::FBuildKey MissRebuiltKey;
		};

		struct FPlatformState
		{
			/** Null when the asset had no source to build from. Its result names the payload's cache record, which the cooked payload is read from. */
			TSharedPtr<FCreationRequest> Request;
			/** What the request builds, kept to build it again when the cache lost its payload. */
			UE::DerivedData::FOptionalBuildDefinition Definition;
			/** Started when the request succeeds, so the payload is in hand before the cache reports itself ready and the save does not wait for the cache. */
			TUniquePtr<FPayloadFetch> PayloadFetch;
			/** Null until a save asks for it; released with the state, when the cook clears the asset's cache. */
			UE::FDerivedData CookedPayload;
			/** Empty without a definition. */
			FUtf8SharedString BuildFunctionName;
			bool bBegun = false;
			bool bLoggedFailure = false;
		};

		/** Starts the editor request of Input's definition under the asset's name; returns its serial. */
		uint64 StartEditorRequest(URenderResourceAsset& Asset, FEditorState& State, FBuildInput&& Input, bool bSkipCacheQuery);
		void OnEditorRequestComplete(TWeakObjectPtr<URenderResourceAsset> WeakAsset, uint64 Serial, const FCreationResult& Result);
		FPlatformState& FindOrBeginCache(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform);
		/** Starts the fetch or build of State's definition under the asset's name. */
		static TSharedRef<FCreationRequest> StartPlatformRequest(URenderResourceAsset& Asset, const FPlatformState& State, const ITargetPlatform* TargetPlatform, bool bSkipCacheQuery);

		/** The target's creation result when its payload is cookable, else null. */
		const FCreationResult* GetCookedResult(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform);

		TMap<TObjectKey<URenderResourceAsset>, FEditorState> EditorStates;
		/** One sequence for all assets, so a state recreated for a live asset never matches a completion of its previous state. */
		uint64 NextEditorSerial = 0;
		/** By asset, so an asset's destruction drops its own states. */
		TMap<TObjectKey<URenderResourceAsset>, TMap<const ITargetPlatform*, FPlatformState>> PlatformStates;

		/** Pinned on the game thread by completions, which may arrive after the module, and with it this object, is gone. */
		TSharedRef<bool, ESPMode::ThreadSafe> LivenessToken = MakeShared<bool, ESPMode::ThreadSafe>(true);
	};

	/** Null before the framework module starts and after it shuts down. */
	FAssetBuild* GetAssetBuild();
	void StartAssetBuild();
	void StopAssetBuild();
}

#endif
