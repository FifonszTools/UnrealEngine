// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VirtualizationDDCBackend.h"

#include "CoreGlobals.h"
#include "DerivedDataCache.h"
#include "DerivedDataCacheInterface.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataConfig.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataValue.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreMisc.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"

namespace UE::Virtualization
{

/** Utility function to help convert from UE::Virtualization::FIoHash to UE::DerivedData::FValueId */
static UE::DerivedData::FValueId ToDerivedDataValueId(const FIoHash& Id)
{
	return UE::DerivedData::FValueId::FromHash(Id);
}

FDDCBackend::FDDCBackend(FStringView ProjectName, FStringView ConfigName, FStringView InDebugName)
	: IVirtualizationBackend(ConfigName, InDebugName, EOperations::Push | EOperations::Pull)
	, BucketName(TEXT("BulkData"))
	, TransferPolicy(UE::DerivedData::ECachePolicy::None)
	, QueryPolicy(UE::DerivedData::ECachePolicy::None)
{
	
}

FDDCBackend::~FDDCBackend()
{
	if (DedicatedCache.IsValid())
	{
		DedicatedCache->SetShuttingDown();
		DedicatedCache->WaitForIdle();
	}
}

bool FDDCBackend::Initialize(const FString& ConfigEntry)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Initialize::Initialize);
	
	FString BucketNameIniFile;
	if(FParse::Value(*ConfigEntry, TEXT("Bucket="), BucketNameIniFile))
	{
		BucketName = BucketNameIniFile;
	}

	bool bAllowLocal = true;
	FParse::Bool(*ConfigEntry, TEXT("LocalStorage="), bAllowLocal);
	
	bool bAllowRemote = true;
	FParse::Bool(*ConfigEntry, TEXT("RemoteStorage="), bAllowRemote);

	UE_LOGF(LogVirtualization, Log, "[%ls] Bucket set to '%ls", *GetDebugName(), *BucketName);
	UE_LOGF(LogVirtualization, Log, "[%ls] Use of local storage set to '%ls", *GetDebugName(), bAllowLocal ? TEXT("true") : TEXT("false"));
	UE_LOGF(LogVirtualization, Log, "[%ls] Use of remote storage set to '%ls", *GetDebugName(), bAllowRemote ? TEXT("true") : TEXT("false"));

	if (!bAllowLocal && !bAllowRemote)
	{
		UE_LOGF(LogVirtualization, Error, "[%ls] LocalStorage and RemoteStorage cannot both be disabled", *GetDebugName());
		return false;
	}

	if (bAllowLocal)
	{
		TransferPolicy |= UE::DerivedData::ECachePolicy::Local;
		QueryPolicy |= UE::DerivedData::ECachePolicy::QueryLocal;
	}

	if (bAllowRemote)
	{
		TransferPolicy |= UE::DerivedData::ECachePolicy::Remote;
		QueryPolicy |= UE::DerivedData::ECachePolicy::QueryRemote;
	}

	Bucket = UE::DerivedData::FCacheBucket(BucketName);

	InitializeCache(ConfigEntry);

	return true;	
}

