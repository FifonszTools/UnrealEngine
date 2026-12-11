// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ZenStoreHttpClient.h"

#include "Algo/BinarySearch.h"
#include "Algo/IsSorted.h"
#include "Algo/Sort.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "HAL/FileManager.h"

#if PLATFORM_DESKTOP

#include "Async/Async.h"
#include "Dom/JsonObject.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Http/HttpClient.h"
#include "IO/IoHash.h"
#include "Memory/MemoryView.h"
#include "Memory/SharedBuffer.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Misc/SecureHash.h"
#include "Misc/StringBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/BufferArchive.h"
#include "Serialization/CompactBinaryValidation.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/LargeMemoryWriter.h"
#include "Tasks/Task.h"
#include "ZenAsyncCbPackageReceiver.h"
#include "ZenCbPackageReceiver.h"
#include "ZenSerialization.h"
#include "ZenServerHttp.h"

DEFINE_LOG_CATEGORY_STATIC(LogZenStore, Log, All);

namespace UE
{
namespace Zen::Internal
{
struct FZenHttpClientState
{
	THttpUniquePtr<IHttpConnectionPool> ConnectionPool;
	TUniquePtr<FHttpRequestQueue> RequestQueue;
};
}

const uint32 FZenStoreHttpClient::PoolEntryCount = 32;

std::atomic<uint32> FZenStoreHttpClient::FSaltGenerator::GOpCounter(0);

FZenStoreHttpClient::FSaltGenerator::FSaltGenerator()
	: SaltBase(FGenericPlatformProcess::GetCurrentProcessId() + 0x9e3779b9u)
{
}

FZenStoreHttpClient::FZenStoreHttpClient()
{
	InitCommon();
}

FZenStoreHttpClient::FZenStoreHttpClient(FStringView HostName, uint16 Port)
: ZenService(HostName.IsEmpty() ? FStringView() : *WriteToString<64>(TEXT("http://"), HostName, TEXT(":"), Port))
{
	InitCommon();
}

FZenStoreHttpClient::FZenStoreHttpClient(UE::Zen::FServiceSettings&& InSettings)
: ZenService(MoveTemp(InSettings))
{
	InitCommon();
}

FZenStoreHttpClient::~FZenStoreHttpClient()
{
}

void
FZenStoreHttpClient::InitCommon()
{
	RequestPool = MakeUnique<Zen::FZenHttpRequestPool>(ZenService.GetInstance().GetEndpoint(), PoolEntryCount);
	ClientState = MakeUnique<Zen::Internal::FZenHttpClientState>();

	const uint32 MaxConnections = uint32(FMath::Clamp(FPlatformMisc::NumberOfCoresIncludingHyperthreads(), 8, 64));
	constexpr uint32 RequestPoolSize = 128;
	constexpr uint32 RequestPoolOverflowSize = 128;

	FHttpConnectionPoolParams ConnectionPoolParams;
	ConnectionPoolParams.MaxConnections = MaxConnections;
	ConnectionPoolParams.MinConnections = MaxConnections;
	ClientState->ConnectionPool = IHttpManager::Get().CreateConnectionPool(ConnectionPoolParams);

	FHttpClientParams ClientParams;
	ClientParams.MaxRequests = RequestPoolSize + RequestPoolOverflowSize;
	ClientParams.MinRequests = RequestPoolSize;
	ClientParams.LowSpeedLimit = 1;
	ClientParams.LowSpeedTime = 25;
	ClientParams.bBypassProxy = true;
	ClientState->RequestQueue = MakeUnique<FHttpRequestQueue>(*ClientState->ConnectionPool, ClientParams);
}

bool
FZenStoreHttpClient::TryCreateProject(FStringView InProjectId,
	FStringView InParentProjectId,
	FStringView InOplogId,
	FStringView ServerRoot,
	FStringView EngineRoot,
	FStringView ProjectRoot,
	FStringView ProjectFilePath)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_Initialize);

	UE_LOGF(LogZenStore, Display, "Establishing oplog '%ls/%ls'", *FString(InProjectId), *FString(InOplogId));

	// Establish project

	{
		// Create the connection request with no logging of errors; our caller will handle logging the connection error
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);

		TStringBuilder<128> ProjectUri;
		ProjectUri << "/prj/" << InProjectId;
		TArray64<uint8> GetBuffer;

		// TODO: how to handle failure here? This is probably the most likely point of failure
		// if the service is not up or not responding

		if (Download(*Request, ProjectUri, &GetBuffer, Zen::EContentType::CbObject) && Request->GetResponseCode() == 200)
		{
			UE_LOGF(LogZenStore, Display, "Zen project '%ls' already exists", *FString(InProjectId));
			bConnectionSucceeded = true;
		}
		else
		{
			Request->Reset();

			FCbWriter ProjInfo;
			ProjInfo.BeginObject();
			ProjInfo << "id" << InProjectId;
			if (!InParentProjectId.IsEmpty())
			{
				ProjInfo << "parentid" << InParentProjectId;
			}
			ProjInfo << "root" << ServerRoot;
			ProjInfo << "engine" << EngineRoot;
			ProjInfo << "project" << ProjectRoot;
			ProjInfo << "projectfile" << ProjectFilePath;
			ProjInfo.EndObject();

			if (!Post(*Request, ProjectUri, ProjInfo.Save().AsObject()))
			{
				UE_LOGF(LogZenStore, Warning, "Zen project '%ls' creation FAILED: %ls", *FString(InProjectId), *Request->GetDetailedResultString(ProjectUri));
				bConnectionSucceeded = false;

				// TODO: how to recover / handle this?
			}
			else
			{
				const int ResponseCode = Request->GetResponseCode();
				if (ResponseCode == 201)
				{
					UE_LOGF(LogZenStore, Display, "Zen project '%ls' created", *FString(InProjectId));
					bConnectionSucceeded = true;
				}
				else if (200 <= ResponseCode && ResponseCode < 300)
				{
					UE_LOGF(LogZenStore, Warning, "Zen project '%ls' creation returned success but unexpected result: %ls", *FString(InProjectId), *Request->GetDetailedResultString(ProjectUri));
					bConnectionSucceeded = true;
				}
				else
				{
					UE_LOGF(LogZenStore, Warning, "Zen project '%ls' creation FAILED: %ls", *FString(InProjectId), *Request->GetDetailedResultString(ProjectUri));
					bConnectionSucceeded = false;
				}
			}
		}
	}

	SetOplogPaths(InProjectId, InOplogId);

	bAllowRead = true;
	bAllowEdit = true;

	return bConnectionSucceeded;
}

void FZenStoreHttpClient::SetOplogPaths(FStringView InProjectId, FStringView InOplogId)
{
	ProjectPath = WriteToString<128>("/prj/", InProjectId);
	OplogPath = WriteToString<128>("/prj/", InProjectId, "/oplog/", InOplogId);
	OplogRpcPath = WriteToAnsiString<128>("/prj/", InProjectId, "/oplog/", InOplogId, "/rpc");
	OplogNewEntryPath = WriteToString<128>("/prj/", InProjectId, "/oplog/", InOplogId, "/new");
	OplogPrepNewEntryPath = WriteToString<128>("/prj/", InProjectId, "/oplog/", InOplogId, "/prep");
}

bool FZenStoreHttpClient::TryOpenOplog(FStringView InProjectId, FStringView InOplogId)
{
	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
	if (!TryReadOplogInfo(*Request, InProjectId, InOplogId, false /* bLogFailure */))
	{
		return false;
	}

	SetOplogPaths(InProjectId, InOplogId);
	bConnectionSucceeded = true;
	bAllowRead = true;
	bAllowEdit = true;
	return true;
}

bool FZenStoreHttpClient::TryDeleteOplog(FStringView InProjectId, FStringView InOplogId)
{
	if (!IsConnected())
	{
		return false;
	}
	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);

	UE_LOGF(LogZenStore, Display, "Deleting oplog '%ls/%ls' if it exists", *FString(InProjectId), *FString(InOplogId));
	bool Success = Delete(*Request, OplogPath);
	if (!Success && Request->GetResponseCode() != 404)
	{
		UE_LOGF(LogZenStore, Warning, "Deleting oplog FAILED: %ls", *Request->GetDetailedResultString(OplogPath));
	}
	return Success;
}

bool FZenStoreHttpClient::TryCreateOplog(FStringView InProjectId, FStringView InOplogId, FStringView InOplogLifetimeMarkerPath)
{
	if (!IsConnected())
	{
		return false;
	}

	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);

	if (TryReadOplogInfo(*Request, InProjectId, InOplogId, false /* bLogFailure */))
	{
		UE_LOGF(LogZenStore, Display, "Zen oplog '%ls/%ls' already exists", *FString(InProjectId), *FString(InOplogId));
	}
	else
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.AddString("gcpath", InOplogLifetimeMarkerPath);
		Writer.EndObject();

		FCbFieldIterator OplogCreateInfo = Writer.Save();

		// Address the same oplog the existence probe above addressed.
		TStringBuilder<256> OplogUri;
		OplogUri << "/prj/" << InProjectId << "/oplog/" << InOplogId;

		Request->Reset();

		if (!Post(*Request, OplogUri, OplogCreateInfo.AsObjectView()))
		{
			UE_LOGF(LogZenStore, Warning, "Zen oplog '%ls/%ls' creation FAILED: %ls", *FString(InProjectId), *FString(InOplogId), *Request->GetDetailedResultString(OplogUri));
			// Demote the connection status back to not connected
			bConnectionSucceeded = false;
			return false;
		}
		else
		{
			const int ResponseCode = Request->GetResponseCode();
			if (ResponseCode == 201)
			{
				UE_LOGF(LogZenStore, Display, "Zen oplog '%ls/%ls' created", *FString(InProjectId), *FString(InOplogId));
			}
			else if (200 <= ResponseCode && ResponseCode < 300)
			{
				UE_LOGF(LogZenStore, Warning, "Zen oplog '%ls/%ls' creation returned success but unexpected result: %ls", *FString(InProjectId), *FString(InOplogId), *Request->GetDetailedResultString(OplogUri));
			}
			else
			{
				UE_LOGF(LogZenStore, Warning, "Zen oplog '%ls/%ls' creation FAILED: %ls", *FString(InProjectId), *FString(InOplogId), *Request->GetDetailedResultString(OplogUri));
				// Demote the connection status back to not connected
				bConnectionSucceeded = false;
				return false;
			}
		}

		// Issue another GET to retrieve information
		if (!TryReadOplogInfo(*Request, InProjectId, InOplogId, true /* bLogFailure */))
		{
			bConnectionSucceeded = false;
			return false;
		}
	}

	return true;
}

