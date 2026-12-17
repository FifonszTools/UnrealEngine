// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceAssetBuild.h"

#if WITH_EDITOR

#include "Async/Async.h"
#include "Compression/CompressedBuffer.h"
#include "Cooker/CookDependency.h"
#include "Cooker/CookDependencyContext.h"
#include "Cooker/CookEvents.h"
#include "DerivedDataBuild.h"
#include "DerivedDataBuildFunctionRegistry.h"
#include "DerivedDataCache.h"
#include "DerivedDataCachePolicy.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataRequestTypes.h"
#include "DerivedDataValue.h"
#include "Interfaces/ITargetPlatform.h"
#include "Misc/Guid.h"
#include "Misc/StringBuilder.h"
#include "RenderResourceAsset.h"
#include "RenderResourceFrameworkPrivate.h"
#include "RenderResourceNameTable.h"
#include "RenderResourcePayloadSource.h"
#include "RenderResourceSource.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"

namespace UE::RenderResource::Private
{
	static constexpr int32 BuildFunctionCookDependencyVersion = 1;

	/** The cook dependency on a build function: its registered version, which carries the kind's and the framework's (MakeBuildFunctionVersion), so a bump of either recooks every asset of the kind. */
	static void HashBuildFunctionVersion(FCbFieldViewIterator Args, UE::Cook::FCookDependencyContext& Context)
	{
		FCbFieldViewIterator ArgField(Args);
		const int32 Version = (ArgField++).AsInt32();
		if (Version != BuildFunctionCookDependencyVersion)
		{
			Context.LogError(FString::Printf(TEXT("Unsupported arguments version %d."), Version));
			return;
		}
		const FUtf8StringView FunctionName = (ArgField++).AsString();
		const FGuid FunctionVersion = UE::DerivedData::GetBuild().GetFunctionRegistry().FindFunctionVersion(FunctionName);
		if (!FunctionVersion.IsValid())
		{
			Context.LogError(FString::Printf(TEXT("Render resource build function %s is not registered, or has more than one version registered."), *WriteToString<64>(FunctionName)));
			return;
		}
		Context.Update(&FunctionVersion, sizeof(FunctionVersion));
	}

	UE_COOK_DEPENDENCY_FUNCTION(RenderResourceBuildFunction, HashBuildFunctionVersion);

	static TUniquePtr<FAssetBuild> GAssetBuild;

	FAssetBuild* GetAssetBuild()
	{
		return GAssetBuild.Get();
	}

	void StartAssetBuild()
	{
		check(IsInGameThread());
		GAssetBuild = MakeUnique<FAssetBuild>();
	}

	void StopAssetBuild()
	{
		check(IsInGameThread());
		GAssetBuild.Reset();
	}

	void FAssetBuild::OnDestroyed(URenderResourceAsset& Asset)
	{
		check(IsInGameThread());
		EditorStates.Remove(&Asset);
		ClearCache(Asset);
	}

	void FAssetBuild::RequestEditorBuild(URenderResourceAsset& Asset, FBuildInput&& Input, EStart Start)
	{
		check(IsInGameThread());

		const FRenderResourceHandle Handle = Asset.GetRenderResourceHandle();
		if (!Handle.IsValid())
		{
			return;
		}
		if (Asset.GetSource() == nullptr)
		{
			UE_LOGF(LogRenderResourceFramework, Warning, "'%ls' has no source to build from; the module of its kind's source partial is not loaded.", *Asset.GetPathName());
			return;
		}
		if (!Input.Definition)
		{
			// Nothing to build: a build in flight is dropped, and the next definition is never deduped against the last one built.
			if (FEditorState* State = EditorStates.Find(&Asset))
			{
				State->Serial = ++NextEditorSerial;
				State->LastBuildKey = UE::DerivedData::FBuildKey::Empty;
			}
			return;
		}
		const UE::DerivedData::FBuildKey BuildKey = Input.Definition.Get().GetKey();
		FEditorState& State = EditorStates.FindOrAdd(&Asset);
		if (Start == EStart::IfChanged && State.Serial != 0 && State.LastName == Handle && State.LastBuildKey == BuildKey)
		{
			return;
		}
		StartEditorRequest(Asset, State, MoveTemp(Input), false);
	}