void FDDCBackend::InitializeCache(const FString& ConfigEntry)
{
	FString GraphNameOrConfig;
	FParse::Value(*ConfigEntry, TEXT("Graph="), GraphNameOrConfig);

	FString ReuseGlobalGraphsValue;
	FParse::Value(*ConfigEntry, TEXT("ReuseGlobalGraphs="), ReuseGlobalGraphsValue);

	TArray<FString> ReuseGlobalGraphs;
	ReuseGlobalGraphsValue.ParseIntoArray(ReuseGlobalGraphs, TEXT(","));
	for (FString& GraphName : ReuseGlobalGraphs)
	{
		GraphName.TrimStartAndEndInline();
	}

	// Inline graph configs contain separators so the whole value is read up to the next whitespace.
	const TCHAR* CmdLine = FCommandLine::Get();
	FString CmdLineGraphNameOrConfig;
	if (FParse::Value(CmdLine, TEXT("-VADDCGraph="), CmdLineGraphNameOrConfig, /*bShouldStopOnSeparator*/ false))
	{
		UE_LOGF(LogVirtualization, Display, "[%ls] DDC graph overridden from the cmdline: '%ls'", *GetDebugName(), *CmdLineGraphNameOrConfig);
		GraphNameOrConfig = MoveTemp(CmdLineGraphNameOrConfig);

		// A graph chosen on the command line is always used, whichever graph the global cache was created from.
		ReuseGlobalGraphs.Reset();
	}

	if (GraphNameOrConfig.IsEmpty())
	{
		UE_LOGF(LogVirtualization, Log, "[%ls] No DDC graph set, using the global DDC cache", *GetDebugName());
		return;
	}

	// Inline configs are never treated as matching the global graph, even if their content is the same, because
	// the global graph name does not show the inline store settings that can make two graphs behave differently.
	const bool bIsInlineConfig = GraphNameOrConfig.StartsWith(TEXT("("));

	// Off the main thread we must not create the global cache, so only a cache that already exists is checked.
	const bool bIsOnMainThread = IsInGameThread();
	FDerivedDataCacheInterface* GlobalCache = bIsOnMainThread ? GetDerivedDataCache() : TryGetDerivedDataCache();

	if (!bIsInlineConfig && GlobalCache != nullptr && GraphNameOrConfig.Equals(GlobalCache->GetGraphName(), ESearchCase::IgnoreCase))
	{
		UE_LOGF(LogVirtualization, Display, "[%ls] DDC graph '%ls' is shared with the global DDC cache", *GetDebugName(), *GraphNameOrConfig);
		return;
	}

	if (GlobalCache != nullptr && !ReuseGlobalGraphs.IsEmpty())
	{
		const FString GlobalGraphName = GlobalCache->GetGraphName();
		const bool bReuseGlobalGraph = ReuseGlobalGraphs.ContainsByPredicate([&GlobalGraphName](const FString& GraphName)
			{
				return GraphName.Equals(GlobalGraphName, ESearchCase::IgnoreCase);
			});

		if (bReuseGlobalGraph)
		{
			UE_LOGF(LogVirtualization, Display, "[%ls] Global DDC graph '%ls' is in ReuseGlobalGraphs, using the global DDC cache instead of DDC graph '%ls'",
				*GetDebugName(), *GlobalGraphName, *GraphNameOrConfig);
			return;
		}
	}

	// UE::DerivedData::CreateCache must be called from the main thread once the config system is ready.
	if (!bIsOnMainThread)
	{
		UE_LOGF(LogVirtualization, Warning, "[%ls] DDC graph '%ls' was not created because the backend was not initialized on the main thread, falling back to the global DDC cache",
			*GetDebugName(), *GraphNameOrConfig);
		return;
	}

	if (GlobalCache == nullptr || GConfig == nullptr || !GConfig->IsReadyForUse())
	{
		UE_LOGF(LogVirtualization, Warning, "[%ls] DDC graph '%ls' was not created because the DDC is not available, falling back to the global DDC cache",
			*GetDebugName(), *GraphNameOrConfig);
		return;
	}

	if (!bIsInlineConfig)
	{
		TStringBuilder<256> GraphConfig;
		if (!UE::DerivedData::TryFindCacheGraphConfig(GraphNameOrConfig, GraphConfig))
		{
			UE_LOGF(LogVirtualization, Warning, "[%ls] DDC graph '%ls' was not created because it is not in [DerivedDataCacheGraphs], falling back to the global DDC cache",
				*GetDebugName(), *GraphNameOrConfig);
			return;
		}
	}

	DedicatedCache.Reset(UE::DerivedData::CreateCache(GraphNameOrConfig));

	if (DedicatedCache.IsValid())
	{
		UE_LOGF(LogVirtualization, Display, "[%ls] Created dedicated DDC graph '%ls'", *GetDebugName(), *GraphNameOrConfig);
	}
	else
	{
		UE_LOGF(LogVirtualization, Warning, "[%ls] DDC graph '%ls' failed to create, falling back to the global DDC cache",
			*GetDebugName(), *GraphNameOrConfig);
	}
}

UE::DerivedData::ICache& FDDCBackend::GetCache() const
{
	if (DedicatedCache.IsValid())
	{
		return *DedicatedCache;
	}

	return UE::DerivedData::GetCache();
}

IVirtualizationBackend::EConnectionStatus FDDCBackend::OnConnect()
{
	return IVirtualizationBackend::EConnectionStatus::Connected;
}