bool FZenStoreHttpClient::TryReadOplogInfo(Zen::FZenHttpRequest& Request, FStringView InProjectId, FStringView InOplogId, bool bLogFailure)
{
	// Addressed by the caller's id, not OplogPath, so probe and group RPC agree on the member.
	TStringBuilder<256> Uri;
	Uri << "/prj/" << InProjectId << "/oplog/" << InOplogId;

	TArray64<uint8> GetBuffer;
	Request.Reset();
	if (Download(Request, Uri, &GetBuffer, Zen::EContentType::CbObject) && Request.GetResponseCode() == 200 &&
		GetBuffer.Num() > 0 && ValidateCompactBinary(MakeMemoryView(GetBuffer), ECbValidateMode::Default) == ECbValidateError::None &&
		FCbFieldView(GetBuffer.GetData()).IsObject())
	{
		FCbObjectView OplogInfo(GetBuffer.GetData());
		TempDirPath = FUTF8ToTCHAR(OplogInfo["tempdir"].AsString());
		return true;
	}

	if (bLogFailure)
	{
		UE_LOGF(LogZenStore, Warning, "Zen oplog '%ls/%ls' get FAILED: %ls", *FString(InProjectId), *FString(InOplogId), *Request.GetDetailedResultString(Uri));
	}
	return false;
}

bool FZenStoreHttpClient::TryCreateOplogShard(FStringView InProjectId, FStringView InBaseOplogId, FStringView InShardOplogId,
	FStringView InBaseOplogLifetimeMarkerPath, bool bCloneFromBase, bool bAllowCreate, bool* bOutIsGroupBase)
{
	if (bOutIsGroupBase)
	{
		*bOutIsGroupBase = false;
	}
	if (!IsConnected())
	{
		return false;
	}

	FString ErrorCode;
	FString ErrorDetail;
	FCbObject Response;

	// group.get answers existence and selection without touching the cached oplog info (TempDirPath).
	bool bShardExists = false;
	bool bShardIsSelectedBase = false;
	bool bShardAbandoned = false;
	int32 ResponseCode = OplogGroupRpc(InProjectId, InBaseOplogId, UTF8TEXTVIEW("group.get"), FStringView(), FUtf8StringView(),
		EGroupRpcRetry::AnyTransportError, Response, ErrorCode, ErrorDetail);
	if (ResponseCode >= 200 && ResponseCode < 300 && !Response)
	{
		// A success status without a decodable body says nothing about the group, so the state stays unknown.
		UE_LOGF(LogZenStore, Warning, "Zen oplog group '%ls/%ls' returned no readable state (HTTP %d), so the state of shard '%ls' is unknown",
			*FString(InProjectId), *FString(InBaseOplogId), ResponseCode, *FString(InShardOplogId));
		return false;
	}
	if (ResponseCode >= 200 && ResponseCode < 300)
	{
		TUtf8StringBuilder<128> ShardIdUtf8;
		ShardIdUtf8 << InShardOplogId;
		const FUtf8StringView ShardId = ShardIdUtf8.ToView();
		for (FCbFieldView Member : Response["members"])
		{
			if (Member["oplog"].AsString().Equals(ShardId, ESearchCase::CaseSensitive))
			{
				bShardExists = true;
				bShardAbandoned = Member["abandoned"].AsBool(false);
			}
		}
		// The base is the group name itself while no member has been selected.
		bShardIsSelectedBase = bShardExists && Response["base"].AsString().Equals(ShardId, ESearchCase::CaseSensitive);
	}
	else if (!(ResponseCode == 404 && ErrorCode == TEXT("group_not_found")))
	{
		UE_LOGF(LogZenStore, Warning, "Zen oplog group '%ls/%ls' could not be read, so the state of shard '%ls' is unknown (HTTP %d): %ls",
			*FString(InProjectId), *FString(InBaseOplogId), *FString(InShardOplogId), ResponseCode, *ErrorDetail);
		return false;
	}

	TStringBuilder<256> ShardUri;
	ShardUri << "/prj/" << InProjectId << "/oplog/" << InShardOplogId;

	if (!bAllowCreate)
	{
		if (!bShardExists)
		{
			UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' does not exist and this process is not allowed to create it",
				*FString(InProjectId), *FString(InShardOplogId));
			return false;
		}
		UE_LOGF(LogZenStore, Display, "Zen oplog shard '%ls/%ls' opened", *FString(InProjectId), *FString(InShardOplogId));
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
		return TryReadOplogInfo(*Request, InProjectId, InShardOplogId, true /* bLogFailure */);
	}

	if (bShardExists)
	{
		if (bShardAbandoned)
		{
			// An abandoned member is frozen and retired as soon as it stops being the group base, so writing into it fails
			// partway through a cook: it is dropped and established again below like any other previous shard of the id.
			UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' was abandoned by an earlier cook and is dropped before this cook establishes it; a shard id must not be reused after its shard is abandoned",
				*FString(InProjectId), *FString(InShardOplogId));
		}
		else if (bCloneFromBase && bShardIsSelectedBase)
		{
			// A clone of the base onto itself would be identical, so the shard is kept.
			UE_LOGF(LogZenStore, Display, "Zen oplog shard '%ls/%ls' is the selected base of group '%ls' and is reused as is",
				*FString(InProjectId), *FString(InShardOplogId), *FString(InBaseOplogId));
			UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
			if (!TryReadOplogInfo(*Request, InProjectId, InShardOplogId, true /* bLogFailure */))
			{
				return false;
			}
			if (bOutIsGroupBase)
			{
				*bOutIsGroupBase = true;
			}
			return true;
		}
		// The previous shard is dropped so the cook starts from the current base (or from nothing). Dropping the
		// selected base makes the group fall back to its legacy oplog until this cook selects again.
		{
			UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
			if (!(Delete(*Request, ShardUri) && IsDeleted(*Request)))
			{
				UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' already exists and could not be dropped: %ls",
					*FString(InProjectId), *FString(InShardOplogId), *Request->GetDetailedResultString(ShardUri));
				return false;
			}
		}
		UE_LOGF(LogZenStore, Display, "Zen oplog shard '%ls/%ls' already existed and was dropped", *FString(InProjectId), *FString(InShardOplogId));
	}

	// Resent only on connect failure: a resend after a lost reply would find the member and misattribute it.
	FUtf8StringView From = bCloneFromBase ? UTF8TEXTVIEW("base") : UTF8TEXTVIEW("none");
	ResponseCode = OplogGroupRpc(InProjectId, InBaseOplogId, UTF8TEXTVIEW("oplog.create"), InShardOplogId, From,
		EGroupRpcRetry::ConnectFailureOnly, Response, ErrorCode, ErrorDetail);
	if (bCloneFromBase && ResponseCode == 409 &&
		(ErrorCode == TEXT("base_unavailable") || ErrorCode == TEXT("source_is_branch") || ErrorCode == TEXT("metadata_conflict")))
	{
		// The base exists but cannot be cloned (it cannot be opened, is a branch, or its group metadata is inconsistent).
		// The shard starts empty instead, so the cooker finds no previous cook in it and runs a full build, whose shard
		// then replaces the unusable base when it is selected. A conflict that concerns the target fails the empty
		// create below in the same way and is reported there.
		UE_LOGF(LogZenStore, Warning, "Zen oplog group '%ls/%ls' has a base that cannot be cloned (%ls); shard '%ls' is created empty and this cook cannot be incremental",
			*FString(InProjectId), *FString(InBaseOplogId), *ErrorDetail, *FString(InShardOplogId));
		From = UTF8TEXTVIEW("none");
		ResponseCode = OplogGroupRpc(InProjectId, InBaseOplogId, UTF8TEXTVIEW("oplog.create"), InShardOplogId, From,
			EGroupRpcRetry::ConnectFailureOnly, Response, ErrorCode, ErrorDetail);
	}
	else if (bCloneFromBase && ResponseCode == 404 && ErrorCode == TEXT("base_not_found"))
	{
		// The legacy base is created empty first so this shard, like every later one, is a clone of the base.
		UE_LOGF(LogZenStore, Display, "Zen oplog group '%ls/%ls' has no base to clone; creating the base oplog empty first",
			*FString(InProjectId), *FString(InBaseOplogId));
		if (!TryCreateOplog(InProjectId, InBaseOplogId, InBaseOplogLifetimeMarkerPath))
		{
			UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' could not be established because base oplog '%ls' could not be created",
				*FString(InProjectId), *FString(InShardOplogId), *FString(InBaseOplogId));
			return false;
		}
		ResponseCode = OplogGroupRpc(InProjectId, InBaseOplogId, UTF8TEXTVIEW("oplog.create"), InShardOplogId, From,
			EGroupRpcRetry::ConnectFailureOnly, Response, ErrorCode, ErrorDetail);
		if ((ResponseCode == 404 && ErrorCode == TEXT("base_not_found")) || (ResponseCode == 409 && ErrorCode == TEXT("base_unavailable")))
		{
			UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' could not be established: base oplog '%ls' was created but cannot be cloned (%ls)",
				*FString(InProjectId), *FString(InShardOplogId), *FString(InBaseOplogId), *ErrorDetail);
			return false;
		}
	}

	// 201 = created here. 200 = created by another process since the group read, so this cook does not own it and must not use it.
	const bool bCreatedNow = ResponseCode == 201;
	if (ResponseCode <= 0 && ErrorCode == TEXT("connect_failed"))
	{
		UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' was not created because zenserver could not be reached: %ls",
			*FString(InProjectId), *FString(InShardOplogId), *ErrorDetail);
		return false;
	}
	if (ResponseCode <= 0)
	{
		// Ownership is unknown, so the shard is not claimed; if it exists, zenserver retires it when idle.
		UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' creation reply was lost (%ls); the shard may exist and is left to zenserver retention",
			*FString(InProjectId), *FString(InShardOplogId), *ErrorDetail);
		return false;
	}
	if (ResponseCode < 200 || ResponseCode >= 300)
	{
		UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' creation FAILED (HTTP %d): %ls",
			*FString(InProjectId), *FString(InShardOplogId), ResponseCode, *ErrorDetail);
		return false;
	}
	if (!bCreatedNow)
	{
		UE_LOGF(LogZenStore, Warning, "Zen oplog shard '%ls/%ls' was created by another process while this cook was establishing it",
			*FString(InProjectId), *FString(InShardOplogId));
		return false;
	}
	// The server names the member it actually cloned, which may be a previously selected shard rather than the legacy oplog.
	const FUtf8StringView ClonedSource = Response["source"].AsString();
	if (!Response)
	{
		UE_LOGF(LogZenStore, Display, "Zen oplog shard '%ls/%ls' created in group '%ls' (%ls requested; the reply body was not readable)",
			*FString(InProjectId), *FString(InShardOplogId), *FString(InBaseOplogId), bCloneFromBase ? TEXT("clone of base") : TEXT("empty"));
	}
	else if (ClonedSource.IsEmpty())
	{
		UE_LOGF(LogZenStore, Display, "Zen oplog shard '%ls/%ls' created empty in group '%ls'",
			*FString(InProjectId), *FString(InShardOplogId), *FString(InBaseOplogId));
	}
	else
	{
		UE_LOGF(LogZenStore, Display, "Zen oplog shard '%ls/%ls' created as a clone of '%ls' in group '%ls'",
			*FString(InProjectId), *FString(InShardOplogId), *WriteToString<128>(ClonedSource), *FString(InBaseOplogId));
	}
	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
	return TryReadOplogInfo(*Request, InProjectId, InShardOplogId, true /* bLogFailure */);
}

