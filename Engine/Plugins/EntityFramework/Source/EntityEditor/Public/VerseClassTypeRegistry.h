// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "TickableEditorObject.h"
#include "UObject/GCObject.h"

class UBlueprintGeneratedClass;
template <typename T> class TSubclassOf;

class FPathPermissionList;
class ISolarisRuntime;
class IPlugin;
enum class EReloadCompleteReason;
struct FSolBuildResults;

class FVerseClassComboEntry;
class UVerseClassTypeRegistryGameFeatureObserver;

DECLARE_MULTICAST_DELEGATE(FOnVerseClassTypeListChanged);

typedef TSharedPtr<class FVerseClassComboEntry> FVerseClassComboEntryPtr;

/** Defers Verse class list refreshes while alive, running them once on the next tick after the last scope is destroyed */
struct FDeferVerseClassListRefreshScope
{
	ENTITYEDITOR_API FDeferVerseClassListRefreshScope();
	ENTITYEDITOR_API ~FDeferVerseClassListRefreshScope();
	UE_NONCOPYABLE(FDeferVerseClassListRefreshScope);
};

struct FVerseClassTypeEntry
{
	/** Name of the verse class, as typed by the user */
	FString VerseClassName;

	/** Name of the verse class, corresponds to asset name for blueprint verse class */
	FString VerseClassAssetName;

	/** Optional pointer to the UClass, will be nullptr for blueprint verse class that aren't loaded */
	TObjectPtr<class UClass> VerseClass;
};

struct FVerseClassTypeRegistry
	: public FTickableEditorObject
	, public FGCObject
{
	FVerseClassTypeRegistry();
	virtual ~FVerseClassTypeRegistry() override;

	virtual TNotNull<UClass*> GetClassToTrack() = 0;

	/**
	 * Called when the user changes the text in the search box.
	 * @OutVerseClassList Pointer that will be set to the (globally shared) verse class type list
	 * @return Delegate that can be used to handle change notifications. change notifications are raised when entries are
	 *	added or removed from the verse class type list
	 */
	ENTITYEDITOR_API FOnVerseClassTypeListChanged& SubscribeToVerseClassList(TArray<FVerseClassComboEntryPtr>*& OutVerseClassList);
	FOnVerseClassTypeListChanged& SubscribeToVerseClassList(const TArray<FVerseClassTypeEntry>*& OutVerseClassList);
	ENTITYEDITOR_API FOnVerseClassTypeListChanged& GetOnVerseClassTypeListChanged();

	/** Returns the current size of the verse class list. */
	int32 GetVerseClassListSize() const;

	/**
	 * Called when a specific class has been updated and should force the verse class type registry to update as well
	 */
	void InvalidateClass(TNotNull<const UClass*> ClassToUpdate);

	/**
	 * Used to customize the verse class to show the editor user
	 */
	ENTITYEDITOR_API TSharedRef<FPathPermissionList>& GetVerseClassPermissionList();

protected:
	/** Gets whether or not the supplied abstract class should be included in the registry. */
	virtual bool ShouldAllowAbstractClass(const UClass* VerseClass) const { return false; }

private:
	void OnProjectHotReloaded(bool bWasTriggeredAutomatically);
	void OnReloadComplete(EReloadCompleteReason Reason);

	/** Implementation of FTickableEditorObject */
	virtual void Tick(float) override;
	virtual ETickableTickType GetTickableTickType() const override { return ETickableTickType::Always; }
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(FTypeDatabaseUpdater, STATGROUP_Tickables); }

	/** Implementation of FGCObject */
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override
	{
		return "FVerseClassTypeRegistry";
	}

	// Request a refresh of the verse class list next frame
	void Invalidate()
	{
		bNeedsRefreshNextTick = true;
	}

	void OnScriptCompileCompleted(const TSharedRef<FSolBuildResults>& /*BuildResults*/);
	void OnVersePluginDismounted(const IPlugin& Plugin);
	void OnBlueprintGeneratedClassUnloaded(UBlueprintGeneratedClass* BlueprintGeneratedClass);
	void OnCleanupUnloadingObjects(TArrayView<UObject*> UnloadingObjects);
	void OnAssetsPreDelete(const TArray<UObject*>& Objects);

	// Force a refresh of the verse class list right now (also calls the VerseClassListChanged delegate to notify watchers)
	void ForceRefreshVerseClassList();

private:
	friend UVerseClassTypeRegistryGameFeatureObserver;
	TObjectPtr<UVerseClassTypeRegistryGameFeatureObserver> GFPObserver;

	FDelegateHandle OnBuildCompleteHandle;
	FDelegateHandle OnVersePluginDismountedHandle;
	FDelegateHandle OnBlueprintGeneratedClassUnloadedHandle;
	FDelegateHandle CleanupUnloadingObjectsHandle;
	FDelegateHandle OnAssetsPreDeleteHandle;

	/** End implementation of FTickableEditorObject */
	TArray<FVerseClassComboEntryPtr> VerseClassList;
	TArray<FVerseClassTypeEntry> VerseClassTypeList;
	TArray<FAssetData> PendingAssetData;
	FOnVerseClassTypeListChanged VerseClassListChanged;
	TSharedRef<FPathPermissionList> VerseClassPermissionList;
	bool bNeedsRefreshNextTick;

};