	void FAssetBuild::OnLocationMiss(const FRenderResourceHandle& Name, const FNameLocation& MissedLocation)
	{
		check(IsInGameThread());
		FNameLocation CurrentLocation;
		if (!FindLocation(Name, CurrentLocation) || !(CurrentLocation == MissedLocation))
		{
			// Handled already, or the name was published again since.
			return;
		}
		TArray<FRenderResourceHandle> Cleared;
		ClearLocations(MakeArrayView(&Name, 1), Cleared);
		NotifyChanged(Cleared);

		URenderResourceAsset* Asset = Cast<URenderResourceAsset>(FindPublisher(Name));
		FEditorState* State = Asset != nullptr ? EditorStates.Find(Asset) : nullptr;
		const IRenderResourceSource* Source = Asset != nullptr ? Asset->GetSource() : nullptr;
		if (State == nullptr || Source == nullptr)
		{
			UE_LOGF(LogRenderResourceFramework, Error, "Render resource %ls: the cache no longer holds its payload, and no loaded asset can build it again.", *LexToString(Name));
			return;
		}
		UE::DerivedData::FBuildKey PublishedKey;
		if (!FindDdcKey(Name, PublishedKey))
		{
			return;
		}
		if (State->MissRebuiltKey != UE::DerivedData::FBuildKey::Empty && State->MissRebuiltKey == PublishedKey)
		{
			UE_LOGF(LogRenderResourceFramework, Error, "'%ls': the cache lost the payload it rebuilt after a miss; the resource is unavailable until its next edit.", *Asset->GetPathName());
			return;
		}
		FBuildInput Input = MakeBuildInput(*Source, nullptr);
		if (!Input.Definition || Input.Definition.Get().GetKey() != PublishedKey)
		{
			// The source moved on without a publish, as an interactive edit does; the request that publishes its final value must build even if it ends on the published definition.
			State->LastBuildKey = UE::DerivedData::FBuildKey::Empty;
			return;
		}
		UE_LOGF(LogRenderResourceFramework, Display, "'%ls': the cache no longer holds its payload; building it again.", *Asset->GetPathName());
		State->MissRebuildSerial = StartEditorRequest(*Asset, *State, MoveTemp(Input), true);
	}

	uint64 FAssetBuild::StartEditorRequest(URenderResourceAsset& Asset, FEditorState& State, FBuildInput&& Input, bool bSkipCacheQuery)
	{
		const FRenderResourceHandle Handle = Asset.GetRenderResourceHandle();
		const uint64 Serial = ++NextEditorSerial;
		State.Serial = Serial;
		State.LastName = Handle;
		State.LastBuildKey = Input.Definition.Get().GetKey();

		FCreationParams Params;
		Params.Handle = Handle;
		Params.SourcePath = Asset.GetHandleSourcePath();
		Params.Definition = MoveTemp(Input.Definition);
		Params.bSkipCacheQuery = bSkipCacheQuery;

		TWeakObjectPtr<URenderResourceAsset> WeakAsset(&Asset);
		TWeakPtr<bool, ESPMode::ThreadSafe> WeakLiveness = LivenessToken;
		FetchOrBuildAsync(MoveTemp(Params),
			[this, WeakLiveness, WeakAsset, Serial](const FCreationResult& Result)
			{
				AsyncTask(ENamedThreads::GameThread, [this, WeakLiveness, WeakAsset, Serial, Result]()
					{
						// This object is destroyed on the game thread as well, so a live token means a live object for this whole call.
						if (WeakLiveness.IsValid())
						{
							OnEditorRequestComplete(WeakAsset, Serial, Result);
						}
					});
			});
		return Serial;
	}

	void FAssetBuild::OnEditorRequestComplete(TWeakObjectPtr<URenderResourceAsset> WeakAsset, uint64 Serial, const FCreationResult& Result)
	{
		URenderResourceAsset* Asset = WeakAsset.Get();
		if (Asset == nullptr)
		{
			return;
		}
		FEditorState* State = EditorStates.Find(Asset);
		if (State == nullptr || State->Serial != Serial)
		{
			return;
		}
		// A build of a definition the name no longer has: the name was published again since, and that one's build publishes.
		UE::DerivedData::FBuildKey PublishedKey;
		if (!FindDdcKey(State->LastName, PublishedKey) || PublishedKey != State->LastBuildKey)
		{
			UE_LOGF(LogRenderResourceFramework, Verbose, "Dropped a stale build of '%ls'.", *Asset->GetPathName());
			return;
		}
		if (!Result.bSucceeded)
		{
			// Real definition keys are never empty, so the next edit is never deduped.
			State->LastBuildKey = UE::DerivedData::FBuildKey::Empty;
			UE_LOGF(LogRenderResourceFramework, Warning, "Build failed for '%ls'; its name has no payload, so renderers draw the bounds hint until a build succeeds.", *Asset->GetPathName());
			return;
		}

		State->MissRebuiltKey = Serial == State->MissRebuildSerial ? PublishedKey : UE::DerivedData::FBuildKey::Empty;

		// The notice goes ahead of what the broadcast's subscribers send in response.
		bool bLocationChanged = false;
		SetLocation(State->LastName, PublishedKey, FNameLocation { Result.Location, Result.PayloadHash, Result.PayloadSize }, bLocationChanged);
		if (bLocationChanged)
		{
			NotifyChanged(MakeArrayView(&State->LastName, 1));
		}
		Asset->Changed.Broadcast(ERenderResourceAssetChange::Built);
	}