bool FZenStoreHttpClient::TrySetOplogGroupBase(FStringView InProjectId, FStringView InBaseOplogId, FStringView InShardOplogId)
{
	if (!IsConnected())
	{
		return false;
	}

	FString ErrorCode;
	FString ErrorDetail;
	FCbObject Response;
	const int32 ResponseCode = OplogGroupRpc(InProjectId, InBaseOplogId, UTF8TEXTVIEW("group.setbase"), InShardOplogId,
		FUtf8StringView(), EGroupRpcRetry::AnyTransportError, Response, ErrorCode, ErrorDetail);
	if (ResponseCode < 200 || ResponseCode >= 300)
	{
		UE_LOGF(LogZenStore, Warning, "Selecting zen oplog shard '%ls/%ls' as the base of group '%ls' FAILED (HTTP %d): %ls",
			*FString(InProjectId), *FString(InShardOplogId), *FString(InBaseOplogId), ResponseCode, *ErrorDetail);
		return false;
	}
	UE_LOGF(LogZenStore, Display, "Zen oplog shard '%ls/%ls' is now the base of group '%ls'",
		*FString(InProjectId), *FString(InShardOplogId), *FString(InBaseOplogId));
	return true;
}

bool FZenStoreHttpClient::TryClearOplogGroupBase(FStringView InProjectId, FStringView InGroupOplogId)
{
	if (!IsConnected())
	{
		return false;
	}

	FString ErrorCode;
	FString ErrorDetail;
	FCbObject Response;
	const int32 ResponseCode = OplogGroupRpc(InProjectId, InGroupOplogId, UTF8TEXTVIEW("group.setbase"), FStringView(),
		FUtf8StringView(), EGroupRpcRetry::AnyTransportError, Response, ErrorCode, ErrorDetail);
	if (ResponseCode >= 200 && ResponseCode < 300)
	{
		UE_LOGF(LogZenStore, Verbose, "Zen oplog group '%ls/%ls' has its legacy oplog as base again", *FString(InProjectId), *FString(InGroupOplogId));
		return true;
	}
	// Nothing was selected, so nothing needs clearing.
	if (IsNoGroupAnswer(ResponseCode, ErrorCode))
	{
		return true;
	}
	UE_LOGF(LogZenStore, Warning, "Selecting the legacy oplog as the base of zen oplog group '%ls/%ls' FAILED (HTTP %d): %ls",
		*FString(InProjectId), *FString(InGroupOplogId), ResponseCode, *ErrorDetail);
	return false;
}

bool FZenStoreHttpClient::TryGetOplogGroupBase(FStringView InProjectId, FStringView InGroupOplogId, FString& OutBaseOplogId)
{
	OutBaseOplogId = InGroupOplogId;
	if (!IsConnected())
	{
		return false;
	}

	FString ErrorCode;
	FString ErrorDetail;
	FCbObject Response;
	const int32 ResponseCode = OplogGroupRpc(InProjectId, InGroupOplogId, UTF8TEXTVIEW("group.get"), FStringView(), FUtf8StringView(),
		EGroupRpcRetry::AnyTransportError, Response, ErrorCode, ErrorDetail);
	// The base is the group name itself while no member is selected. A group that does not exist, or a server without
	// groups (which answers the RPC route with a 404), leaves the legacy oplog as the only thing to read.
	const FUtf8StringView Base = Response["base"].AsString();
	if (ResponseCode >= 200 && ResponseCode < 300 && !Base.IsEmpty())
	{
		OutBaseOplogId = FString(Base);
		return true;
	}
	if (IsNoGroupAnswer(ResponseCode, ErrorCode))
	{
		return true;
	}
	UE_LOGF(LogZenStore, Warning, "Zen oplog group '%ls/%ls' could not be read (HTTP %d): %ls",
		*FString(InProjectId), *FString(InGroupOplogId), ResponseCode, *ErrorDetail);
	return false;
}

int32 FZenStoreHttpClient::OplogGroupRpc(FStringView InProjectId, FStringView InGroupOplogId, FUtf8StringView Method, FStringView InOplogId,
	FUtf8StringView From, EGroupRpcRetry Retry, FCbObject& OutResponse, FString& OutErrorCode, FString& OutErrorDetail)
{
	OutResponse = FCbObject();
	OutErrorCode.Reset();
	OutErrorDetail.Reset();

	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);

	// The URL names the group, the member goes in params.oplog (omitted for group-wide methods). Parentheses are sent
	// unencoded because zenserver matches the raw path segment.
	TStringBuilder<256> RpcUri;
	RpcUri << "/prj/" << InProjectId << "/oplog/" << InGroupOplogId << "/rpc";

	FCbWriter Writer;
	Writer.BeginObject();
	Writer.AddString("method", Method);
	Writer.BeginObject("params");
	if (!InOplogId.IsEmpty())
	{
		Writer.AddString("oplog", InOplogId);
	}
	else if (Method.Equals(UTF8TEXTVIEW("group.setbase"), ESearchCase::CaseSensitive))
	{
		// A null target selects the group's legacy oplog again.
		Writer.AddNull("oplog");
	}
	if (!From.IsEmpty())
	{
		Writer.AddString("from", From);
	}
	Writer.EndObject();
	Writer.EndObject();
	FCbFieldIterator RpcRequest = Writer.Save();

	// No Accept header: these RPCs answer with a plain compact-binary object, not the package the helper would ask for.
	Zen::FZenHttpRequest::Result TransportResult = Request->PerformBlockingPost(RpcUri, RpcRequest.AsObjectView());
	bool bRetry = false;
	switch (Retry)
	{
	case EGroupRpcRetry::AnyTransportError:
		bRetry = ShouldRetry(*Request);
		break;
	case EGroupRpcRetry::ConnectFailureOnly:
		// The request was never applied in either case, so a resend cannot double-apply it.
		bRetry = (IsConnectFailure(*Request) || IsRoutingNotReady(*Request)) && TryRecover();
		break;
	}
	if (bRetry)
	{
		Request->Reset();
		TransportResult = Request->PerformBlockingPost(RpcUri, RpcRequest.AsObjectView());
	}

	// A transport failure reports 0 even when a status line arrived, so a truncated body never passes for an answer.
	const int32 ResponseCode = TransportResult == Zen::FZenHttpRequest::Result::Success ? Request->GetResponseCode() : 0;
	// Bodies are compact-binary objects ({oplog,group,source}, {group,base} or {error,message}); anything else,
	// including text from a zenserver without oplog groups, falls through to the generic request description.
	const TArray64<uint8>& ResponseBuffer = Request->GetResponseBuffer();
	if (ResponseBuffer.Num() > 0 &&
		ValidateCompactBinary(MakeMemoryView(ResponseBuffer), ECbValidateMode::Default) == ECbValidateError::None)
	{
		// Validation only proves the bytes form one well-formed field; a text body can still decode as a non-object field.
		FCbFieldView ResponseField(ResponseBuffer.GetData());
		if (ResponseField.IsObject())
		{
			OutResponse = FCbObject::Clone(ResponseField.AsObjectView());
		}
	}
	if (ResponseCode < 200 || ResponseCode >= 300)
	{
		// A body that decoded despite a transport failure describes nothing about that failure.
		if (OutResponse && ResponseCode > 0)
		{
			TStringBuilder<128> ErrorCodeBuilder;
			ErrorCodeBuilder << OutResponse["error"].AsString();
			OutErrorCode = ErrorCodeBuilder.ToString();
			TStringBuilder<256> ErrorDetailBuilder;
			ErrorDetailBuilder << OutResponse["error"].AsString() << TEXT(": ") << OutResponse["message"].AsString();
			OutErrorDetail = ErrorDetailBuilder.ToString();
		}
		else
		{
			// A connection that never opened is reported apart from a lost reply: the former proves nothing was applied.
			// A zenserver whose routes are not up yet answers 404 to everything, which proves nothing about the group.
			if (ResponseCode <= 0 && IsConnectFailure(*Request))
			{
				OutErrorCode = TEXT("connect_failed");
			}
			else if (IsRoutingNotReady(*Request))
			{
				OutErrorCode = TEXT("routing_not_ready");
			}
			OutErrorDetail = Request->GetDetailedResultString(RpcUri);
		}
	}
	return ResponseCode;
}

void FZenStoreHttpClient::InitializeReadOnly(FStringView InProjectId, FStringView InOplogId)
{
	const FIoStatus Status = TryInitializeReadOnly(InProjectId, InOplogId);
	if (!Status.IsOk())
	{
		UE_LOGF(LogZenStore, Fatal, "%ls", *Status.ToString());
	}
}

