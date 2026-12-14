// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "Containers/AnsiString.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Experimental/ZenServerInterface.h"
#include "HAL/CriticalSection.h"
#include "HAL/Platform.h"
#include "IO/IoDispatcher.h"
#include "Misc/StringBuilder.h"
#include "Serialization/CompactBinaryPackage.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"

#define UE_API IOSTOREUTILITIES_API

class FCbPackage;
class FCbObject;

namespace UE {
	class IHttpRequest;
namespace Zen {
	struct FZenHttpRequestPool;
	class FZenHttpRequest;
	enum class EContentType;

	namespace Internal {
		struct FZenHttpClientState;
	}
}

/**
 * HTTP protocol implementation of Zen Store client interface
 */
class FZenStoreHttpClient
{
public:
	UE_API FZenStoreHttpClient();
	UE_API FZenStoreHttpClient(FStringView HostName, uint16 Port);
	UE_API FZenStoreHttpClient(UE::Zen::FServiceSettings&& InSettings);
	UE_API ~FZenStoreHttpClient();

	UE_API bool TryCreateProject(FStringView InProjectId, FStringView InParentProjectId, FStringView InOplogId, FStringView ServerRoot, 
					FStringView EngineRoot, FStringView ProjectRoot,
					FStringView ProjectFilePath);
	UE_API bool TryCreateOplog(FStringView InProjectId, FStringView InOplogId, FStringView InOplogLifetimeMarkerPath);
	/**
	 * Open the existing oplog InOplogId of project InProjectId for reads and AppendOp, for a tool that adds ops to a
	 * cooked oplog. Creates neither the project nor the oplog: returns false, without logging, when either is missing
	 * or the server does not answer.
	 */
	UE_API bool TryOpenOplog(FStringView InProjectId, FStringView InOplogId);
	UE_API bool TryDeleteOplog(FStringView InProjectId, FStringView InOplogId);

	/**
	 * Establish shard InShardOplogId in the oplog group InBaseOplogId. With bAllowCreate a previous shard of the same
	 * id is dropped and the shard is created as a clone of the group base (bCloneFromBase) or empty. When cloning, a
	 * missing base is first created empty with InBaseOplogLifetimeMarkerPath as its gc marker. A shard that is itself the selected base
	 * is reused when cloning, reported through bOutIsGroupBase, unless zenserver reports it abandoned, in which case it is
	 * dropped like any other previous shard. Without bAllowCreate (cook worker) the shard must
	 * already exist. A create whose reply was lost is a failure. Shards carry no gc marker file. Establishing a shard is
	 * the only time this client deletes one (the previous shard of the same id, selected base included, which makes the
	 * group fall back to its legacy oplog until this cook selects again); afterwards the caller of the cook abandons it.
	 */
	UE_API bool TryCreateOplogShard(FStringView InProjectId, FStringView InBaseOplogId, FStringView InShardOplogId,
		FStringView InBaseOplogLifetimeMarkerPath, bool bCloneFromBase, bool bAllowCreate, bool* bOutIsGroupBase = nullptr);
	/** Select InShardOplogId as the base that future clones of the oplog group named InBaseOplogId start from. */
	UE_API bool TrySetOplogGroupBase(FStringView InProjectId, FStringView InBaseOplogId, FStringView InShardOplogId);
	/**
	 * Make the legacy oplog of the group InGroupOplogId its base again, so readers that follow the selection (DLC cooks
	 * of a child project) see what an unsharded cook writes. Succeeds when nothing is selected or the server has no groups.
	 */
	UE_API bool TryClearOplogGroupBase(FStringView InProjectId, FStringView InGroupOplogId);
	/**
	 * The oplog a read of the group InGroupOplogId should address: the selected base member when one is selected,
	 * otherwise the group's legacy oplog (also when the group or the project does not exist, 404 group_not_found or
	 * project_not_found, or the server has the RPC route but not the group methods, a 400/404/405/501 without a group
	 * error body). Any other answer (transport
	 * failure, the routing 404 of a server that is still starting, server error, auth or throttling status) is
	 * indeterminate: the function returns false, OutBaseOplogId is left at InGroupOplogId and the caller must not trust it.
	 */
	UE_API bool TryGetOplogGroupBase(FStringView InProjectId, FStringView InGroupOplogId, FString& OutBaseOplogId);

	UE_API void InitializeReadOnly(FStringView InProjectId, FStringView InOplogId);
	/** Nonfatal initialization for callers that can report source-selection errors. */
	IOSTOREUTILITIES_API FIoStatus TryInitializeReadOnly(FStringView InProjectId, FStringView InOplogId);