	FAssetBuild::FPlatformState& FAssetBuild::FindOrBeginCache(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform)
	{
		check(IsInGameThread());

		FPlatformState& State = PlatformStates.FindOrAdd(&Asset).FindOrAdd(TargetPlatform);
		if (State.bBegun)
		{
			return State;
		}
		State.bBegun = true;

		const IRenderResourceSource* Source = Asset.GetSource();
		if (Source == nullptr)
		{
			return State;
		}

		FBuildInput Input = MakeBuildInput(*Source, TargetPlatform);
		if (Input.Definition)
		{
			State.BuildFunctionName = Input.Definition.Get().GetFunction();
		}

		State.Definition = MoveTemp(Input.Definition);
		State.Request = StartPlatformRequest(Asset, State, TargetPlatform, false);
		return State;
	}

	TSharedRef<FCreationRequest> FAssetBuild::StartPlatformRequest(URenderResourceAsset& Asset, const FPlatformState& State, const ITargetPlatform* TargetPlatform, bool bSkipCacheQuery)
	{
		// No name: cooked output does not use the editor name.
		FCreationParams Params;
		Params.SourcePath = Asset.GetHandleSourcePath();
		Params.Definition = State.Definition;
		Params.TargetPlatform = TargetPlatform;
		Params.bSkipCacheQuery = bSkipCacheQuery;
		return FetchOrBuildAsync(MoveTemp(Params), nullptr);
	}

	void FAssetBuild::BeginCache(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform)
	{
		FindOrBeginCache(Asset, TargetPlatform);
	}

	/** Starts reading the whole payload of a build's cache record into Fetch, which must outlive the read. */
	static void StartPayloadFetch(FPayloadFetch& Fetch, const FSharedString& Name, const FPayloadLocation& Location)
	{
		using namespace UE::DerivedData;

		FCacheRecordPolicyBuilder Policy(ECachePolicy::None | ECachePolicy::SkipMeta);
		Policy.AddValuePolicy(Location.PayloadValueId, ECachePolicy::Default);

		FCacheGetRequest Request;
		Request.Name = Name;
		Request.Key = Location.RecordKey;
		Request.Policy = Policy.Build();

		const FValueId PayloadValueId = Location.PayloadValueId;
		GetCache().Get(MakeArrayView(&Request, 1), Fetch.Owner, [&Fetch, PayloadValueId](FCacheGetResponse&& Response)
			{
				if (Response.Status == EStatus::Ok)
				{
					Fetch.Payload = Response.Record.GetValue(PayloadValueId).GetData();
				}
				Fetch.bComplete.store(true, std::memory_order_release);
			});
	}

	bool FAssetBuild::IsCached(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform)
	{
		FPlatformState& State = FindOrBeginCache(Asset, TargetPlatform);
		if (State.CookedPayload || !State.Request.IsValid())
		{
			return true;
		}
		if (!State.Request->IsComplete())
		{
			return false;
		}
		if (!State.Request->GetResult().bSucceeded)
		{
			return true;
		}
		if (!State.PayloadFetch.IsValid())
		{
			State.PayloadFetch = MakeUnique<FPayloadFetch>(UE::DerivedData::EPriority::Normal);
			StartPayloadFetch(*State.PayloadFetch, FSharedString(Asset.GetHandleSourcePath()), State.Request->GetResult().Location);
		}
		return State.PayloadFetch->IsComplete();
	}

	const FCreationResult* FAssetBuild::GetCookedResult(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform)
	{
		FPlatformState& State = FindOrBeginCache(Asset, TargetPlatform);
		if (State.Request.IsValid())
		{
			State.Request->Wait();
		}

		// Not the editor handle: an asset whose editor name another asset's path owns still cooks, since the cook does not use the name.
		const bool bSucceeded = State.Request.IsValid() && State.Request->GetResult().bSucceeded;
		const bool bCookable = bSucceeded && Asset.HasEditorName() && Asset.GetPackage() != GetTransientPackage();
		if (!bCookable)
		{
			if (!State.bLoggedFailure)
			{
				State.bLoggedFailure = true;
				UE_LOGF(LogRenderResourceFramework, Error, "'%ls' has no render resource for %ls; it cooks an invalid handle and draws only its bounds hint.",
					*Asset.GetPathName(), TargetPlatform ? *TargetPlatform->PlatformName() : TEXT("the editor"));
			}
			return nullptr;
		}
		return &State.Request->GetResult();
	}