FIoStatus FZenStoreHttpClient::TryInitializeReadOnly(FStringView InProjectId, FStringView InOplogId)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_InitializeReadOnly);

	UE_LOGF(LogZenStore, Display, "Opening oplog %ls / %ls", *FString(InProjectId), *FString(InOplogId));
	bConnectionSucceeded = false;
	bAllowRead = false;

	ProjectPath = WriteToString<128>("/prj/", InProjectId);
	{
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
		TArray64<uint8> GetBuffer;
		if (!Download(*Request, ProjectPath, &GetBuffer, Zen::EContentType::CbObject) || Request->GetResponseCode() != 200)
		{
			return FIoStatus(EIoErrorCode::HttpReadError, FString::Printf(
				TEXT("Zen project '%ls' get FAILED: %ls"), *FString(InProjectId), *Request->GetDetailedResultString(ProjectPath)));
		}
	}

	OplogPath = WriteToString<128>("/prj/", InProjectId, "/oplog/", InOplogId);
	OplogRpcPath = WriteToAnsiString<128>("/prj/", InProjectId, "/oplog/", InOplogId, "/rpc");
	{
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
		TArray64<uint8> GetBuffer;
		if (!Download(*Request, OplogPath, &GetBuffer, Zen::EContentType::CbObject) || Request->GetResponseCode() != 200)
		{
			return FIoStatus(EIoErrorCode::HttpReadError, FString::Printf(
				TEXT("Zen oplog '%ls/%ls' get FAILED: %ls"), *FString(InProjectId), *FString(InOplogId), *Request->GetDetailedResultString(OplogPath)));
		}
	}

	bConnectionSucceeded = true;
	bAllowRead = true;
	return FIoStatus::Ok;
}

bool FZenStoreHttpClient::Download(Zen::FZenHttpRequest& Request, FStringView Uri, TArray64<uint8>* Buffer, Zen::EContentType AcceptType)
{
	// Only the attempt that decides the outcome logs its failure as an error; a failure that is retried must not fail the build
	const bool bLogErrors = Request.GetLogErrors();
	Request.Initialize(false /* bLogErrors */);
	Zen::FZenHttpRequest::Result Res = Request.PerformBlockingDownload(Uri, Buffer, AcceptType);
	Request.Initialize(bLogErrors);
	if (ShouldRetry(Request))
	{
		UE_CLOGF(bLogErrors && Request.GetErrorCode() != 0, LogZenStore, Display, "Transport error, retrying: %ls", *Request.GetDetailedResultString(Uri));
		Request.Reset();
		if (Buffer)
		{
			// The write callback appends to the caller's buffer, so the failed attempt's body must not survive into the retry
			Buffer->Reset();
		}
		Res = Request.PerformBlockingDownload(Uri, Buffer, AcceptType);
	}
	else
	{
		Request.LogLastFailure();
	}
	return Res == Zen::FZenHttpRequest::Result::Success;
}

bool FZenStoreHttpClient::Post(Zen::FZenHttpRequest& Request, FStringView Uri, FCbObjectView Obj)
{
	Zen::FZenHttpRequest::Result Res = Request.PerformBlockingPost(Uri, Obj);
	if (ShouldRetry(Request))
	{
		Request.Reset();
		Res = Request.PerformBlockingPost(Uri, Obj);
	}
	return Res == Zen::FZenHttpRequest::Result::Success;
}

bool FZenStoreHttpClient::Post(Zen::FZenHttpRequest& Request, FStringView Uri, FMemoryView Payload)
{
	Zen::FZenHttpRequest::Result Res = Request.PerformBlockingPost(Uri, Payload);
	if (ShouldRetry(Request))
	{
		Request.Reset();
		Res = Request.PerformBlockingPost(Uri, Payload);
	}
	return Res == Zen::FZenHttpRequest::Result::Success;
}

void FZenStoreHttpClient::SetRequestUri(IHttpRequest& Request, FAnsiStringView Path)
{
	using namespace Zen;

	check(Path.Len() && Path[0] == '/');

	const FZenServiceEndpoint& Endpoint = ZenService.GetInstance().GetEndpoint();

	TAnsiStringBuilder<128> Uri;
	Uri << Endpoint.GetURL();
	Uri << Path;
	Request.SetUri(Uri);

	if (Endpoint.GetSocketType() != FZenServiceEndpoint::ESocketType::Unix)
	{
		return;
	}

	FStringView UnixSocketPath = Endpoint.GetName();
	const auto& AsAnsi = StringCast<ANSICHAR>(UnixSocketPath.GetData(), UnixSocketPath.Len());
	Request.SetUnixSocketPath(AsAnsi);
}

void FZenStoreHttpClient::Rpc(FAnsiStringView Uri, FCbObject RpcRequestObject, FCbPackage& OutResponse)
{
	THttpUniquePtr<IHttpRequest> Request = ClientState->RequestQueue->CreateRequest({});
	if (!Request)
	{
		return;
	}

	constexpr int MaxAttempts = 2;
	int Attempt = 0;
	bool bRetry = false;
	SetRequestUri(*Request, Uri);
	Request->SetMethod(EHttpMethod::Post);
	Request->AddAcceptType(EHttpMediaType::CbPackage);
	Request->SetContentType(EHttpMediaType::CbObject);
	Request->SetBody(RpcRequestObject.GetBuffer().MakeOwned());
	do
	{
		Zen::FCbPackageReceiver Receiver(OutResponse);
		THttpUniquePtr<IHttpResponse> HttpResponse;
		Request->Send(&Receiver, HttpResponse);
		int StatusCode = HttpResponse->GetStatusCode();

		bRetry = Receiver.ShouldRetry(ZenService.GetInstance(), *HttpResponse, /*UseSoftRecovery*/ false) && (++Attempt < MaxAttempts);
	}
	while (bRetry);
}

void FZenStoreHttpClient::RpcAsync(FAnsiStringView Uri, FCbObject RpcRequestObject, TUniqueFunction<void(const FCbPackage& Response)>&& ResponseCallback)
{
	THttpUniquePtr<IHttpRequest> Request = ClientState->RequestQueue->CreateRequest({});
	if (!Request)
	{
		FCbPackage Response;
		ResponseCallback(Response);
		return;
	}

	SetRequestUri(*Request, Uri);
	Request->SetMethod(EHttpMethod::Post);
	Request->AddAcceptType(EHttpMediaType::CbPackage);
	Request->SetContentType(EHttpMediaType::CbObject);
	Request->SetBody(RpcRequestObject.GetBuffer().MakeOwned());
	// PackageReceiver will delete itself in an async task launched from the completion callback
	Zen::FAsyncCbPackageReceiver* PackageReceiver = new Zen::FAsyncCbPackageReceiver(MoveTemp(Request), ZenService.GetInstance(),
		[ResponseCallback = MoveTemp(ResponseCallback)]
		(Zen::FAsyncCbPackageReceiver* Receiver) mutable
		{
			// Launch a task for the completion function since it can execute arbitrary code.
			Tasks::Launch(TEXT("FZenStoreHttpClient::RpcAsync"), [Receiver, InnerResponseCallback = MoveTemp(ResponseCallback)]
			{
				InnerResponseCallback(Receiver->GetResponsePackage());
				delete Receiver;
			});
		},
		/*MaxAttempts*/ 2,
		/*UseSoftRecovery */ false);
	PackageReceiver->SendAsync();
} //-V773

bool FZenStoreHttpClient::Delete(Zen::FZenHttpRequest& Request, FStringView Uri)
{
	Zen::FZenHttpRequest::Result Res = Request.PerformBlockingDelete(Uri);
	if (ShouldRetry(Request))
	{
		Request.Reset();
		Res = Request.PerformBlockingDelete(Uri);
	}
	return Res == Zen::FZenHttpRequest::Result::Success;
}

bool FZenStoreHttpClient::IsDeleted(const Zen::FZenHttpRequest& Request)
{
	const int32 ResponseCode = Request.GetResponseCode();
	if (ResponseCode >= 200 && ResponseCode < 300)
	{
		return true;
	}
	// A 404 proves the oplog is gone only when the oplog route answered it.
	return ResponseCode == 404 && !IsRoutingNotReady(Request);
}

bool FZenStoreHttpClient::IsRoutingNotReady(const Zen::FZenHttpRequest& Request)
{
	// A zenserver that is still starting up answers 404 "No suitable route found" to everything.
	return Request.GetResponseCode() == 404 && Request.GetResponseAsString().Contains("No suitable route found");
}

bool FZenStoreHttpClient::IsNoGroupAnswer(int32 ResponseCode, const FString& ErrorCode)
{
	// No such group or project (404 group_not_found / project_not_found; a parent project absent from the server has
	// nothing to read, as before groups), or a server that has the RPC route but not the group methods and so rejects
	// the request without a group error body. Any other decoded error code is a rejection by a server that does have
	// groups; the routing 404 of a starting server carries its own code. Anything else says nothing about the group.
	const bool bNoGroup = ResponseCode == 404 && (ErrorCode == TEXT("group_not_found") || ErrorCode == TEXT("project_not_found"));
	const bool bNoGroupMethods = ErrorCode.IsEmpty() && (ResponseCode == 400 || ResponseCode == 404 || ResponseCode == 405 || ResponseCode == 501);
	return bNoGroup || bNoGroupMethods;
}

bool FZenStoreHttpClient::IsConnectFailure(const Zen::FZenHttpRequest& Request)
{
	const int ConnectError = 7;
	const int SSLConnectError = 35;
	return Request.GetErrorCode() == ConnectError || Request.GetErrorCode() == SSLConnectError;
}

static bool IsGatewayError(int ResponseCode)
{
	return ResponseCode == 502 || ResponseCode == 503 || ResponseCode == 504;
}

/** The error code for a request to the entries endpoint of an oplog that did not return an entry. */
static EIoErrorCode GetOplogEntriesErrorCode(const Zen::FZenHttpRequest& Request)
{
	switch (Request.GetResponseCode())
	{
	case 0: // The request failed in transport; the server sent no response.
		return EIoErrorCode::HttpReadError;
	case 400: // A query parameter is malformed.
		return EIoErrorCode::InvalidParameter;
	case 500: // The server failed while it handled the request.
		return EIoErrorCode::ReadError;
	case 507: // The server ran out of disk space or out of memory; the response does not say which.
		return EIoErrorCode::OutOfDiskSpace;
	default: // 404: the project, the oplog or the entry does not exist. The other codes have no matching EIoErrorCode.
		return EIoErrorCode::NotFound;
	}
}