	UE_API bool IsConnected() const;

	UE_API void StartBuildPass();
	UE_API TIoStatusOr<uint64> EndBuildPass(FCbPackage OpEntry);

	UE_API TIoStatusOr<uint64> AppendOp(FCbPackage OpEntry);
	/** Append an op whose body directly retains attachments that may already exist in destination CAS. */
	TIoStatusOr<uint64> AppendOpWithRetainedAttachments(FCbPackage OpEntry);

	UE_API TIoStatusOr<uint64> GetChunkSize(const FIoChunkId& Id);
	UE_API TIoStatusOr<FIoBuffer> ReadChunk(const FIoChunkId& Id, uint64 Offset = 0, uint64 Size = ~0ull);
	UE_API TIoStatusOr<FIoBuffer> ReadChunk(const FIoHash& RawHash, uint64 Offset = 0, uint64 Size = ~0ull);
	// TODO: Expand API to add partial chunk requests and ModTag field
	UE_INTERNAL UE_API void ReadChunks(TConstArrayView<FIoChunkId> Ids, TUniqueFunction<void(const FIoChunkId& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback);
	UE_INTERNAL UE_API void ReadChunks(TConstArrayView<FIoHash> RawHashes, TUniqueFunction<void(const FIoHash& RawHash, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback);
	UE_INTERNAL UE_API void ReadChunksAsync(TConstArrayView<FIoChunkId> Ids, TUniqueFunction<void(const FIoChunkId& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback);
	UE_INTERNAL UE_API void ReadChunksAsync(TConstArrayView<FIoHash> RawHashes, TUniqueFunction<void(const FIoHash& RawHash, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback);

	UE_DEPRECATED(5.6, "Use ReadChunk(FIoHash) instead")
	UE_API TIoStatusOr<FIoBuffer> ReadOpLogAttachment(FStringView Id);

	const UE::Zen::FZenServiceInstance& GetZenServiceInstance() const { return ZenService.GetInstance(); }
	UE::Zen::FZenServiceInstance& GetZenServiceInstance() { return ZenService.GetInstance(); }

	UE_API TFuture<TIoStatusOr<FCbObject>> GetProjectInfo();
	UE_API TFuture<TIoStatusOr<FCbObject>> GetOplog(bool bTrimByReferencedset = true);
	/** FieldFilter is a comma-separated allowlist of URI-safe top-level field names. Empty returns all fields. */
	UE_API TFuture<TIoStatusOr<FCbObject>> GetOplog(bool bTrimByReferencedSet, FStringView FieldFilter);
	/**
	 * Looks up one op per key; the results are parallel to EntryKeys. An Ok result holds the op under "entry".
	 * EIoErrorCode::NotFound means the project, the oplog or the op does not exist. Any other error is a failed read
	 * and says nothing about whether the op exists. FieldFilter is as for GetOplog.
	 */
	UE_API TFuture<TArray<TIoStatusOr<FCbObject>>> GetOplogEntries(FStringView TargetProject, FStringView TargetOplog, TArray<FString> EntryKeys, FStringView FieldFilter = {});
	UE_API TFuture<TIoStatusOr<FCbObject>> GetFiles();
	UE_API TFuture<TIoStatusOr<FCbObject>> GetChunkInfos();

	static UE_API const UTF8CHAR* FindOrAddAttachmentId(FUtf8StringView AttachmentText);
	static UE_API const UTF8CHAR* FindAttachmentId(FUtf8StringView AttachmentText);

private:
	TIoStatusOr<uint64> AppendOpInternal(FCbPackage OpEntry, bool bReferenceAware);
	TIoStatusOr<FIoBuffer> ReadOpLogUri(FStringBuilderBase& ChunkUri, uint64 Offset = 0, uint64 Size = ~0ull);
	bool Download(Zen::FZenHttpRequest& Request, FStringView Uri, TArray64<uint8>* Buffer, Zen::EContentType AcceptType);
	bool Post(Zen::FZenHttpRequest& Request, FStringView Uri, FCbObjectView Obj);
	bool Post(Zen::FZenHttpRequest& Request, FStringView Uri, FMemoryView Payload);
	void Rpc(FAnsiStringView Uri, FCbObject RpcRequestObject, FCbPackage& OutResponse);
	void RpcAsync(FAnsiStringView Uri, FCbObject RpcRequestObject, TUniqueFunction<void(const FCbPackage& Response)>&& ResponseCallback);
	bool Delete(Zen::FZenHttpRequest& Request, FStringView Uri);
	/** Reads /prj/<project>/oplog/<oplog> and, on success, points TempDirPath at that oplog's temp directory. */
	bool TryReadOplogInfo(Zen::FZenHttpRequest& Request, FStringView InProjectId, FStringView InOplogId, bool bLogFailure);
	/** Points the project, oplog and op entry paths at InProjectId/InOplogId. */
	void SetOplogPaths(FStringView InProjectId, FStringView InOplogId);
	enum class EGroupRpcRetry : uint8
	{
		/** Also the routing 404 of a starting server: in both cases the request was never applied. */
		ConnectFailureOnly,
		AnyTransportError
	};
	/**
	 * Returns the HTTP status, 0 on transport failure. An empty InOplogId omits params.oplog, except for group.setbase,
	 * where it sends a null target, which selects the group's legacy oplog again.
	 */
	int32 OplogGroupRpc(FStringView InProjectId, FStringView InGroupOplogId, FUtf8StringView Method, FStringView InOplogId,
		FUtf8StringView From, EGroupRpcRetry Retry, FCbObject& OutResponse, FString& OutErrorCode, FString& OutErrorDetail);
	static bool IsConnectFailure(const Zen::FZenHttpRequest& Request);
	/** True when a group RPC answer means there is no group (or no group methods), so the legacy oplog is the base. */
	static bool IsNoGroupAnswer(int32 ResponseCode, const FString& ErrorCode);
	/** True for the 404 "No suitable route found" a starting zenserver answers before its routes exist. */
	static bool IsRoutingNotReady(const Zen::FZenHttpRequest& Request);
	/** True when a DELETE removed the oplog or found it already gone (not the routing 404 of a starting zenserver). */
	static bool IsDeleted(const Zen::FZenHttpRequest& Request);
	bool ShouldRetry(Zen::FZenHttpRequest& Request);
	bool TryRecover();
	void SetRequestUri(class IHttpRequest& Request, FAnsiStringView Path);

	template<bool bAsync, typename T>
	void ReadChunks_Internal(TConstArrayView<T> Requests, TUniqueFunction<void(const T& Id, TIoStatusOr<FIoBuffer> Result)>&& ChunkCallback);

	UE_API void InitCommon();

	static UE_API const uint32 PoolEntryCount;
	struct FSaltGenerator
	{
		FSaltGenerator();
		inline int32_t Next()
		{
			const uint32_t A = ++GOpCounter;
			return static_cast<int32_t>((A ^ (SaltBase + (A << 6) + (A >> 2))) & 0x7fffffffu);
		}
	private:
		static std::atomic<uint32> GOpCounter;
		const uint32_t SaltBase;
	};

	UE::Zen::FScopeZenService ZenService;

	// Legacy request pool
	TUniquePtr<Zen::FZenHttpRequestPool> RequestPool;

	// Newer connection pool and request queue
	TUniquePtr<Zen::Internal::FZenHttpClientState> ClientState;

	FSaltGenerator SaltGen;
	FString ProjectPath;
	FString OplogPath;
	FAnsiString OplogRpcPath;
	FString OplogNewEntryPath;
	FString OplogPrepNewEntryPath;
	FString TempDirPath;
	const uint64 StandaloneThresholdBytes = 1 * 1024 * 1024;
	bool bAllowRead = false;
	bool bAllowEdit = false;
	bool bConnectionSucceeded = false;
};

/**
 * The zenserver connection a cook recorded in its ue.projectstore, for readers of that cook's output. The file's hostauth
 * is the credential of the cooking machine's own zenserver (see FZenProjectStoreWriter); it belongs to no other host and
 * is not read here.
 */
struct FZenProjectStoreInfo
{
	FString HostName;
	uint16 HostPort = 0;
	/** The cook connected to a zenserver on its own machine. Readers on that machine use the default service instance. */
	bool bIsLocalHost = true;
	FString ProjectId;
	FString OplogId;

	/** Reads the zenserver section of ProjectStoreFilename. False when the file is missing or names no project and oplog. */
	UE_API static bool Load(const TCHAR* ProjectStoreFilename, FZenProjectStoreInfo& OutInfo);

	/**
	 * A client for the recorded zenserver: the default service instance for a local cook, otherwise the recorded host,
	 * a hostname and port or a Unix domain socket path. The client is not yet opened on any oplog.
	 */
	[[nodiscard]] UE_API TUniquePtr<FZenStoreHttpClient> CreateClient() const;
};

}

#undef UE_API
