// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "InterchangeResult.h"
#include "InterchangeResultsContainer.h"
#include "InterchangeSourceData.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeLock.h"
#include "Nodes/InterchangeBaseNodeContainer.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include <atomic>

#include "InterchangeTranslatorBase.generated.h"

#define UE_API INTERCHANGECORE_API

class UInterchangeBaseNodeContainer;
class UInterchangeAnalyticsHandlerBase;

/**
 * Base class for translator settings, the UInterchangeAssetImportData will store this data if the source translator exist
 */
UCLASS(BlueprintType, Blueprintable, editinlinenew, Abstract, MinimalAPI)
class UInterchangeTranslatorSettings : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "Interchange")
	UE_API void LoadSettings();

	UFUNCTION(BlueprintCallable, Category = "Interchange")
	UE_API void SaveSettings();

protected:
	/**
	 * Called at the end of LoadSettings. LoadSettings does not load Transient properties:
	 * override this to update the values that come from the loaded properties.
	 */
	virtual void PostLoadSettings() {}
};

UENUM(BlueprintType, Flags, meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EInterchangeTranslatorType : uint8
{
	Invalid = 0,
	Assets = 1 << 1,
	Actors = 1 << 2,
	Scenes = Assets | Actors
};

UENUM(BlueprintType, Flags, meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EInterchangeTranslatorAssetType : uint8
{
	None = 0x0,
	Textures = 0x1 << 0,
	Materials = 0x1 << 1,
	Meshes = 0x1 << 2,
	Animations = 0x1 << 3,
	Sounds = 0x1 << 4,
	Grooms = 0x1 << 5,
	All = Textures | Materials | Meshes | Animations | Sounds | Grooms
};
ENUM_CLASS_FLAGS(EInterchangeTranslatorAssetType);

UCLASS(BlueprintType, Blueprintable, Abstract, MinimalAPI)
class UInterchangeTranslatorBase : public UObject
{
	GENERATED_BODY()
public:

	/** return true if the translator can translate the given source data. */
	UFUNCTION(BlueprintCallable, Category = "Interchange | Translator")
	UE_API virtual bool CanImportSourceData(const UInterchangeSourceData* InSourceData) const;

	/**
	 * Return true if the translator can be instantiate more then one time.
	 * Some translator are not thread safe and cannot translate two files in same time.
	 * A non thread safe translator could use the InterchangeWorker program to run in a separate process and return true.
	 */
	virtual bool IsThreadSafe() const { return true; }

	/** Specifies the capabilities of a translator. */
	UFUNCTION(BlueprintCallable, Category = "Interchange | Translator")
	virtual EInterchangeTranslatorType GetTranslatorType() const { return EInterchangeTranslatorType::Assets; }

	bool DoesSupportAssetType(EInterchangeTranslatorAssetType AssetType) const { return EnumHasAllFlags(GetSupportedAssetTypes(), AssetType); }

	UFUNCTION(BlueprintCallable, Category = "Interchange | Translator")
	virtual EInterchangeTranslatorAssetType GetSupportedAssetTypes() const PURE_VIRTUAL(UInterchangeTranslatorBase::GetSupportedAssetTypes, return EInterchangeTranslatorAssetType::None;);

	/** List of formats supported by the translator. Each entry is of the form "ext;Description" where ext is the file extension. */
	UFUNCTION(BlueprintCallable, Category = "Interchange | Translator")
	virtual TArray<FString> GetSupportedFormats() const PURE_VIRTUAL(UInterchangeTranslatorBase::GetSupportedExtensions, return TArray<FString>(););

	/**
	 * Translate the associated source data into node(s) that are hold in the specified nodes container.
	 *
	 * @param BaseNodeContainer - The nodes container where to put the translated source data result.
	 * @return true if the translator can translate the source data, false otherwise.
	 */
	virtual bool Translate(UInterchangeBaseNodeContainer& BaseNodeContainer) const
	{
		return false;
	}

	/**
	 * Release source is called when we do not need anymore the translator source and also early in the cancel process.
	 * This is where out of process translator will send the stop command.
	 * A good example of why its useful to release the source is when the dispatcher delete the worker, the join on the
	 * thread will be very short and will not block the main thread. If the worker stop command was send before the completion task.
	 */
	virtual void ReleaseSource()
	{
		return;
	}

	/**
	 * This function is call when the import is done (FImportAsyncHelper::CleanUp) and we are cleaning the data.
	 * Use it to free resource that need to be release before the next garbage collector pass.
	 */
	virtual void ImportFinish()
	{
		return;
	}

	/**
	 * This function is used to add the given message object directly into the results for this operation.
	 */
	template <typename T>
	T* AddMessage() const
	{
		if (ensure(Results) && ensure(SourceData))
		{
			T* Item = Results->Add<T>();
			Item->SourceAssetName = SourceData->GetFilename();
			return Item;
		}
		return nullptr;
	}

	void AddMessage(UInterchangeResult* Item) const
	{
		if (ensure(Results) && ensure(SourceData))
		{
			Results->Add(Item);
			Item->SourceAssetName = SourceData->GetFilename();
		}
	}
	
	void SetResultsContainer(UInterchangeResultsContainer* InResults)
	{
		Results = InResults;
	}

	/**
	 * Get the associated source data for this translator.
	 */
	UFUNCTION(BlueprintCallable, Category = "Interchange | Translator")
	const UInterchangeSourceData* GetSourceData() const
	{
		return SourceData;
	}

	/**
	 * Return this translator settings
	 */
	UFUNCTION(BlueprintCallable, Category = "Interchange | Translator")
	virtual UInterchangeTranslatorSettings* GetSettings() const { return nullptr; }

	/**
	 * Reimport will set the settings if they exist in UInterchangeAssetImportData
	 */
	UFUNCTION(BlueprintCallable, Category = "Interchange | Translator")
	virtual void SetSettings(const UInterchangeTranslatorSettings* InterchangeTranslatorSettings) { }

	UPROPERTY()
	TObjectPtr<UInterchangeResultsContainer> Results;

	UPROPERTY()
	TObjectPtr<const UInterchangeSourceData> SourceData;

	TObjectPtr<UInterchangeAnalyticsHandlerBase> AnalyticsHandler = nullptr;
};

UCLASS(Abstract, MinimalAPI)
class UInterchangeCancellableTranslator : public UInterchangeTranslatorBase
{
	GENERATED_BODY()

public:
	virtual bool Translate(UInterchangeBaseNodeContainer& BaseNodeContainer) const override final
	{
		FScopeLock ScopeLock(&TranslationLock);
		return DoTranslate(BaseNodeContainer);
	}

	/**
	 * Runs DoTranslate() on a dedicated worker thread, returning immediately with a future that resolves
	 * to DoTranslate()'s result (or false if the translator was collected or a cancel landed before
	 * DoTranslate() started - see the last-chance check in the .cpp for the latter).
	 * This translator's own lifetime is protected internally (see the .cpp) - BaseNodeContainer's is not.
	 * It is taken by reference and used from the worker thread until the returned future completes, with
	 * no lifetime guarantee of its own; the caller must keep it alive and rooted (or otherwise GC-safe)
	 * for that whole duration - today guaranteed by FTaskTranslator::CancellableExecute() taking it from
	 * a TStrongObjectPtr-held array entry. Letting it be destroyed or collected first has DoTranslate()
	 * write into freed memory.
	 */
	UE_API TFuture<bool> CancellableTranslate(UInterchangeBaseNodeContainer& BaseNodeContainer);

	/**
	 * Request to cancel the on-going translation from any thread. Takes no lock, so it never blocks.
	 * IsCancelRequested() stays true, and WaitCancellationToComplete() blocks any thread that calls it,
	 * until ResetCancelRequest() is called. CancelTask()/CancellableExecute() handle that reset
	 * automatically for an in-flight asynchronous translation, even if this was called directly. A
	 * caller that requests a cancel with nothing in flight is responsible for calling
	 * ResetCancelRequest() itself - otherwise the flag silently poisons every later translation on this
	 * translator, including synchronous ones via Translate(). Do not add a speculative second
	 * ResetCancelRequest() "just in case": it would race the automatic reset and could clear a newer,
	 * unrelated cancel request instead.
	 * A repeat call while a cancel is already pending is a no-op. CancelRequested() below fires exactly
	 * once per cancellation; a DoTranslate() that only reacts to that hook, rather than polling
	 * GetCancelRequested() itself, can still miss a cancel that lands before DoTranslate() starts (see
	 * the last-chance check in CancellableTranslate()).
	 */
	void RequestCancel()
	{
		if (!bCancelRequested.exchange(true))
		{
			CancelRequested();
		}
	}

	/**
	 * Fires at most once per cancellation, synchronously, on whatever thread called RequestCancel() - not
	 * a substitute for a DoTranslate() override polling GetCancelRequested() during its own work.
	 * Must not block: CancelTask() calls RequestCancel() (and so this hook) while still holding
	 * CancelLock and, off the game thread, an FGCScopeGuard. An override that waits on
	 * anything risks stalling GC or deadlocking against CancellableExecute()'s completion continuation,
	 * which takes the same guard and lock in the same order. Signal a stop and return; do teardown
	 * elsewhere (DoTranslate() noticing the flag, or ReleaseSource(), which holds none of those).
	 */
	virtual void CancelRequested()
	{
	}

	/**
	 * Check if a Cancel has been requested
	 */
	bool IsCancelRequested() const
	{
		return bCancelRequested.load();
	}

	/**
	 * Blocks the calling thread until a pending cancel request is cleared by ResetCancelRequest().
	 * Never call this from DoTranslate() or CancelRequested() (or anything either waits on): that reset
	 * only happens after the in-flight DoTranslate() returns, so a call from inside that same
	 * translation deadlocks permanently.
	 * PLATFORM_DESKTOP only, and not inline: the underlying std::atomic<bool>::wait()/notify_all() are
	 * C++20 library features not confirmed on every non-desktop SDK this module compiles for; keeping
	 * them out of the header avoids forcing C++20 on every includer.
	 * Known gap, currently unreachable (nothing calls this yet): a plain bool can't distinguish "reset,
	 * then a new cancel requested before this woke up" from "never reset", so a tight reset/re-request
	 * cycle can leave this blocked past the cancellation it was waiting for. Needs a generation counter
	 * instead of a bool before this gets a real caller.
	 */
	UE_API void WaitCancellationToComplete();

	/**
	 * Reset Cancel flag and wake up any thread blocked in WaitCancellationToComplete().
	 * See WaitCancellationToComplete() for why this isn't inline and why the wake-up notification is
	 * PLATFORM_DESKTOP only.
	 */
	UE_API void ResetCancelRequest();

protected:
	virtual bool DoTranslate(UInterchangeBaseNodeContainer& BaseNodeContainer) const PURE_VIRTUAL(UInterchangeCancellableTranslator::DoTranslate, return false;);

	/** Read-only access to the cancel flag, for a DoTranslate() override to poll from inside a long-running loop or SDK callback. */
	const std::atomic<bool>* GetCancelRequested() const { return &bCancelRequested; }

private:
	mutable std::atomic<bool> bCancelRequested{ false };
	mutable FCriticalSection TranslationLock;
};
#undef UE_API 