bool FDDCBackend::PushData(TArrayView<FPushRequest> Requests, EPushFlags Flags)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FDDCBackend::PushData);

	UE::DerivedData::ICache& Cache = GetCache();

	UE::DerivedData::FRequestOwner Owner(UE::DerivedData::EPriority::Normal);

	bool bWasSuccess = true;

	const bool bEnableExistenceCheck = !EnumHasAllFlags(Flags, EPushFlags::Force);

	// TODO: We tend not to memory bloat too much on large batches as the requests complete quite quickly
	// however we might want to consider adding better control on how much total memory we can dedicate to
	// loading payloads before we wait for requests to complete?
	for (FPushRequest& Request : Requests)
	{
		if (bEnableExistenceCheck && DoesPayloadExist(Request.GetIdentifier()))
		{
			Request.SetResult(FPushResult::GetAsAlreadyExists());
		}
		else
		{
			UE::DerivedData::FRequestBarrier Barrier(Owner);

			UE::DerivedData::FCacheKey Key;
			Key.Bucket = Bucket;
			Key.Hash = Request.GetIdentifier();

			UE::DerivedData::FValue DerivedDataValue(Request.GetPayload());
			check(DerivedDataValue.GetRawHash() == Request.GetIdentifier());

			UE::DerivedData::FCacheRecordBuilder RecordBuilder(Key);
			RecordBuilder.AddValue(ToDerivedDataValueId(Request.GetIdentifier()), DerivedDataValue);

			auto Callback = [&Request, &bWasSuccess](UE::DerivedData::FCachePutResponse&& Response)
			{
				if (Response.Status == UE::DerivedData::EStatus::Ok)
				{
					Request.SetResult(FPushResult::GetAsPushed());
				}
				else
				{
					Request.SetResult(FPushResult::GetAsError());
					bWasSuccess = false;
				}
			};

			// TODO: Improve the name when we start passing more context to this function
			Cache.Put({ {{TEXT("Mirage")}, RecordBuilder.Build(), TransferPolicy} }, Owner, MoveTemp(Callback));
		}
	}

	Owner.Wait();

	return bWasSuccess;
}

bool FDDCBackend::PullData(TArrayView<FPullRequest> Requests, EPullFlags Flags, FText& OutErrors)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FDDCBackend::PullData);

	UE::DerivedData::ICache& Cache = GetCache();

	UE::DerivedData::FRequestOwner Owner(UE::DerivedData::EPriority::Normal);

	for (FPullRequest& Request : Requests)
	{
		UE::DerivedData::FRequestBarrier Barrier(Owner);

		UE::DerivedData::FCacheKey Key;
		Key.Bucket = Bucket;
		Key.Hash = Request.GetIdentifier();

		auto Callback = [&Request](UE::DerivedData::FCacheGetResponse&& Response)
		{
			if (Response.Status == UE::DerivedData::EStatus::Ok)
			{
				UE::DerivedData::FValueId ValueId = ToDerivedDataValueId(Request.GetIdentifier());
				Request.SetPayload(Response.Record.GetValue(ValueId).GetData());
			}
		};

		// TODO: Improve the name when we start passing more context to this function
		Cache.Get({ {{TEXT("Mirage")}, Key, TransferPolicy} }, Owner, MoveTemp(Callback));
	}

	Owner.Wait();

	return true;
}

bool FDDCBackend::DoesPayloadExist(const FIoHash& Id)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FDDCBackend::DoesPayloadExist);

	UE::DerivedData::ICache& Cache = GetCache();

	UE::DerivedData::FCacheKey Key;
	Key.Bucket = Bucket;
	Key.Hash = Id;

	UE::DerivedData::FRequestOwner Owner(UE::DerivedData::EPriority::Blocking);
	
	UE::DerivedData::EStatus ResultStatus;
	auto Callback = [&ResultStatus](UE::DerivedData::FCacheGetResponse&& Response)
	{
		ResultStatus = Response.Status;
	};

	// TODO: Improve the name when we start passing more context to this function
	Cache.Get({{{TEXT("Mirage")}, Key, QueryPolicy | UE::DerivedData::ECachePolicy::SkipData}}, Owner, MoveTemp(Callback));

	Owner.Wait();

	return ResultStatus == UE::DerivedData::EStatus::Ok;
}

UE_REGISTER_VIRTUALIZATION_BACKEND_FACTORY(FDDCBackend, DDCBackend);
} // namespace UE::Virtualization