bool FZenStoreHttpClient::ShouldRetry(Zen::FZenHttpRequest& Request)
{
	const int TimeoutError = 28;
	const int SendError = 55;
	const int ReceiveError = 56;

	if (IsConnectFailure(Request) ||
		(Request.GetErrorCode() == TimeoutError) ||
		(Request.GetErrorCode() == SendError) ||
		(Request.GetErrorCode() == ReceiveError))
	{
		return TryRecover();
	}
	else if (IsRoutingNotReady(Request))
	{
		// This is a special case if we happen to hit the port while zenserver is starting up - it is worth a retry
		return TryRecover();
	}
	else if (const int ResponseCode = Request.GetResponseCode(); IsGatewayError(ResponseCode))
	{
		// A transient gateway or service failure is retried without recovering the local zenserver.
		// It says nothing about whether the request was applied.
		constexpr float RetryDelaySeconds = 2.0f;
		UE_LOGF(LogZenStore, Display, "Gateway error HTTP %d, retrying in %.0fs", ResponseCode, RetryDelaySeconds);
		FPlatformProcess::Sleep(RetryDelaySeconds);
		return true;
	}

	return false;
}

bool FZenStoreHttpClient::TryRecover()
{
	Zen::FZenServiceInstance& ZenInstance = ZenService.GetInstance();
	if (ZenInstance.IsServiceRunningLocally())
	{
		return ZenInstance.TryRecovery(Zen::FZenServiceInstance::ERecoveryMode::Hard);
	}
	return true;
}

TIoStatusOr<uint64> FZenStoreHttpClient::AppendOp(FCbPackage OpEntry)
{
	return AppendOpInternal(MoveTemp(OpEntry), false);
}

TIoStatusOr<uint64> FZenStoreHttpClient::AppendOpWithRetainedAttachments(FCbPackage OpEntry)
{
	return AppendOpInternal(MoveTemp(OpEntry), true);
}

TIoStatusOr<uint64> FZenStoreHttpClient::AppendOpInternal(FCbPackage OpEntry, bool bReferenceAware)
{
	check(bAllowEdit);

	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_AppendOp);

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Zen_AppendOp_Async);

		TConstArrayView<FCbAttachment> Attachments = OpEntry.GetAttachments();

		TArray<FIoHash> RequiredHashes;
		if (bReferenceAware)
		{
			TSet<FIoHash> SeenRequiredHashes;
			OpEntry.GetObject().IterateAttachments([&](FCbFieldView Field)
			{
				const FIoHash Hash = Field.AsAttachment();
				if (!SeenRequiredHashes.Contains(Hash))
				{
					SeenRequiredHashes.Add(Hash);
					RequiredHashes.Add(Hash);
				}
			});
		}
		else
		{
			TSet<FIoHash> AttachmentHashes;
			for (const FCbAttachment& Attachment : Attachments)
			{
				AttachmentHashes.Add(Attachment.GetHash());
			}
			TStringBuilder<256> ErrorBuffer;
			OpEntry.GetObject().IterateAttachments([&AttachmentHashes, &ErrorBuffer](FCbFieldView Field)
			{
				const FIoHash Hash = Field.AsAttachment();
				if (!AttachmentHashes.Contains(Hash))
				{
					if (ErrorBuffer.Len() > 0)
					{
						ErrorBuffer << ", ";
					}
					ErrorBuffer << LexToString(Hash);
				}
			});
			if (ErrorBuffer.Len() > 0)
			{
				return TIoStatusOr<uint64>((FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("Oplog body references attachments that are not included in the package: ") << ErrorBuffer.ToString()));
			}
		}
		const int32 AttachmentCount = bReferenceAware ? RequiredHashes.Num() : Attachments.Num();
		auto GetAttachmentHash = [&](int32 Index) -> FIoHash
		{
			return bReferenceAware ? RequiredHashes[Index] : Attachments[Index].GetHash();
		};

		FLargeMemoryWriter SerializedPackage;

		const int32 Salt = SaltGen.Next();
		bool bIsUsingTempFiles = false;

		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);

		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		TArray<FString> TempFiles;
		ON_SCOPE_EXIT
		{
			for (const FString& TempFile : TempFiles)
			{
				(void)PlatformFile.DeleteFile(*TempFile);
			}
		};

		if (TempDirPath.IsEmpty() && !bReferenceAware)
		{
			// Old-style with all attachments by value

			UE::Zen::OpLog::SaveCbPackage(OpEntry, SerializedPackage);
		}
		else
		{
			// Prep phase

			TSet<FIoHash> NeedChunks;

			if (AttachmentCount > 0)
			{
				FCbWriter Writer;
				Writer.BeginObject();
				Writer.BeginArray("have");

				for (int32 Index = 0; Index < AttachmentCount; ++Index)
				{
					Writer.AddHash(GetAttachmentHash(Index));
				}

				Writer.EndArray();
				Writer.EndObject();

				FCbFieldIterator Prep = Writer.Save();

				if (Post(*Request, OplogPrepNewEntryPath, Prep.AsObjectView()) && Request->GetResponseCode() == 200)
				{
					FCbObjectView NeedObject = FCbObjectView(Request->GetResponseBuffer().GetData());

					for (auto& Entry : NeedObject["need"])
					{
						NeedChunks.Add(Entry.AsHash());
					}
				}
				else
				{
					UE_LOGF(LogZenStore, Warning, "Oplog prep FAILED: %ls", *Request->GetDetailedResultString(OplogPrepNewEntryPath));
					if (bReferenceAware)
					{
						return TIoStatusOr<uint64>((FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("Oplog prep failed for retained attachments: ") << Request->GetDetailedResultString(OplogPrepNewEntryPath)));
					}
					UE_LOGF(LogZenStore, Warning, "Unable to check for needed chunks, assuming all are needed");
					for (const FCbAttachment& Attachment : Attachments)
					{
						NeedChunks.Add(Attachment.GetHash());
					}
				}
			}

			// This uses a slight variation for package attachment serialization
			// by writing larger attachments to a file and referencing it in the
			// core object. Small attachments are serialized inline as normal

			FCbWriter Writer;

			FCbObject PackageObj = OpEntry.GetObject();
			const FIoHash PackageObjHash = PackageObj.GetHash();

			Writer.AddObject(PackageObj);
			Writer.AddObjectAttachment(PackageObjHash);

			// Send phase

			const bool bCanUseLocalTempFile = ZenService.GetInstance().IsServiceRunningLocally();

			for (int32 Index = 0; Index < AttachmentCount; ++Index)
			{
				const FIoHash AttachmentHash = GetAttachmentHash(Index);
				const FCbAttachment* Attachment = bReferenceAware ? OpEntry.FindAttachment(AttachmentHash) : &Attachments[Index];
				if (Attachment && !Attachment->IsCompressedBinary())
				{
					return TIoStatusOr<uint64>((FIoStatus)(FIoStatusBuilder(EIoErrorCode::CompressionError) << TEXT("Attachment is not compressed")));
				}
				bool bIsSerialized = false;

				if (NeedChunks.Contains(AttachmentHash))
				{
					if (!Attachment)
					{
						return TIoStatusOr<uint64>((FIoStatus)(FIoStatusBuilder(EIoErrorCode::NotFound) << TEXT("Required oplog attachment is absent from destination CAS and has no ready body: ") << LexToString(AttachmentHash)));
					}
					FSharedBuffer AttachmentData = Attachment->AsCompressedBinary().GetCompressed().ToShared();
					if (bCanUseLocalTempFile && !TempDirPath.IsEmpty() && AttachmentData.GetSize() >= StandaloneThresholdBytes)
					{
						// Write to temporary file. To avoid race conditions we derive
						// the file name from a salt value and the attachment hash

						FIoHash AttachmentSpec[] { FIoHash::HashBuffer(&Salt, sizeof Salt), AttachmentHash };
						FIoHash AttachmentId = FIoHash::HashBuffer(MakeMemoryView(AttachmentSpec));

						FString TempFilePath = TempDirPath / LexToString(AttachmentId);

						if (PlatformFile.FileExists(*TempFilePath))
						{
							UE_LOGF(LogZenStore, Warning, "A temp file named '%ls' already exists, taking slow path for large attachment", *TempFilePath);
						}
						else
						{
							if (IFileHandle* FileHandle = PlatformFile.OpenWrite(*TempFilePath))
							{
								bool WriteOK = FileHandle->Write((const uint8*)AttachmentData.GetData(), AttachmentData.GetSize());
								delete FileHandle;
								if (WriteOK)
								{
									Writer.AddHash(AttachmentHash);
									TempFiles.Add(TempFilePath);
									bIsSerialized = true;
									bIsUsingTempFiles = true;
								}
								else
								{
									(void)PlatformFile.DeleteFile(*TempFilePath);
									// Take the slow path if we can't write the payload file in the large attachment directory
									UE_LOGF(LogZenStore, Warning, "Could not write to file '%ls', taking slow path for large attachment", *TempFilePath);
								}
							}
							else
							{
								// Take the slow path if we can't open the payload file in the large attachment directory
								UE_LOGF(LogZenStore, Warning, "Could not create file '%ls', taking slow path for large attachment", *TempFilePath);
							}
						}
					}

					if (!bIsSerialized)
					{
						UE::Zen::OpLog::SaveCbAttachment(*Attachment, Writer);
					}
				}
				else
				{
					Writer.AddHash(AttachmentHash);
				}
			}
			Writer.AddNull();

			Writer.Save(SerializedPackage);
		}

		UE_LOGF(LogZenStore, Verbose, "Package size: %" UINT64_FMT, SerializedPackage.TotalSize());

		TStringBuilder<64> NewOpPostUri;
		NewOpPostUri << OplogNewEntryPath;

		if (bIsUsingTempFiles)
		{
			NewOpPostUri << "?salt=" << Salt;
		}

		Request->Reset();

		const double PostStartTime = FPlatformTime::Seconds();
		if (Post(*Request, NewOpPostUri, SerializedPackage.GetView()) && (Request->GetResponseCode() == 200 || Request->GetResponseCode() == 201))
		{
			return TIoStatusOr<uint64>(SerializedPackage.TotalSize());
		}
		else
		{
			const FString PostStats = FString::Printf(TEXT(" [%.1fs incl. retries, last attempt read %lld of %lld bytes, %d attachments]"), FPlatformTime::Seconds() - PostStartTime,
				(int64)Request->GetBytesSent(), (int64)SerializedPackage.TotalSize(), AttachmentCount);
			return TIoStatusOr<uint64>((FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("Append OpLog failed, NewOpLogPath='") << OplogNewEntryPath << TEXT("' ") << Request->GetDetailedResultString(OplogNewEntryPath) << PostStats));
		}
	}
}

