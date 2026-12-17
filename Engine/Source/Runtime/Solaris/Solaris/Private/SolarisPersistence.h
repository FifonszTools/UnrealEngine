// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Misc/Crc.h"
#include "Misc/CString.h"
#include "Templates/Function.h"
#include "UObject/UnrealType.h"
#include "UObject/StrongObjectPtr.h"
#include "SolarisStringKey.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMPersistence.h"

#if WITH_VERSE_BPVM
struct FSolarisPersistentMapReference
{
	const FMapProperty* Property;
	TStrongObjectPtr<UObject> Container;
};

struct FSolarisPersistentMapReferences
{
	TSolarisCaseSensitiveMap<FSolarisPersistentMapReference> Inner;
};
#else
struct AUTORTFM_DISABLE FSolarisPersistentMapReference
{
	Verse::TWriteBarrier<Verse::VPersistentMap> Container;
};

struct AUTORTFM_DISABLE VSolarisPersistentMapReferences : Verse::VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(, Verse::VCell);
	static Verse::TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	VSolarisPersistentMapReferences(Verse::FAllocationContext Context);
	~VSolarisPersistentMapReferences();

	static VSolarisPersistentMapReferences& New(Verse::FAllocationContext Context)
	{
		std::byte* Cell = Context.Allocate(Verse::FHeap::DestructorSpace, sizeof(VSolarisPersistentMapReferences));
		Verse::VEmergentType& EmergentType = GlobalTrivialEmergentType.Get(Context);

		return *(new (Cell) VSolarisPersistentMapReferences(Context));
	}

	TSolarisCaseSensitiveMap<FSolarisPersistentMapReference> Inner;
};
#endif

class FSolarisPersistence : public Verse::IVersePersistence, public TSharedFromThis<FSolarisPersistence>
{
public:
	FSolarisPersistence();

	~FSolarisPersistence() override;

	FSolarisPersistence(const FSolarisPersistence&) = delete;

	FSolarisPersistence(FSolarisPersistence&&) = delete;

	FSolarisPersistence& operator=(const FSolarisPersistence&) = delete;

	FSolarisPersistence& operator=(FSolarisPersistence&&) = delete;

	AUTORTFM_DISABLE_IF(WITH_VERSE_VM) const TPersistablePredicateVM GetPersistablePredicate() const override;

	void SetPersistablePredicate(TPersistablePredicateSave) override;

#if WITH_VERSE_BPVM
	/**
	 * Notify of the construction of a persistent `var` `weak_map`
	 */
	AUTORTFM_DISABLE virtual void AddPersistentMap(const FString& Path, const FString& RelativePath, EExternalAccess, const FMapProperty*, UObject* Container) override;
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	/**
	 * Notify of the construction of a persistent `var` `weak_map`
	 */
	AUTORTFM_DISABLE virtual void AddPersistentMap(const FString& Path, const FString& RelativePath, EExternalAccess, const FString& MountPointName, Verse::VPersistentMap& Map) override;
#endif

	AUTORTFM_DISABLE void UpdatePersistentPairs(const Verse::FUpdatedPersistentPairVM*, const Verse::FUpdatedPersistentPairVM*) override;

	DECLARE_DERIVED_EVENT(ISolarisPersistence, Verse::IVersePersistence::FOnPersistentMapConstructed, FOnPersistentMapConstructed);
	FOnPersistentMapConstructed& OnPersistentMapConstructed() override;

	DECLARE_DERIVED_EVENT(ISolarisPersistence, Verse::IVersePersistence::FOnPersistentPairsUpdated, FOnPersistentPairsUpdated);
	FOnPersistentPairsUpdated& OnPersistentPairsUpdated() override;

	DECLARE_DERIVED_EVENT(ISolarisPersistence, Verse::IVersePersistence::FOnPlayerJoined, FOnPlayerJoined);
	FOnPlayerJoined& OnPlayerJoined() override;

	DECLARE_DERIVED_EVENT(ISolarisPersistence, Verse::IVersePersistence::FOnPlayerLeft, FOnPlayerLeft);
	FOnPlayerLeft& OnPlayerLeft() override;

	DECLARE_DERIVED_EVENT(ISolarisPersistence, Verse::IVersePersistence::FOnPersistentMapsReleased, FOnPersistentMapsReleased);
	FOnPersistentMapsReleased& OnPersistentMapsReleased() override;

	DECLARE_DERIVED_EVENT(ISolarisPersistence, Verse::IVersePersistence::FOnPersistentMapsPairable, FOnPersistentMapsPairable);
	FOnPersistentMapsPairable& OnPersistentMapsPairable() override;

	/**
	 * Add a joining player's key and value to a persistent `var` `weak_map` with Verse path `Path`.
	 */
	bool TryAddPlayerOnJoin(const FString& Path, const void* Key, const TSharedRef<const FJsonValue>& Value) override;

#if WITH_VERSE_BPVM
	void TestOnly_AddPlayerOnJoin(const FString& Path, const void* Key, const void* Data) override;
#else
	AUTORTFM_DISABLE void TestOnly_AddPlayerOnJoin(const FString& Path, const void* Key, Verse::VValue Value) override;

	AUTORTFM_DISABLE Verse::VValue TestOnly_FromPersistentJson(const FString& Path, const FJsonValue& Value) override;
#endif

	AUTORTFM_DISABLE void RemovePlayerOnLeave(const void* Key) override;

private:
	bool CheckJsonValue(TSharedPtr<FJsonValue>& Value) const;

	AUTORTFM_DISABLE void OnMapsReleased();

	// Drops our strong references to persistence containers that are about to be unloaded
	// so they can be GC'd with their package rather than surviving until the owning plugin unmounts
	void OnCleanupUnloadingObjects(TArrayView<UObject*> UnloadingObjects);

	FDelegateHandle OnPersistentMapsReleasedHandle;
	FDelegateHandle CleanupUnloadingObjectsHandle;

	TPersistablePredicateSave PersistablePredicate;

	FOnPersistentMapConstructed OnPersistentMapConstructedEvent;

	FOnPersistentPairsUpdated OnPersistentPairsUpdatedEvent;

	FOnPlayerJoined OnPlayerJoinedEvent;

	FOnPlayerLeft OnPlayerLeftEvent;

	FOnPersistentMapsReleased OnPersistentMapsReleasedEvent;

	FOnPersistentMapsPairable OnPersistentMapsPairableEvent;

#if WITH_VERSE_BPVM
	FSolarisPersistentMapReferences PersistentMapReferences;
#else
	static Verse::TGlobalHeapPtr<VSolarisPersistentMapReferences> PersistentMapReferences;
#endif
};