	/** The whole payload of a build's cache record, waited for. Null when no cache store holds it. */
	static FCompressedBuffer ReadPayloadBlocking(const FSharedString& Name, const FPayloadLocation& Location)
	{
		FPayloadFetch Fetch(UE::DerivedData::EPriority::Blocking);
		StartPayloadFetch(Fetch, Name, Location);
		Fetch.Owner.Wait();
		return MoveTemp(Fetch.Payload);
	}

	/** The payload PayloadFetch read, waited for, or read now when no fetch was started; releases the fetch. Null when no cache store holds it. */
	static FCompressedBuffer TakeFetchedPayload(TUniquePtr<FPayloadFetch>& PayloadFetch, const FSharedString& Name, const FPayloadLocation& Location)
	{
		if (!PayloadFetch.IsValid())
		{
			return ReadPayloadBlocking(Name, Location);
		}
		PayloadFetch->Owner.SetPriority(UE::DerivedData::EPriority::Blocking);
		PayloadFetch->Owner.Wait();
		FCompressedBuffer Payload = MoveTemp(PayloadFetch->Payload);
		PayloadFetch.Reset();
		return Payload;
	}

	UE::FDerivedData FAssetBuild::GetCookedPayload(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform)
	{
		FPlatformState& State = FindOrBeginCache(Asset, TargetPlatform);
		if (State.CookedPayload)
		{
			return State.CookedPayload;
		}

		const FCreationResult* Result = GetCookedResult(Asset, TargetPlatform);
		if (Result == nullptr)
		{
			return UE::FDerivedData();
		}

		const FSharedString Name(Asset.GetHandleSourcePath());
		FCompressedBuffer Payload = TakeFetchedPayload(State.PayloadFetch, Name, Result->Location);
		if (Payload.IsNull())
		{
			UE_LOGF(LogRenderResourceFramework, Display, "'%ls': the cache no longer holds its payload; building it again.", *Asset.GetPathName());
			State.Request = StartPlatformRequest(Asset, State, TargetPlatform, true);
			Result = GetCookedResult(Asset, TargetPlatform);
			if (Result == nullptr)
			{
				return UE::FDerivedData();
			}
			Payload = Result->Payload.IsNull() ? ReadPayloadBlocking(Name, Result->Location) : Result->Payload;
			if (Payload.IsNull())
			{
				UE_LOGF(LogRenderResourceFramework, Error, "'%ls': the cache lost the payload it rebuilt after a miss; it cooks an invalid handle and draws only its bounds hint.", *Asset.GetPathName());
				State.Request.Reset();
				State.bLoggedFailure = true;
				return UE::FDerivedData();
			}
		}

		// TODO: Hand the save a reference to the build, which could build the payload again itself, once FDerivedData can hold one.
		State.CookedPayload = UE::FDerivedData(Name, Payload);
		return State.CookedPayload;
	}

	void FAssetBuild::AddCookDependencies(URenderResourceAsset& Asset, UE::Cook::FCookEventContext& Context)
	{
		check(IsInGameThread());
		const ITargetPlatform* TargetPlatform = Context.GetTargetPlatform();
		FUtf8SharedString BuildFunctionName;
		const TMap<const ITargetPlatform*, FPlatformState>* AssetStates = PlatformStates.Find(&Asset);
		const FPlatformState* State = AssetStates != nullptr ? AssetStates->Find(TargetPlatform) : nullptr;
		if (State != nullptr && State->bBegun)
		{
			BuildFunctionName = State->BuildFunctionName;
		}
		else if (const IRenderResourceSource* Source = Asset.GetSource())
		{
			// Gathering dependencies does not start the build: only a save of the asset needs it.
			const FBuildInput Input = MakeBuildInput(*Source, TargetPlatform);
			if (Input.Definition)
			{
				BuildFunctionName = Input.Definition.Get().GetFunction();
			}
		}
		if (!BuildFunctionName.IsEmpty())
		{
			FCbWriter Writer;
			Writer << BuildFunctionCookDependencyVersion;
			Writer.AddString(BuildFunctionName.ToView());
			Context.AddLoadBuildDependency(UE::Cook::FCookDependency::Function(UE_COOK_DEPENDENCY_FUNCTION_CALL(RenderResourceBuildFunction), Writer.Save()));
		}
	}

	void FAssetBuild::ClearCache(URenderResourceAsset& Asset)
	{
		check(IsInGameThread());
		PlatformStates.Remove(&Asset);
	}

	void FAssetBuild::ClearCache(URenderResourceAsset& Asset, const ITargetPlatform* TargetPlatform)
	{
		check(IsInGameThread());
		TMap<const ITargetPlatform*, FPlatformState>* AssetStates = PlatformStates.Find(&Asset);
		if (AssetStates == nullptr)
		{
			return;
		}
		AssetStates->Remove(TargetPlatform);
		if (AssetStates->IsEmpty())
		{
			PlatformStates.Remove(&Asset);
		}
	}
}

#endif