TIoStatusOr<uint64> FZenStoreHttpClient::GetChunkSize(const FIoChunkId& Id)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_GetChunkSize);

	check(bAllowRead);

	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
	TStringBuilder<128> ChunkUri;
	ChunkUri << OplogPath << '/' << Id << "/info";
	if (Download(*Request, ChunkUri, nullptr, Zen::EContentType::CbObject) && Request->GetResponseCode() == 200)
	{
		FCbObjectView ResponseObj = Request->GetResponseAsObject();
		const uint64 ChunkSize = ResponseObj["size"].AsUInt64(0);
		return ChunkSize;
	}
	if (int ResponseCode = Request->GetResponseCode(); ResponseCode != 404)
	{
		UE_LOGF(LogZenStore, Verbose, "Get chunk request FAILED: %ls", *Request->GetDetailedResultString(ChunkUri));
	}
	return FIoStatus(EIoErrorCode::NotFound);
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadChunk(const FIoChunkId& Id, uint64 Offset, uint64 Size)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_ReadChunk);
	TStringBuilder<128> ChunkUri;
	ChunkUri << OplogPath << '/' << Id;
	return ReadOpLogUri(ChunkUri, Offset, Size);
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadChunk(const FIoHash& RawHash, uint64 Offset, uint64 Size)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_ReadChunk);
	TStringBuilder<128> ChunkUri;
	ChunkUri << OplogPath << '/' << RawHash;
	return ReadOpLogUri(ChunkUri, Offset, Size);
}

static void SerializeRequest(FCbWriter& Writer, const FIoChunkId& ChunkId)
{
	Writer << "Oid" << ChunkId;
}

static void SerializeRequest(FCbWriter& Writer, const FIoHash& RawHash)
{
	Writer << "RawHash" << RawHash;
}

static void DeserializeResponse(const FCbObjectView ChunkObject, FIoChunkId& ChunkId)
{
	FCbObjectId ObjectId = ChunkObject[ANSITEXTVIEW("Id")].AsObjectId();
	ChunkId.Set(ObjectId.GetView());
}

static void DeserializeResponse(const FCbObjectView ChunkObject, FIoHash& RawHash)
{
	RawHash = ChunkObject[ANSITEXTVIEW("Id")].AsHash();
}

static const TCHAR* DescribeRequest(const FIoChunkId& ChunkId)
{
	return TEXT("Oid");
}

static const TCHAR* DescribeRequest(const FIoHash& RawHash)
{
	return TEXT("RawHash");
}

template<bool bAsync, typename T>
void FZenStoreHttpClient::ReadChunks_Internal(TConstArrayView<T> Requests, TUniqueFunction<void(const T& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_ReadChunksAsync_Internal);
	FCbWriter Writer;
	Writer.BeginObject();
	Writer << "method" << "getchunks";

	Writer.BeginObject("Request");
	Writer.BeginArray("Chunks");

	TSet<T> InProgressRequests;
	for (const T& Request : Requests)
	{
		InProgressRequests.Add(Request);
	}
	for (const T& Request : InProgressRequests)
	{
		Writer.BeginObject();
		SerializeRequest(Writer, Request);
		Writer.EndObject();
	}

	Writer.EndArray();
	Writer.EndObject();
	Writer.EndObject();

	auto OnGetChunksResponse = [InProgressRequests = MoveTemp(InProgressRequests)]
	(TUniqueFunction<void(const T& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback, const FCbPackage& ResultPackage) mutable
	{
		if (!ResultPackage)
		{
			for (const T& InProgressRequest : InProgressRequests)
			{
				ChunkCallback(InProgressRequest, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::NotFound) << TEXT("Transport/request failure, ")
					<< DescribeRequest(InProgressRequest) << TEXT("=") << *WriteToString<32>(InProgressRequest)));
			}
			return;
		}

		const FCbObjectView ResultObjectView(ResultPackage.GetObject());
		for (FCbFieldView ChunkField : ResultObjectView[ANSITEXTVIEW("Chunks")])
		{
			const FCbObjectView ChunkObject(ChunkField.AsObjectView());
			T Response;
			DeserializeResponse(ChunkObject, Response);

			ON_SCOPE_EXIT
			{
				InProgressRequests.Remove(Response);
			};

			const FIoHash RawHash = ChunkObject[ANSITEXTVIEW("RawHash")].AsHash();
			if (const FCbAttachment* Attachment = ResultPackage.FindAttachment(RawHash))
			{
				if (const FCompressedBuffer& Compressed = Attachment->AsCompressedBinary(); !Compressed.IsNull())
				{
					FIoBuffer Decompressed(Compressed.GetRawSize());
					if (!FCompressedBufferReader(Compressed).TryDecompressTo(Decompressed.GetMutableView()))
					{
						ChunkCallback(Response, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::CompressionError) << TEXT("Failed to decompress, ")
							<< DescribeRequest(Response) << TEXT("=") << *WriteToString<32>(Response)));
					}
					else
					{
						// Completion status - success
						ChunkCallback(Response, Decompressed);
					}
				}
				else if (const FSharedBuffer& Uncompressed = Attachment->AsBinary(); !Uncompressed.IsNull())
				{
					// Completion status - success
					ChunkCallback(Response, FIoBuffer(FIoBuffer::Clone, Uncompressed.GetData(), Uncompressed.GetSize()));
				}
				else
				{
					ChunkCallback(Response, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::ReadError) << TEXT("Unexpected attachment type, ")
						<< DescribeRequest(Response) << TEXT("=") << *WriteToString<32>(Response)));
				}
			}
			else
			{
				ChunkCallback(Response, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::NotFound) << TEXT("Attachment not found, ")
					<< DescribeRequest(Response) << TEXT("=") << *WriteToString<32>(Response)));
			}
		}

		for (const T& InProgressRequest : InProgressRequests)
		{
			ChunkCallback(InProgressRequest, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::NotFound) << TEXT("Missing response, ")
				<< DescribeRequest(InProgressRequest) << TEXT("=") << *WriteToString<32>(InProgressRequest)));
		}
	};

	if constexpr (bAsync)
	{
		RpcAsync(OplogRpcPath, Writer.Save().AsObject(),
			[ChunkCallback = MoveTemp(ChunkCallback), OnGetChunksResponse = MoveTemp(OnGetChunksResponse)]
			(const FCbPackage& Response) mutable
			{
				OnGetChunksResponse(MoveTemp(ChunkCallback), Response);
			});
	}
	else
	{
		FCbPackage ResultPackage;
		Rpc(OplogRpcPath, Writer.Save().AsObject(), ResultPackage);
		OnGetChunksResponse(MoveTemp(ChunkCallback), MoveTemp(ResultPackage));
	}
}

void FZenStoreHttpClient::ReadChunks(TConstArrayView<FIoChunkId> Ids, TUniqueFunction<void(const FIoChunkId& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	return ReadChunks_Internal<false, FIoChunkId>(Ids, MoveTemp(ChunkCallback));
}

void FZenStoreHttpClient::ReadChunks(TConstArrayView<FIoHash> RawHashes, TUniqueFunction<void(const FIoHash& RawHash, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	return ReadChunks_Internal<false, FIoHash>(RawHashes, MoveTemp(ChunkCallback));
}

void FZenStoreHttpClient::ReadChunksAsync(TConstArrayView<FIoChunkId> Ids, TUniqueFunction<void(const FIoChunkId& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	return ReadChunks_Internal<true, FIoChunkId>(Ids, MoveTemp(ChunkCallback));
}

void FZenStoreHttpClient::ReadChunksAsync(TConstArrayView<FIoHash> RawHashes, TUniqueFunction<void(const FIoHash& RawHash, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	return ReadChunks_Internal<true, FIoHash>(RawHashes, MoveTemp(ChunkCallback));
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadOpLogAttachment(FStringView Id)
{
	TStringBuilder<128> ChunkUri;
	ChunkUri << OplogPath << '/' << Id;
	return ReadOpLogUri(ChunkUri);
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadOpLogUri(FStringBuilderBase& ChunkUri, uint64 Offset, uint64 Size)
{
	check(bAllowRead);

	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);
	TArray64<uint8> GetBuffer;

	bool bHaveQuery = false;

	auto AppendQueryDelimiter = [&bHaveQuery, &ChunkUri]
	{
		if (bHaveQuery)
		{
			ChunkUri.AppendChar(TEXT('&'));
		}
		else
		{
			ChunkUri.AppendChar(TEXT('?'));
			bHaveQuery = true;
		}
	};

	if (Offset)
	{
		AppendQueryDelimiter();
		ChunkUri.Appendf(TEXT("offset=%" UINT64_FMT), Offset);
	}

	if (Size != ~uint64(0))
	{
		AppendQueryDelimiter();
		ChunkUri.Appendf(TEXT("size=%" UINT64_FMT), Size);
	}

	if (Download(*Request, ChunkUri, &GetBuffer, Zen::EContentType::CompressedBinary) && Request->GetResponseCode() == 200)
	{
		if (FCompressedBuffer Compressed = FCompressedBuffer::FromCompressed(FSharedBuffer::MakeView(GetBuffer.GetData(), GetBuffer.Num())))
		{
			uint64 CompressedOffset = 0;
			if (Offset > 0)
			{
				uint64 BlockSize = 0;
				ECompressedBufferCompressor Compressor;
				ECompressedBufferCompressionLevel CompressionLevel;
				if (!Compressed.TryGetCompressParameters(Compressor, CompressionLevel, BlockSize))
				{
					return FIoStatus(EIoErrorCode::CompressionError);
				}

				if (BlockSize > 0)
				{
					CompressedOffset = Offset % BlockSize;
				}
			}

			FIoBuffer Decompressed(Compressed.GetRawSize());
			if (!FCompressedBufferReader(Compressed).TryDecompressTo(Decompressed.GetMutableView(), CompressedOffset))
			{
				return FIoStatus(EIoErrorCode::CompressionError);
			}

			return Decompressed;
		}
		else
		{
			return FIoBuffer(FIoBuffer::Clone, GetBuffer.GetData(), GetBuffer.Num());
		}
	}
	else
	{
		int ResponseCode = Request->GetResponseCode();
		UE_LOGF(LogZenStore, Log, "Get chunk request FAILED: %ls", *Request->GetDetailedResultString(ChunkUri));
		if (ResponseCode == 404)
		{
			return FIoStatus(EIoErrorCode::NotFound);
		}
	}
	return FIoStatus(EIoErrorCode::ReadError);
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetProjectInfo()
{
#if WITH_EDITOR
	EAsyncExecution ThreadPool = EAsyncExecution::LargeThreadPool;
#else
	EAsyncExecution ThreadPool = EAsyncExecution::ThreadPool;
#endif
	return Async(ThreadPool, [this]
	{
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get());

		TArray64<uint8> GetBuffer;
		if (Download(*Request, ProjectPath, &GetBuffer, Zen::EContentType::CbObject) && Request->GetResponseCode() == 200)
		{
			return TIoStatusOr<FCbObject>(FCbObject(MakeSharedBufferFromArray(MoveTemp(GetBuffer))));
		}
		else
		{
			return TIoStatusOr<FCbObject>(FIoStatus(EIoErrorCode::NotFound));
		}
	});
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetOplog(bool bTrimByReferencedSet)
{
	return GetOplog(bTrimByReferencedSet, {});
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetOplog(bool bTrimByReferencedSet, FStringView FieldFilter)
{
#if WITH_EDITOR
	EAsyncExecution ThreadPool = EAsyncExecution::LargeThreadPool;
#else
	EAsyncExecution ThreadPool = EAsyncExecution::ThreadPool;
#endif
	return Async(ThreadPool, [this, bTrimByReferencedSet, FieldFilter = FString(FieldFilter)]
	{
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get());
		
		TStringBuilder<128> Uri;
		Uri << OplogPath << TEXT("/entries");
		Uri << TEXT("?") << TEXT("trim_by_referencedset=") << (bTrimByReferencedSet ? TEXT("true") : TEXT("false"));
		if (!FieldFilter.IsEmpty())
		{
			Uri << TEXT("&fieldfilter=") << FieldFilter;
		}

		TArray64<uint8> GetBuffer;
		if (Download(*Request, Uri, &GetBuffer, Zen::EContentType::CbObject) && Request->GetResponseCode() == 200)
		{
			return TIoStatusOr<FCbObject>(FCbObject(MakeSharedBufferFromArray(MoveTemp(GetBuffer))));
		}
		else
		{
			return TIoStatusOr<FCbObject>(FIoStatus(EIoErrorCode::NotFound));
		}
	});
}

TFuture<TArray<TIoStatusOr<FCbObject>>> FZenStoreHttpClient::GetOplogEntries(FStringView TargetProject, FStringView TargetOplog, TArray<FString> EntryKeys)
{
	FString TargetOplogPath;
	checkf(TargetProject.IsEmpty() == TargetOplog.IsEmpty(), TEXT("TargetProject and TargetOplog must be either both valid or both empty"));
	if (TargetProject.IsEmpty())
	{
		TargetOplogPath = OplogPath;
	}
	else
	{
		TargetOplogPath = WriteToString<128>("/prj/", TargetProject, "/oplog/", TargetOplog);
	}

#if WITH_EDITOR
	EAsyncExecution ThreadPool = EAsyncExecution::LargeThreadPool;
#else
	EAsyncExecution ThreadPool = EAsyncExecution::ThreadPool;
#endif
	return Async(ThreadPool, [this, TargetOplogPath = MoveTemp(TargetOplogPath), EntryKeys = MoveTemp(EntryKeys)]
		{
			TArray<TIoStatusOr<FCbObject>> Results;
			Results.Reserve(EntryKeys.Num());

			bool bGatewayUnavailable = false;
			for (const FString& EntryKey : EntryKeys)
			{
				if (EntryKey.IsEmpty())
				{
					Results.Add(TIoStatusOr<FCbObject>(FIoStatus(EIoErrorCode::NotFound)));
					continue;
				}
				UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get());

				TStringBuilder<128> Uri;
				Uri << TargetOplogPath << TEXT("/entries");
				Uri << TEXT("?") << TEXT("opkey=") << *EntryKey;

				TArray64<uint8> GetBuffer;
				// After a gateway error outlasts its retry, each entry gets a single attempt until one is answered,
				// so a persistent outage does not cost every entry the retry delay
				const bool bDownloaded = bGatewayUnavailable
					? Request->PerformBlockingDownload(Uri, &GetBuffer, Zen::EContentType::CbObject) == Zen::FZenHttpRequest::Result::Success
					: Download(*Request, Uri, &GetBuffer, Zen::EContentType::CbObject);
				bGatewayUnavailable = IsGatewayError(Request->GetResponseCode());
				if (bDownloaded && Request->GetResponseCode() == 200)
				{
					Results.Add(TIoStatusOr<FCbObject>(FCbObject(MakeSharedBufferFromArray(MoveTemp(GetBuffer)))));
				}
				else
				{
					Results.Add(TIoStatusOr<FCbObject>(FIoStatus(GetOplogEntriesErrorCode(*Request))));
				}
			}
			return Results;
		});
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetFiles()
{
#if WITH_EDITOR
	EAsyncExecution ThreadPool = EAsyncExecution::LargeThreadPool;
#else
	EAsyncExecution ThreadPool = EAsyncExecution::ThreadPool;
#endif
	return Async(ThreadPool, [this]
	{
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get());
		
		TStringBuilder<128> Uri;
		Uri << OplogPath << "/files";

		TArray64<uint8> GetBuffer;
		if (Download(*Request, Uri, &GetBuffer, Zen::EContentType::CbObject) && Request->GetResponseCode() == 200)
		{
			return TIoStatusOr<FCbObject>(FCbObject(MakeSharedBufferFromArray(MoveTemp(GetBuffer))));
		}
		else
		{
			return TIoStatusOr<FCbObject>(FIoStatus(EIoErrorCode::NotFound));
		}
	});
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetChunkInfos()
{
#if WITH_EDITOR
	EAsyncExecution ThreadPool = EAsyncExecution::LargeThreadPool;
#else
	EAsyncExecution ThreadPool = EAsyncExecution::ThreadPool;
#endif
	return Async(ThreadPool, [this]
	{
		UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get());
		
		TStringBuilder<128> Uri;
		Uri << OplogPath << "/chunkinfos";

		TArray64<uint8> GetBuffer;
		if (Download(*Request, Uri, &GetBuffer, Zen::EContentType::CbObject) && Request->GetResponseCode() == 200)
		{
			return TIoStatusOr<FCbObject>(FCbObject(MakeSharedBufferFromArray(MoveTemp(GetBuffer))));
		}
		else
		{
			return TIoStatusOr<FCbObject>(FIoStatus(EIoErrorCode::NotFound));
		}
	});
}

void 
FZenStoreHttpClient::StartBuildPass()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_StartBuildPass);

	check(bAllowEdit);
}

TIoStatusOr<uint64>
FZenStoreHttpClient::EndBuildPass(FCbPackage OpEntry)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenStoreHttp_EndBuildPass);

	check(bAllowEdit);

	FLargeMemoryWriter SerializedPackage;
	UE::Zen::OpLog::SaveCbPackage(OpEntry, SerializedPackage);

	UE_LOGF(LogZenStore, Verbose, "Package size: %lld", SerializedPackage.TotalSize());

	UE::Zen::FZenScopedRequestPtr Request(RequestPool.Get(), false /* bLogErrors */);

	FMemoryView Payload { SerializedPackage.GetData(), (uint64)SerializedPackage.TotalSize()};
	const double PostStartTime = FPlatformTime::Seconds();
	if (Post(*Request, OplogNewEntryPath, Payload) && (Request->GetResponseCode() == 200 || Request->GetResponseCode() == 201))
	{
		return static_cast<uint64>(Payload.GetSize());
	}
	else
	{
		UE_LOGF(LogZenStore, Warning, "Oplog end FAILED: %ls", *Request->GetDetailedResultString(OplogNewEntryPath));
		const FString PostStats = FString::Printf(TEXT(" [%.1fs incl. retries, last attempt read %lld of %lld bytes, %d attachments]"), FPlatformTime::Seconds() - PostStartTime,
			(int64)Request->GetBytesSent(), (int64)SerializedPackage.TotalSize(), OpEntry.GetAttachments().Num());
		return (FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("End build pass failed, NewOpLogPath='") << OplogNewEntryPath << TEXT("' ") << Request->GetDetailedResultString(OplogNewEntryPath) << PostStats);
	}
}

bool FZenProjectStoreInfo::Load(const TCHAR* ProjectStoreFilename, FZenProjectStoreInfo& OutInfo)
{
	TUniquePtr<FArchive> Ar(IFileManager::Get().CreateFileReader(ProjectStoreFilename));
	if (!Ar)
	{
		return false;
	}

	TSharedPtr<FJsonObject> ProjectStoreObject;
	TSharedRef<TJsonReader<UTF8CHAR>> Reader = TJsonReaderFactory<UTF8CHAR>::Create(Ar.Get());
	if (!FJsonSerializer::Deserialize(Reader, ProjectStoreObject) || !ProjectStoreObject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FJsonObject>* ZenServerObjectPtr = nullptr;
	if (!ProjectStoreObject->TryGetObjectField(TEXT("zenserver"), ZenServerObjectPtr) || ZenServerObjectPtr == nullptr)
	{
		return false;
	}
	const FJsonObject& ZenServerObject = **ZenServerObjectPtr;

	FZenProjectStoreInfo Info;
	if (!ZenServerObject.TryGetStringField(TEXT("projectid"), Info.ProjectId) || Info.ProjectId.IsEmpty() ||
		!ZenServerObject.TryGetStringField(TEXT("oplogid"), Info.OplogId) || Info.OplogId.IsEmpty())
	{
		return false;
	}
	ZenServerObject.TryGetStringField(TEXT("hostname"), Info.HostName);
	int32 HostPort = 0;
	if (ZenServerObject.TryGetNumberField(TEXT("hostport"), HostPort) && HostPort > 0 && HostPort <= MAX_uint16)
	{
		Info.HostPort = static_cast<uint16>(HostPort);
	}
	ZenServerObject.TryGetBoolField(TEXT("islocalhost"), Info.bIsLocalHost);
	OutInfo = MoveTemp(Info);
	return true;
}

TUniquePtr<FZenStoreHttpClient> FZenProjectStoreInfo::CreateClient() const
{
	// A loopback name is this machine whatever the flag says; ZenImportSnapshot records "[::1]" for the server it launched.
	const bool bLoopbackHost = HostName.Equals(TEXT("localhost"), ESearchCase::IgnoreCase) || HostName == TEXT("127.0.0.1") || HostName == TEXT("[::1]");
	if (bIsLocalHost || HostName.IsEmpty() || bLoopbackHost)
	{
		return MakeUnique<FZenStoreHttpClient>();
	}

	UE::Zen::FServiceSettings Settings;
	if (HostPort == 0 || HostName.EndsWith(TEXT(".sock")))
	{
		Settings.ReadFromURL(HostName);
	}
	else
	{
		Settings.ReadFromURL(WriteToString<256>(HostName, TEXT(":"), HostPort));
	}
	return MakeUnique<FZenStoreHttpClient>(MoveTemp(Settings));
}

} // UE

#else // not desktop platform

namespace UE {
namespace Zen {
	struct FZenHttpRequestPool
	{
	};
}

FZenStoreHttpClient::FZenStoreHttpClient()
{
}

FZenStoreHttpClient::FZenStoreHttpClient(const FStringView InHostName, uint16 InPort)
{
}

FZenStoreHttpClient::FZenStoreHttpClient(UE::Zen::FServiceSettings&& InSettings)
{
}

FZenStoreHttpClient::~FZenStoreHttpClient()
{
}

bool FZenStoreHttpClient::TryCreateProject(FStringView InProjectId, FStringView InOplogId, FStringView ServerRoot,
	FStringView EngineRoot,	FStringView ProjectRoot,
	FStringView ProjectFilePath)
{
	return false;
}

bool FZenStoreHttpClient::TryDeleteOplog(FStringView InProjectId, FStringView InOplogId)
{
	return false;
}

bool FZenStoreHttpClient::TryCreateOplog(FStringView InProjectId, FStringView InOplogId, FStringView InOplogLifetimeMarkerPath)
{
	return false;
}

bool FZenStoreHttpClient::TryOpenOplog(FStringView InProjectId, FStringView InOplogId)
{
	return false;
}

bool FZenStoreHttpClient::TryCreateOplogShard(FStringView InProjectId, FStringView InBaseOplogId, FStringView InShardOplogId,
	FStringView InBaseOplogLifetimeMarkerPath, bool bCloneFromBase, bool bAllowCreate, bool* bOutIsGroupBase)
{
	if (bOutIsGroupBase)
	{
		*bOutIsGroupBase = false;
	}
	return false;
}

bool FZenStoreHttpClient::TrySetOplogGroupBase(FStringView InProjectId, FStringView InBaseOplogId, FStringView InShardOplogId)
{
	return false;
}

bool FZenStoreHttpClient::TryGetOplogGroupBase(FStringView InProjectId, FStringView InGroupOplogId, FString& OutBaseOplogId)
{
	OutBaseOplogId = InGroupOplogId;
	return false;
}

bool FZenStoreHttpClient::TryClearOplogGroupBase(FStringView InProjectId, FStringView InGroupOplogId)
{
	return false;
}

void FZenStoreHttpClient::InitializeReadOnly(FStringView InProjectId, FStringView InOplogId)
{
}

FIoStatus FZenStoreHttpClient::TryInitializeReadOnly(FStringView InProjectId, FStringView InOplogId)
{
	return FIoStatus(EIoErrorCode::Disabled, TEXT("Zen store support is unavailable"));
}

TIoStatusOr<uint64> FZenStoreHttpClient::GetChunkSize(const FIoChunkId& Id)
{
	return 0;
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadChunk(const FIoChunkId& Id, uint64 Offset, uint64 Size)
{
	return FIoBuffer();
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadChunk(const FIoHash& RawHash, uint64 Offset, uint64 Size)
{
	return FIoBuffer();
}

void FZenStoreHttpClient::ReadChunks(TConstArrayView<FIoChunkId> Ids, TUniqueFunction<void(const FIoChunkId& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	for (const FIoChunkId& Id : Ids)
	{
		ChunkCallback(Id, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("Unsupported, Oid=") << *WriteToString<32>(Id)));
	}
}

void FZenStoreHttpClient::ReadChunks(TConstArrayView<FIoHash> RawHashes, TUniqueFunction<void(const FIoHash& RawHash, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	for (const FIoHash& RawHash : RawHashes)
	{
		ChunkCallback(RawHash, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("Unsupported, RawHash=") << *WriteToString<32>(RawHash)));
	}
}

void FZenStoreHttpClient::ReadChunksAsync(TConstArrayView<FIoChunkId> Ids, TUniqueFunction<void(const FIoChunkId& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	for (const FIoChunkId& Id : Ids)
	{
		ChunkCallback(Id, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("Unsupported, Oid=") << *WriteToString<32>(Id)));
	}
}

void FZenStoreHttpClient::ReadChunksAsync(TConstArrayView<FIoHash> RawHashes, TUniqueFunction<void(const FIoHash& RawHash, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback)
{
	for (const FIoHash& RawHash : RawHashes)
	{
		ChunkCallback(RawHash, (FIoStatus)(FIoStatusBuilder(EIoErrorCode::Unknown) << TEXT("Unsupported, RawHash=") << *WriteToString<32>(RawHash)));
	}
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadOpLogAttachment(FStringView Id)
{
	return FIoBuffer();
}

TIoStatusOr<FIoBuffer> FZenStoreHttpClient::ReadOpLogUri(FStringBuilderBase& ChunkUri, uint64 Offset, uint64 Size)
{
	return FIoBuffer();
}

void FZenStoreHttpClient::StartBuildPass()
{
}

TIoStatusOr<uint64> FZenStoreHttpClient::EndBuildPass(FCbPackage OpEntry)
{
	return FIoStatus(EIoErrorCode::Unknown);
}

TIoStatusOr<uint64> FZenStoreHttpClient::AppendOp(FCbPackage OpEntry)
{
	return TIoStatusOr<uint64>();
}

TIoStatusOr<uint64> FZenStoreHttpClient::AppendOpWithRetainedAttachments(FCbPackage OpEntry)
{
	return TIoStatusOr<uint64>();
}

TIoStatusOr<uint64> FZenStoreHttpClient::AppendOpInternal(FCbPackage OpEntry, bool bReferenceAware)
{
	return TIoStatusOr<uint64>();
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetProjectInfo()
{
	return TFuture<TIoStatusOr<FCbObject>>();
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetOplog(bool bTrimByReferencedSet)
{
	return GetOplog(bTrimByReferencedSet, {});
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetOplog(bool bTrimByReferencedSet, FStringView FieldFilter)
{
	return TFuture<TIoStatusOr<FCbObject>>();
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetFiles()
{
	return TFuture<TIoStatusOr<FCbObject>>();
}

TFuture<TIoStatusOr<FCbObject>> FZenStoreHttpClient::GetChunkInfos()
{
	return TFuture<TIoStatusOr<FCbObject>>();
}

bool FZenProjectStoreInfo::Load(const TCHAR* ProjectStoreFilename, FZenProjectStoreInfo& OutInfo)
{
	return false;
}

TUniquePtr<FZenStoreHttpClient> FZenProjectStoreInfo::CreateClient() const
{
	return MakeUnique<FZenStoreHttpClient>();
}

}

#endif // desktop platform

namespace UE
{

bool FZenStoreHttpClient::IsConnected() const
{
	return bConnectionSucceeded;
}

namespace Zen::Private
{

TArray<TUniquePtr<UTF8CHAR[]>> AttachmentIds;
FRWLock AttachmentIdsLock;

}

const UTF8CHAR* FZenStoreHttpClient::FindOrAddAttachmentId(FUtf8StringView AttachmentText)
{
	FRWScopeLock AttachmentIdScopeLock(Zen::Private::AttachmentIdsLock, SLT_ReadOnly);
	bool bReadOnly = true;

	for (;;)
	{
		int32 Index = Algo::LowerBound(Zen::Private::AttachmentIds, AttachmentText,
			[](const TUniquePtr<UTF8CHAR[]>& Existing, FUtf8StringView AttachmentText)
			{
				return FUtf8StringView(Existing.Get()).Compare(AttachmentText, ESearchCase::IgnoreCase) < 0;
			});
		UTF8CHAR* Existing = nullptr;
		if (Index != Zen::Private::AttachmentIds.Num())
		{
			Existing = Zen::Private::AttachmentIds[Index].Get();
		}
 		if (Existing == nullptr || !FUtf8StringView(Existing).Equals(AttachmentText, ESearchCase::IgnoreCase))
		{
			if (bReadOnly)
			{
				AttachmentIdScopeLock.ReleaseReadOnlyLockAndAcquireWriteLock_USE_WITH_CAUTION();
				bReadOnly = false;
				continue;
			}

			auto StrDupNew = [](const UTF8CHAR* Data, int32 Len)
			{
				UTF8CHAR* Dup = new UTF8CHAR[Len + 1];
				FMemory::Memcpy(Dup, Data, Len * sizeof(UTF8CHAR));
				Dup[Len] = UTF8CHAR('\0');
				return Dup;
			};
			Existing = StrDupNew(AttachmentText.GetData(), AttachmentText.Len());
			Zen::Private::AttachmentIds.Insert(TUniquePtr<UTF8CHAR[]>(Existing), Index);
		}
		return Existing;
	}
}

const UTF8CHAR* FZenStoreHttpClient::FindAttachmentId(FUtf8StringView AttachmentText)
{
	FReadScopeLock AttachmentIdScopeLock(Zen::Private::AttachmentIdsLock);

	int32 Index = Algo::LowerBound(Zen::Private::AttachmentIds, AttachmentText,
		[](const TUniquePtr<UTF8CHAR[]>& Existing, FUtf8StringView AttachmentText)
		{
			return FUtf8StringView(Existing.Get()).Compare(AttachmentText, ESearchCase::IgnoreCase) < 0;
		});
	if (Index == Zen::Private::AttachmentIds.Num())
	{
		return nullptr;
	}
	const UTF8CHAR* Existing = Zen::Private::AttachmentIds[Index].Get();
	if (!FUtf8StringView(Existing).Equals(AttachmentText, ESearchCase::IgnoreCase))
	{
		return nullptr;
	}
	return Existing;
}

}
