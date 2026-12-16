// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Serialization/DerivedData.h"

#include "Algo/Compare.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "HAL/Event.h"
#include "IO/IoDispatcher.h"
#include "IO/IoDispatcherBackend.h"
#include "IO/IoHash.h"
#include "IO/PackageId.h"
#include "Memory/CompositeBuffer.h"
#include "Memory/SharedBuffer.h"
#include "Misc/StringBuilder.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "TestHarness.h"

#if WITH_EDITORONLY_DATA
#include "Async/ParallelFor.h"
#include "Containers/SharedString.h"
#include "DerivedDataCache.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataValue.h"
#include "Templates/UniquePtr.h"
#include <atomic>
#endif

#if WITH_EDITORONLY_DATA
namespace UE::DerivedData::Private
{

/** Defined in DerivedData.cpp. */
COREUOBJECT_API int32 GetEditorDataCount();

} // UE::DerivedData::Private
#endif // WITH_EDITORONLY_DATA

namespace UE::DerivedDataTest::Private
{

static FSharedBuffer MakeSharedBuffer(uint64& Counter, uint64 Size)
{
	FUniqueBuffer Unique = FUniqueBuffer::Alloc(Size);
	TArrayView<uint64> Values(static_cast<uint64*>(Unique.GetData()), IntCastChecked<int32>(Size / sizeof(uint64)));
	uint64 Index = 0;
	for (uint64& Value : Values)
	{
		Value = ++Index * Size + Counter;
	}
	FMemory::Memset(Values.GetData() + Values.Num(), 0, Size - Values.Num() * sizeof(uint64));
	++Counter;
	return Unique.MoveToShared();
}

/** Initializes the I/O dispatcher for the scope if nothing else has. */
class FIoDispatcherScope
{
public:
	FIoDispatcherScope()
	{
		if (!FIoDispatcher::IsInitialized())
		{
			FIoDispatcher::Initialize();
			bInitialized = true;
		}
		FIoDispatcher::InitializePostSettings();
	}

	~FIoDispatcherScope()
	{
		if (bInitialized)
		{
			FIoDispatcher::Shutdown();
		}
	}

private:
	bool bInitialized = false;
};

/** Backend that serves one chunk from memory. */
class FMemoryIoBackend final : public IIoDispatcherBackend
{
public:
	FMemoryIoBackend(const FIoChunkId& InChunkId, const FSharedBuffer& InData)
		: ChunkId(InChunkId)
		, Data(InData)
	{
	}

	virtual void Initialize(TSharedRef<const FIoDispatcherBackendContext> InContext) override
	{
		Context = InContext;
	}

	virtual void ResolveIoRequests(FIoRequestList Requests, FIoRequestList& OutUnresolved) override
	{
		while (FIoRequestImpl* Request = Requests.PopHead())
		{
			if (Request->ChunkId != ChunkId)
			{
				OutUnresolved.AddTail(Request);
				continue;
			}

			const FMemoryView View = Data.GetView().Mid(Request->Options.GetOffset(), Request->Options.GetSize());
			Request->CreateBuffer(View.GetSize());
			FMemory::Memcpy(Request->GetBuffer().GetData(), View.GetData(), View.GetSize());

			TUniqueLock Lock(Mutex);
			Request->NextRequest = Completed;
			Completed = Request;
		}
		Context->WakeUpDispatcherThreadDelegate.ExecuteIfBound();
	}

	virtual FIoRequestImpl* GetCompletedIoRequests() override
	{
		TUniqueLock Lock(Mutex);
		FIoRequestImpl* Requests = Completed;
		Completed = nullptr;
		return Requests;
	}

	virtual void CancelIoRequest(FIoRequestImpl* Request) override
	{
	}

	virtual void UpdatePriorityForIoRequest(FIoRequestImpl* Request) override
	{
	}

	virtual bool DoesChunkExist(const FIoChunkId& InChunkId) const override
	{
		return InChunkId == ChunkId;
	}

	virtual TIoStatusOr<uint64> GetSizeForChunk(const FIoChunkId& InChunkId) const override
	{
		if (InChunkId == ChunkId)
		{
			return Data.GetSize();
		}
		return FIoStatus(EIoErrorCode::NotFound);
	}

	virtual TIoStatusOr<FIoMappedRegion> OpenMapped(const FIoChunkId& InChunkId, const FIoReadOptions& Options) override
	{
		return FIoStatus(EIoErrorCode::NotFound);
	}

	virtual const TCHAR* GetName() const override
	{
		return TEXT("DerivedDataTest");
	}

private:
	FIoChunkId ChunkId;
	FSharedBuffer Data;
	TSharedPtr<const FIoDispatcherBackendContext> Context;
	FMutex Mutex;
	FIoRequestImpl* Completed = nullptr;
};

#if WITH_EDITORONLY_DATA
using DerivedData::Private::GetEditorDataCount;

static bool IsEditorData(const FDerivedData& DerivedData)
{
	return DerivedData.GetChunkId().GetChunkType() == EIoChunkType::EditorDerivedData;
}

static uint64 GetEditorDataId(const FIoChunkId& ChunkId)
{
	uint64 Id;
	FMemory::Memcpy(&Id, ChunkId.GetData(), sizeof(Id));
	return Id;
}

/** Checks that every editor entry is released by the end of the test, then exercises table shutdown. */
struct FEditorDataLeakCheck
{
	FEditorDataLeakCheck()
	{
		UE::DerivedData::IoStore::InitializeIoDispatcher();
	}

	~FEditorDataLeakCheck()
	{
		CHECK(GetEditorDataCount() == 0);
		UE::DerivedData::IoStore::TearDownIoDispatcher();
		CHECK(GetEditorDataCount() == 0);
		// Leave the table usable by any test that runs later in this process.
		UE::DerivedData::IoStore::InitializeIoDispatcher();
	}
};
#endif // WITH_EDITORONLY_DATA

} // UE::DerivedDataTest::Private

namespace UE
{

TEST_CASE("CoreUObject::Serialization::DerivedData", "[CoreUObject][Serialization]")
{
	using namespace DerivedData;
	using namespace DerivedDataTest::Private;
	uint64 Counter = 0;

#if WITH_EDITORONLY_DATA
	const FEditorDataLeakCheck LeakCheck;
#endif

	SECTION("Null Request")
	{
		FDerivedDataIoRequest Request;
		CHECK(Request.IsNull());
		CHECK_FALSE(Request);
	}

	SECTION("Empty Batch")
	{
		bool bComplete = false;
		FDerivedDataIoResponse Response;
		FDerivedDataIoBatch Batch;
		CHECK(Batch.IsEmpty());
		Batch.Dispatch(Response, {}, [&bComplete] { bComplete = true; });
		CHECK(bComplete);
		CHECK(Response.IsNull());
		CHECK(Response.Poll());
		CHECK(Response.Cancel());
		CHECK(Response.GetOverallStatus() == EDerivedDataIoStatus::Ok);
	}

	SECTION("Null")
	{
		const FDerivedData DerivedData;

		CHECK(DerivedData.IsNull());
		CHECK_FALSE(DerivedData);
		CHECK(WriteToString<64>(DerivedData) == TEXTVIEW("Null"));
		CHECK(DerivedData.ReferenceEquals(FDerivedData::Null));
		CHECK(DerivedData.ReferenceHash() == FDerivedData::Null.ReferenceHash());
	#if WITH_EDITORONLY_DATA
		CHECK(DerivedData.GetName().IsEmpty());
		CHECK(DerivedData.GetFlags() == EDerivedDataFlags::None);
	#endif

		FEventRef Event;

		FDerivedDataIoResponse Response;
		CHECK(Response.IsNull());
		CHECK_FALSE(Response);

		TArray<FDerivedDataIoRequest, TInlineAllocator<4>> Requests;
		{
			FDerivedDataIoBatch Batch;
			CHECK(Batch.IsEmpty());
			Requests.Add(Batch.Read(DerivedData, {}));
			Requests.Add(Batch.Cache(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, {}));
		#if WITH_EDITORONLY_DATA
			Requests.Add(Batch.Compress(DerivedData));
		#endif
			CHECK_FALSE(Batch.IsEmpty());
			Batch.Dispatch(Response, {}, [&Event] { Event->Trigger(); });
			CHECK(Batch.IsEmpty());
		}

		Event->Wait();

		CHECK_FALSE(Response.IsNull());
		CHECK(Response);

		CHECK(Response.Poll());
		CHECK(Response.Cancel());
		CHECK(Response.GetOverallStatus() == EDerivedDataIoStatus::Error);

		for (const FDerivedDataIoRequest& Request : Requests)
		{
			CHECK(Response.GetStatus(Request) == EDerivedDataIoStatus::Error);
			CHECK(Response.GetData(Request).IsNull());
			CHECK(Response.GetSize(Request) == 0);
		#if WITH_EDITORONLY_DATA
			CHECK(Response.GetHash(Request) == nullptr);
			CHECK(Response.GetCacheKey(Request) == nullptr);
			CHECK(Response.GetCacheValueId(Request) == nullptr);
			CHECK(Response.GetCompressedData(Request) == nullptr);
		#endif
		}
	}

	SECTION("Cooked")
	{
		const FIoChunkId ChunkId = CreateIoChunkId(0x0123456789abcdef, 0, EIoChunkType::DerivedData);
		const FDerivedData DerivedData(ChunkId);
		const FDerivedData DerivedDataCopy(ChunkId);

		CHECK_FALSE(DerivedData.IsNull());
		CHECK(DerivedData);
		CHECK(DerivedData.IsCooked());
		CHECK(DerivedData.GetChunkId() == ChunkId);
		CHECK(WriteToString<64>(DerivedData).ToView() == WriteToString<64>(TEXTVIEW("Chunk: ID "), ChunkId));
		CHECK(DerivedData.ReferenceEquals(DerivedDataCopy));
		CHECK(DerivedData.ReferenceHash() == DerivedDataCopy.ReferenceHash());
		CHECK_FALSE(DerivedData.ReferenceEquals(FDerivedData::Null));

		TArray<uint8> Bytes;
		{
			FMemoryWriter Writer(Bytes, /*bIsPersistent*/ true);
			FDerivedData Saved = DerivedData;
			Saved.Serialize(Writer, nullptr);
		}
		// Only a package archive stores derived data. Any other persistent archive stores the index of a null reference.
		CHECK(Bytes.Num() == sizeof(int32));

		FDerivedData Loaded = DerivedData;
		{
			FMemoryReader Reader(Bytes, /*bIsPersistent*/ true);
			Loaded.Serialize(Reader, nullptr);
		}
		CHECK(Loaded.IsNull());
	}

	SECTION("CookedChunk")
	{
		const FIoDispatcherScope IoDispatcherScope;
		FIoDispatcher& IoDispatcher = FIoDispatcher::Get();

		const FPackageId PackageId = FPackageId::FromValue(0x0123456789abcdef);
		const FPackageId OtherPackageId = FPackageId::FromValue(0xfedcba9876543210);

		const FIoChunkId ChunkId = CreateDerivedDataChunkId(PackageId, 7, EIoDerivedDataChunkFlags::None);
		const FIoChunkId OptionalChunkId = CreateDerivedDataChunkId(PackageId, 7, EIoDerivedDataChunkFlags::Optional);
		const FIoChunkId OptionalSegmentChunkId = CreateDerivedDataChunkId(PackageId, 7, EIoDerivedDataChunkFlags::OptionalSegment);
		CHECK(ChunkId.GetChunkType() == EIoChunkType::DerivedData);
		CHECK(GetIoChunkPackageId(ChunkId) == PackageId);

		// The ID is unique to the package, the index, and the flags.
		CHECK(ChunkId == CreateDerivedDataChunkId(PackageId, 7, EIoDerivedDataChunkFlags::None));
		CHECK(ChunkId != CreateDerivedDataChunkId(PackageId, 8, EIoDerivedDataChunkFlags::None));
		CHECK(ChunkId != CreateDerivedDataChunkId(OtherPackageId, 7, EIoDerivedDataChunkFlags::None));
		CHECK(ChunkId != OptionalChunkId);
		CHECK(ChunkId != OptionalSegmentChunkId);
		CHECK(OptionalChunkId != OptionalSegmentChunkId);

		CHECK_FALSE(IsOptionalIoChunkId(ChunkId));
		CHECK(IsOptionalIoChunkId(OptionalChunkId));
		CHECK_FALSE(IsOptionalIoChunkId(OptionalSegmentChunkId));
		CHECK(IsOptionalIoChunkId(CreateDerivedDataChunkId(PackageId, (1 << 22) - 1, EIoDerivedDataChunkFlags::Optional | EIoDerivedDataChunkFlags::OptionalSegment)));
		CHECK_FALSE(IsOptionalIoChunkId(CreateDerivedDataChunkId(PackageId, (1 << 22) - 1, EIoDerivedDataChunkFlags::None)));
		CHECK(IsOptionalIoChunkId(CreateBulkDataIoChunkId(PackageId.Value(), 0, 0, EIoChunkType::OptionalBulkData)));
		CHECK_FALSE(IsOptionalIoChunkId(CreateBulkDataIoChunkId(PackageId.Value(), 0, 0, EIoChunkType::BulkData)));
		CHECK_FALSE(IsOptionalIoChunkId(FIoChunkId::InvalidChunkId));

		// The data is a range of a bulk data chunk, as it is in a cooked package.
		constexpr uint64 DataOffset = 256;
		constexpr uint64 DataSize = 1024;
		const FSharedBuffer BulkData = MakeSharedBuffer(Counter, 4096);
		const FMemoryView Data = BulkData.GetView().Mid(DataOffset, DataSize);
		const FIoChunkId BulkDataChunkId = CreateBulkDataIoChunkId(PackageId.Value(), 0, 0, EIoChunkType::BulkData);
		IoDispatcher.Mount(MakeShared<FMemoryIoBackend>(BulkDataChunkId, BulkData));

		const FDerivedData DerivedData(ChunkId);
		CHECK(DerivedData.IsCooked());

		struct FResult
		{
			EDerivedDataIoStatus Status = EDerivedDataIoStatus::Unknown;
			uint64 Size = 0;
			FSharedBuffer Data;
		};

		const auto Dispatch = [&DerivedData](const FDerivedDataIoOptions& Options, FResult& OutRead, FResult& OutExists)
		{
			FEventRef Event;
			FDerivedDataIoResponse Response;
			FDerivedDataIoBatch Batch;
			const FDerivedDataIoRequest Read = Batch.Read(DerivedData, Options);
			const FDerivedDataIoRequest Exists = Batch.Exists(DerivedData, FDerivedDataIoOptions(Options.GetOffset(), Options.GetSize()));
			Batch.Dispatch(Response, [&Event] { Event->Trigger(); });
			Event->Wait();
			OutRead = {Response.GetStatus(Read), Response.GetSize(Read), Response.GetData(Read)};
			OutExists = {Response.GetStatus(Exists), Response.GetSize(Exists)};
		};

		FResult Read;
		FResult Exists;

		// Requests fail until the ID is mapped.
		Dispatch({}, Read, Exists);
		CHECK(Read.Status == EDerivedDataIoStatus::Error);
		CHECK(Exists.Status == EDerivedDataIoStatus::Error);
		CHECK_FALSE(IoDispatcher.DoesChunkExist(ChunkId));

		IoDispatcher.AddDerivedDataChunk(ChunkId, BulkDataChunkId, DataOffset, DataSize);
		CHECK(IoDispatcher.DoesChunkExist(ChunkId));
		CHECK(IoDispatcher.GetSizeForChunk(ChunkId).ConsumeValueOrDie() == DataSize);
		CHECK_FALSE(IoDispatcher.DoesChunkExist(OptionalChunkId));

		Dispatch({}, Read, Exists);
		CHECK(Read.Status == EDerivedDataIoStatus::Ok);
		CHECK(Read.Size == DataSize);
		CHECK(Read.Data.GetView().EqualBytes(Data));
		CHECK(Exists.Status == EDerivedDataIoStatus::Ok);
		CHECK(Exists.Size == DataSize);

		// Offsets are relative to the data and the size is limited to the data.
		Dispatch(FDerivedDataIoOptions(1000), Read, Exists);
		CHECK(Read.Status == EDerivedDataIoStatus::Ok);
		CHECK(Read.Data.GetView().EqualBytes(Data.Mid(1000)));
		CHECK(Exists.Status == EDerivedDataIoStatus::Ok);
		CHECK(Exists.Size == DataSize - 1000);

		Dispatch(FDerivedDataIoOptions(100, 50), Read, Exists);
		CHECK(Read.Status == EDerivedDataIoStatus::Ok);
		CHECK(Read.Data.GetView().EqualBytes(Data.Mid(100, 50)));
		CHECK(Exists.Size == 50);

		uint8 Target[64];
		Dispatch(FDerivedDataIoOptions(MakeMemoryView(Target), 512), Read, Exists);
		CHECK(Read.Status == EDerivedDataIoStatus::Ok);
		CHECK(Read.Data.GetData() == Target);
		CHECK(MakeMemoryView(Target).EqualBytes(Data.Mid(512, sizeof(Target))));

		// A read that starts past the end of the data fails without reaching the chunk that stores it.
		Dispatch(FDerivedDataIoOptions(2048), Read, Exists);
		CHECK(Read.Status == EDerivedDataIoStatus::Error);

		// Requests fail once the package is removed.
		IoDispatcher.RemoveDerivedDataChunks(OtherPackageId);
		CHECK(IoDispatcher.DoesChunkExist(ChunkId));
		IoDispatcher.RemoveDerivedDataChunks(PackageId);
		CHECK_FALSE(IoDispatcher.DoesChunkExist(ChunkId));
		Dispatch({}, Read, Exists);
		CHECK(Read.Status == EDerivedDataIoStatus::Error);
		CHECK(Exists.Status == EDerivedDataIoStatus::Error);
		CHECK(Exists.Size == 0);
	}

#if WITH_EDITORONLY_DATA
	SECTION("EditorConstruct")
	{
		const FSharedBuffer Source = MakeSharedBuffer(Counter, 1024);
		const int32 InitialCount = GetEditorDataCount();
		const FDerivedData DerivedData(TEXTVIEW("A"), Source);
		const FDerivedData DerivedDataCopy(TEXTVIEW("B"), Source);
		CHECK(GetEditorDataCount() == InitialCount + 2);

		CHECK(IsEditorData(DerivedData));
		CHECK_FALSE(DerivedData.IsCooked());
		CHECK(DerivedData.GetChunkId().GetChunkType() == EIoChunkType::EditorDerivedData);
		CHECK(DerivedData.GetChunkId() != DerivedDataCopy.GetChunkId());
		CHECK(GetEditorDataId(DerivedData.GetChunkId()) != 0);
		CHECK(GetEditorDataId(DerivedDataCopy.GetChunkId()) == GetEditorDataId(DerivedData.GetChunkId()) + 1);
		CHECK(DerivedData.GetChunkId().GetData()[8] == 0);
		CHECK(DerivedData.GetChunkId().GetData()[9] == 0);
		CHECK(DerivedData.GetChunkId().GetData()[10] == 0);
		CHECK(DerivedData.ReferenceEquals(DerivedDataCopy));
		CHECK(DerivedData.ReferenceHash() == DerivedDataCopy.ReferenceHash());
		CHECK_FALSE(DerivedData.ReferenceEquals(FDerivedData(TEXTVIEW("C"), MakeSharedBuffer(Counter, 1024))));
	}

	SECTION("EditorCopy")
	{
		constexpr uint64 Size = 4 * 1024;
		const FSharedBuffer Source = MakeSharedBuffer(Counter, Size);
		const int32 InitialCount = GetEditorDataCount();

		TUniquePtr<FDerivedData> Original = MakeUnique<FDerivedData>(TEXTVIEW("Original"), Source);
		CHECK(GetEditorDataCount() == InitialCount + 1);

		const FDerivedData Copy = *Original;
		CHECK(GetEditorDataCount() == InitialCount + 1);
		CHECK(Copy.GetChunkId() == Original->GetChunkId());
		CHECK(Copy.GetFlags() == Original->GetFlags());
		CHECK(Copy.ReferenceEquals(*Original));
		CHECK(Copy.ReferenceHash() == Original->ReferenceHash());
		CHECK(Copy.GetName() == Original->GetName());

		Original.Reset();
		CHECK(GetEditorDataCount() == InitialCount + 1);
		CHECK(Copy.GetName() == TEXTVIEW("Original"));

		FEventRef Event;
		FDerivedDataIoResponse Response;
		FDerivedDataIoRequest Request;
		{
			FDerivedDataIoBatch Batch;
			Request = Batch.Read(Copy);
			Batch.Dispatch(Response, [&Event] { Event->Trigger(); });
		}
		Event->Wait();

		CHECK(Response.GetStatus(Request) == EDerivedDataIoStatus::Ok);
		CHECK(Response.GetData(Request).GetView().EqualBytes(Source.GetView()));
	}

	SECTION("EditorMove")
	{
		const FSharedBuffer Source = MakeSharedBuffer(Counter, 1024);
		FDerivedData DerivedData(TEXTVIEW("Move"), Source);
		const FIoChunkId ChunkId = DerivedData.GetChunkId();
		const int32 InitialCount = GetEditorDataCount();

		FDerivedData Moved(MoveTemp(DerivedData));
		CHECK(DerivedData.IsNull());
		CHECK(DerivedData.GetFlags() == EDerivedDataFlags::None);
		CHECK(Moved.GetChunkId() == ChunkId);
		CHECK(Moved.GetFlags() == EDerivedDataFlags::Required);
		CHECK(GetEditorDataCount() == InitialCount);

		FDerivedData MoveAssigned;
		MoveAssigned = MoveTemp(Moved);
		CHECK(Moved.IsNull());
		CHECK(MoveAssigned.GetChunkId() == ChunkId);
		CHECK(MoveAssigned.GetName() == TEXTVIEW("Move"));
		CHECK(GetEditorDataCount() == InitialCount);

		MoveAssigned.Reset();
		CHECK(MoveAssigned.IsNull());
		CHECK(GetEditorDataCount() == InitialCount - 1);
	}

	SECTION("EditorAssign")
	{
		const int32 InitialCount = GetEditorDataCount();
		{
			FDerivedData DerivedData(TEXTVIEW("A"), MakeSharedBuffer(Counter, 1024));
			const FDerivedData Other(TEXTVIEW("B"), MakeSharedBuffer(Counter, 1024));
			CHECK(GetEditorDataCount() == InitialCount + 2);

			DerivedData = Other;
			CHECK(GetEditorDataCount() == InitialCount + 1);
			CHECK(DerivedData.GetChunkId() == Other.GetChunkId());
			CHECK(DerivedData.GetName() == TEXTVIEW("B"));

			const FDerivedData& Alias = DerivedData;
			DerivedData = Alias;
			CHECK(GetEditorDataCount() == InitialCount + 1);
			CHECK(DerivedData.GetChunkId() == Other.GetChunkId());

			DerivedData.SetFlags(EDerivedDataFlags::MemoryMapped);
			CHECK(DerivedData.GetFlags() == EDerivedDataFlags::MemoryMapped);
			CHECK(Other.GetFlags() == EDerivedDataFlags::Required);
		}
		CHECK(GetEditorDataCount() == InitialCount);
	}

	SECTION("EditorSerialize")
	{
		const FSharedBuffer Source = MakeSharedBuffer(Counter, 1024);
		FDerivedData Saved(TEXTVIEW("Saved"), Source);
		Saved.SetFlags(EDerivedDataFlags::MemoryMapped);

		TArray<uint8> Bytes;
		{
			FMemoryWriter Writer(Bytes, /*bIsPersistent*/ true);
			Saved.Serialize(Writer, nullptr);
		}
		CHECK(Bytes.Num() == sizeof(int32));
		CHECK(IsEditorData(Saved));

		FDerivedData Loaded(TEXTVIEW("Loaded"), Source);
		const int32 InitialCount = GetEditorDataCount();
		{
			FMemoryReader Reader(Bytes, /*bIsPersistent*/ true);
			Loaded.Serialize(Reader, nullptr);
		}
		CHECK(Loaded.IsNull());
		CHECK(Loaded.GetFlags() == EDerivedDataFlags::None);
		CHECK(GetEditorDataCount() == InitialCount - 1);
	}

	SECTION("EditorConcurrency")
	{
		const FSharedBuffer Source = MakeSharedBuffer(Counter, 256);
		const FDerivedData Shared(TEXTVIEW("Shared"), Source);
		const int32 InitialCount = GetEditorDataCount();

		std::atomic<int32> MismatchCount = 0;
		ParallelFor(256, [&Shared, &Source, &MismatchCount](int32 Index)
		{
			const FDerivedData Local(WriteToString<32>(TEXTVIEW("Local"), Index).ToView(), Source);
			TArray<FDerivedData, TInlineAllocator<8>> Copies;
			for (int32 CopyIndex = 0; CopyIndex < 4; ++CopyIndex)
			{
				Copies.Add(Shared);
				Copies.Add(Local);
			}
			for (const FDerivedData& Copy : Copies)
			{
				if (!IsEditorData(Copy) || !Copy.ReferenceEquals(Shared))
				{
					MismatchCount.fetch_add(1, std::memory_order_relaxed);
				}
			}
			if (Copies[0].GetChunkId() != Shared.GetChunkId() || Copies[1].GetChunkId() != Local.GetChunkId())
			{
				MismatchCount.fetch_add(1, std::memory_order_relaxed);
			}
		});

		CHECK(MismatchCount.load() == 0);
		CHECK(GetEditorDataCount() == InitialCount);
	}

	SECTION("CompositeBuffer")
	{
		constexpr uint64 HalfSize = 32 * 1024;
		const FCompositeBuffer Source(MakeSharedBuffer(Counter, HalfSize), MakeSharedBuffer(Counter, HalfSize));
		const FIoHash SourceHash = FIoHash::HashBuffer(Source);
		const FDerivedData DerivedData(TEXTVIEW("CompositeBuffer"), Source);
		const FDerivedData DerivedDataCopy(TEXTVIEW("CompositeBufferCopy"), Source.ToShared());

		CHECK_FALSE(DerivedData.IsNull());
		CHECK(DerivedData);
		CHECK(DerivedData.GetFlags() == EDerivedDataFlags::Required);
		CHECK(WriteToString<128>(DerivedData).ToView() == WriteToString<128>(TEXTVIEW("Buffer: Size "),
			HalfSize * 2, TEXTVIEW(" Hash "), SourceHash, TEXTVIEW(" for CompositeBuffer")));
		CHECK(DerivedData.ReferenceEquals(DerivedDataCopy));
		CHECK(DerivedData.ReferenceHash() == DerivedDataCopy.ReferenceHash());
		CHECK(DerivedData.GetName() == TEXTVIEW("CompositeBuffer"));

		FEventRef Event;

		FUniqueBuffer Target = FUniqueBuffer::Alloc(HalfSize);
		FDerivedDataIoResponse Response;
		TArray<FDerivedDataIoRequest, TInlineAllocator<7>> Requests;
		{
			FDerivedDataIoBatch Batch;
			Requests.Add(Batch.Read(DerivedData, {}));
			Requests.Add(Batch.Cache(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, FDerivedDataIoOptions(HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(HalfSize, HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(Target, HalfSize / 2)));
		#if WITH_EDITORONLY_DATA
			Requests.Add(Batch.Compress(DerivedData));
		#endif
			Batch.Dispatch(Response, {}, [&Event] { Event->Trigger(); });
		}
		Event->Wait();

		CHECK(Response.Poll());
		CHECK(Response.Cancel());
		CHECK(Response.GetOverallStatus() == EDerivedDataIoStatus::Ok);

		for (const FDerivedDataIoRequest& Request : Requests)
		{
			CHECK(Response.GetStatus(Request) == EDerivedDataIoStatus::Ok);
			const FIoHash* RequestHash = Response.GetHash(Request);
			CHECKED_IF(RequestHash)
			{
				CHECK(*RequestHash == SourceHash);
			}
			CHECK(Response.GetCacheKey(Request) == nullptr);
			CHECK(Response.GetCacheValueId(Request) == nullptr);
		}

		CHECK(Response.GetData(Requests[0]).GetSize() == HalfSize * 2);
		CHECK(Response.GetData(Requests[1]).IsNull());
		CHECK(Response.GetData(Requests[2]).IsNull());
		CHECK(Response.GetData(Requests[3]).IsNull());
		CHECK(Response.GetData(Requests[4]) == Source.GetSegments()[1]);
		CHECK(FCompositeBuffer(Response.GetData(Requests[5])).EqualBytes(Source.Mid(HalfSize / 2, HalfSize)));
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetData(Requests[6]).IsNull());
	#endif

		CHECK(Response.GetSize(Requests[0]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[1]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[2]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[3]) == HalfSize);
		CHECK(Response.GetSize(Requests[4]) == HalfSize);
		CHECK(Response.GetSize(Requests[5]) == HalfSize);
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetSize(Requests[6]) == HalfSize * 2);
	#endif

	#if WITH_EDITORONLY_DATA
		const FCompressedBuffer* Compressed = Response.GetCompressedData(Requests[6]);
		CHECKED_IF(Compressed)
		{
			CHECK(Compressed->GetRawHash() == SourceHash);
			CHECK(Compressed->GetRawSize() == HalfSize * 2);
		}
	#endif

		Response.Reset();
		CHECK(Response.IsNull());
		CHECK(Response.GetStatus(Requests[0]) == EDerivedDataIoStatus::Error);
		CHECK(Response.GetData(Requests[0]).IsNull());
	}

	SECTION("CompressedBuffer")
	{
		constexpr uint64 HalfSize = 16 * 1024;
		const FSharedBuffer RawSource = MakeSharedBuffer(Counter, HalfSize * 2);
		const FCompressedBuffer Source = FValue::Compress(RawSource, HalfSize).GetData();
		const FDerivedData DerivedData(TEXTVIEW("CompressedBuffer"), Source);
		const FDerivedData DerivedDataCopy(TEXTVIEW("CompressedBufferCopy"), Source);

		CHECK_FALSE(DerivedData.IsNull());
		CHECK(DerivedData);
		CHECK(DerivedData.GetFlags() == EDerivedDataFlags::Required);
		CHECK(WriteToString<128>(DerivedData).ToView() == WriteToString<128>(TEXTVIEW("Buffer: CompressedSize "),
			Source.GetCompressedSize(), TEXTVIEW(" Size "), Source.GetRawSize(), TEXTVIEW(" Hash "),
			Source.GetRawHash(), TEXTVIEW(" for CompressedBuffer")));
		CHECK(DerivedData.ReferenceEquals(DerivedDataCopy));
		CHECK(DerivedData.ReferenceHash() == DerivedDataCopy.ReferenceHash());
		CHECK(DerivedData.GetName() == TEXTVIEW("CompressedBuffer"));

		FEventRef Event;

		FUniqueBuffer Target = FUniqueBuffer::Alloc(HalfSize);
		FDerivedDataIoResponse Response;
		TArray<FDerivedDataIoRequest, TInlineAllocator<7>> Requests;
		{
			FDerivedDataIoBatch Batch;
			Requests.Add(Batch.Read(DerivedData, {}));
			Requests.Add(Batch.Cache(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, FDerivedDataIoOptions(HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(HalfSize, HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(Target, HalfSize / 2)));
		#if WITH_EDITORONLY_DATA
			Requests.Add(Batch.Compress(DerivedData));
		#endif
			Batch.Dispatch(Response, {}, [&Event] { Event->Trigger(); });
		}
		Event->Wait();

		CHECK(Response.Poll());
		CHECK(Response.Cancel());
		CHECK(Response.GetOverallStatus() == EDerivedDataIoStatus::Ok);

		for (const FDerivedDataIoRequest& Request : Requests)
		{
			CHECK(Response.GetStatus(Request) == EDerivedDataIoStatus::Ok);
			const FIoHash* RequestHash = Response.GetHash(Request);
			CHECKED_IF(RequestHash)
			{
				CHECK(*RequestHash == Source.GetRawHash());
			}
			CHECK(Response.GetCacheKey(Request) == nullptr);
			CHECK(Response.GetCacheValueId(Request) == nullptr);
		}

		CHECK(Response.GetData(Requests[0]).GetSize() == HalfSize * 2);
		CHECK(Response.GetData(Requests[1]).IsNull());
		CHECK(Response.GetData(Requests[2]).IsNull());
		CHECK(Response.GetData(Requests[3]).IsNull());
		CHECK(Response.GetData(Requests[4]).GetView().EqualBytes(RawSource.GetView().Right(HalfSize)));
		CHECK(Response.GetData(Requests[5]).GetView().EqualBytes(RawSource.GetView().Mid(HalfSize / 2, HalfSize)));
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetData(Requests[6]).IsNull());
	#endif

		CHECK(Response.GetSize(Requests[0]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[1]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[2]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[3]) == HalfSize);
		CHECK(Response.GetSize(Requests[4]) == HalfSize);
		CHECK(Response.GetSize(Requests[5]) == HalfSize);
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetSize(Requests[6]) == HalfSize * 2);
	#endif

	#if WITH_EDITORONLY_DATA
		const FCompressedBuffer* Compressed = Response.GetCompressedData(Requests[6]);
		CHECKED_IF(Compressed)
		{
			CHECK(Compressed->GetRawHash() == Source.GetRawHash());
			CHECK(Compressed->GetRawSize() == Source.GetRawSize());
			CHECK(Compressed->GetCompressedSize() == Source.GetCompressedSize());
			CHECK(Algo::Compare(Compressed->GetCompressed().GetSegments(), Source.GetCompressed().GetSegments()));
		}
	#endif
	}

	SECTION("CacheRecord")
	{
		constexpr uint64 HalfSize = 8 * 1024;
		const FSharedBuffer RawValue = MakeSharedBuffer(Counter, HalfSize * 2);
		const FValue Value = FValue::Compress(RawValue, HalfSize);
		const FCacheKey Key{FCacheBucket(ANSITEXTVIEW("Test")), Value.GetRawHash()};
		const FValueId ValueId = FValueId::FromName(ANSITEXTVIEW("Value"));

		FCacheRecordBuilder RecordBuilder(Key);
		RecordBuilder.AddValue(ValueId, Value);

		// Run against an isolated in-memory cache rather than the global GetCache().
		TUniquePtr<ICache> Cache(CreateCache(TEXTVIEW("(Memory=(Type=Memory))")));
		REQUIRE(Cache);

		FRequestOwner PutOwner(EPriority::Blocking);
		Cache->Put({{{TEXTVIEW("CacheRecord")}, RecordBuilder.Build()}}, PutOwner);
		PutOwner.Wait();

		const FDerivedData DerivedData(TEXTVIEW("CacheRecord"), Key, ValueId);
		const FDerivedData DerivedDataCopy(TEXTVIEW("CacheRecordCopy"), Key, ValueId);

		CHECK_FALSE(DerivedData.IsNull());
		CHECK(DerivedData);
		CHECK(DerivedData.GetFlags() == EDerivedDataFlags::Required);
		CHECK(WriteToString<128>(DerivedData).ToView() == WriteToString<128>(TEXTVIEW("Cache: Key "), Key,
			TEXTVIEW(" ID "), ValueId, TEXTVIEW(" for CacheRecord")));
		CHECK(DerivedData.ReferenceEquals(DerivedDataCopy));
		CHECK(DerivedData.ReferenceHash() == DerivedDataCopy.ReferenceHash());
		CHECK(DerivedData.GetName() == TEXTVIEW("CacheRecord"));

		FEventRef Event;

		FUniqueBuffer Target = FUniqueBuffer::Alloc(HalfSize);
		FDerivedDataIoResponse Response;
		TArray<FDerivedDataIoRequest, TInlineAllocator<7>> Requests;
		{
			FDerivedDataIoBatch Batch;
			Batch.SetCache(*Cache);
			Requests.Add(Batch.Read(DerivedData, {}));
			Requests.Add(Batch.Cache(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, FDerivedDataIoOptions(HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(HalfSize, HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(Target, HalfSize / 2)));
		#if WITH_EDITORONLY_DATA
			Requests.Add(Batch.Compress(DerivedData));
		#endif
			Batch.Dispatch(Response, {}, [&Event] { Event->Trigger(); });
		}
		Event->Wait();

		CHECK(Response.Poll());
		CHECK(Response.Cancel());
		CHECK(Response.GetOverallStatus() == EDerivedDataIoStatus::Ok);

		for (const FDerivedDataIoRequest& Request : Requests)
		{
			CHECK(Response.GetStatus(Request) == EDerivedDataIoStatus::Ok);

			const FIoHash* RequestHash = Response.GetHash(Request);
			CHECKED_IF(RequestHash)
			{
				CHECK(*RequestHash == Value.GetRawHash());
			}

			const FCacheKey* CacheKey = Response.GetCacheKey(Request);
			CHECKED_IF(CacheKey)
			{
				CHECK(*CacheKey == Key);
			}

			const FValueId* CacheValueId = Response.GetCacheValueId(Request);
			CHECKED_IF(CacheValueId)
			{
				CHECK(*CacheValueId == ValueId);
			}
		}

		CHECK(Response.GetData(Requests[0]).GetSize() == HalfSize * 2);
		CHECK(Response.GetData(Requests[1]).IsNull());
		CHECK(Response.GetData(Requests[2]).IsNull());
		CHECK(Response.GetData(Requests[3]).IsNull());
		CHECK(Response.GetData(Requests[4]).GetView().EqualBytes(RawValue.GetView().Right(HalfSize)));
		CHECK(Response.GetData(Requests[5]).GetView().EqualBytes(RawValue.GetView().Mid(HalfSize / 2, HalfSize)));
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetData(Requests[6]).IsNull());
	#endif

		CHECK(Response.GetSize(Requests[0]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[1]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[2]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[3]) == HalfSize);
		CHECK(Response.GetSize(Requests[4]) == HalfSize);
		CHECK(Response.GetSize(Requests[5]) == HalfSize);
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetSize(Requests[6]) == HalfSize * 2);
	#endif

	#if WITH_EDITORONLY_DATA
		const FCompressedBuffer* Compressed = Response.GetCompressedData(Requests[6]);
		CHECKED_IF(Compressed)
		{
			CHECK(Compressed->GetRawHash() == Value.GetRawHash());
			CHECK(Compressed->GetRawSize() == Value.GetRawSize());
		}
	#endif
	}

	SECTION("CacheValue")
	{
		constexpr uint64 HalfSize = 4 * 1024;
		const FSharedBuffer RawValue = MakeSharedBuffer(Counter, HalfSize * 2);
		const FValue Value = FValue::Compress(RawValue, HalfSize);
		const FCacheKey Key{FCacheBucket(ANSITEXTVIEW("Test")), Value.GetRawHash()};

		// Run against an isolated in-memory cache rather than the global GetCache().
		TUniquePtr<ICache> Cache(CreateCache(TEXTVIEW("(Memory=(Type=Memory))")));
		REQUIRE(Cache);

		FRequestOwner PutOwner(EPriority::Blocking);
		Cache->PutValue({{{TEXTVIEW("CacheValue")}, Key, Value}}, PutOwner);
		PutOwner.Wait();

		const FDerivedData DerivedData(TEXTVIEW("CacheValue"), Key);
		const FDerivedData DerivedDataCopy(TEXTVIEW("CacheValueCopy"), Key);

		CHECK_FALSE(DerivedData.IsNull());
		CHECK(DerivedData);
		CHECK(DerivedData.GetFlags() == EDerivedDataFlags::Required);
		CHECK(WriteToString<128>(DerivedData).ToView() == WriteToString<128>(TEXTVIEW("Cache: Key "), Key,
			TEXTVIEW(" for CacheValue")));
		CHECK(DerivedData.ReferenceEquals(DerivedDataCopy));
		CHECK(DerivedData.ReferenceHash() == DerivedDataCopy.ReferenceHash());
		CHECK(DerivedData.GetName() == TEXTVIEW("CacheValue"));

		FEventRef Event;

		FUniqueBuffer Target = FUniqueBuffer::Alloc(HalfSize);
		FDerivedDataIoResponse Response;
		TArray<FDerivedDataIoRequest, TInlineAllocator<7>> Requests;
		{
			FDerivedDataIoBatch Batch;
			Batch.SetCache(*Cache);
			Requests.Add(Batch.Read(DerivedData, {}));
			Requests.Add(Batch.Cache(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, {}));
			Requests.Add(Batch.Exists(DerivedData, FDerivedDataIoOptions(HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(HalfSize, HalfSize)));
			Requests.Add(Batch.Read(DerivedData, FDerivedDataIoOptions(Target, HalfSize / 2)));
		#if WITH_EDITORONLY_DATA
			Requests.Add(Batch.Compress(DerivedData));
		#endif
			Batch.Dispatch(Response, {}, [&Event] { Event->Trigger(); });
		}
		Event->Wait();

		CHECK(Response.Poll());
		CHECK(Response.Cancel());
		CHECK(Response.GetOverallStatus() == EDerivedDataIoStatus::Ok);

		for (const FDerivedDataIoRequest& Request : Requests)
		{
			CHECK(Response.GetStatus(Request) == EDerivedDataIoStatus::Ok);

			const FIoHash* RequestHash = Response.GetHash(Request);
			CHECKED_IF(RequestHash)
			{
				CHECK(*RequestHash == Value.GetRawHash());
			}

			const FCacheKey* CacheKey = Response.GetCacheKey(Request);
			CHECKED_IF(CacheKey)
			{
				CHECK(*CacheKey == Key);
			}

			CHECK(Response.GetCacheValueId(Request) == nullptr);
		}

		CHECK(Response.GetData(Requests[0]).GetSize() == HalfSize * 2);
		CHECK(Response.GetData(Requests[1]).IsNull());
		CHECK(Response.GetData(Requests[2]).IsNull());
		CHECK(Response.GetData(Requests[3]).IsNull());
		CHECK(Response.GetData(Requests[4]).GetView().EqualBytes(RawValue.GetView().Right(HalfSize)));
		CHECK(Response.GetData(Requests[5]).GetView().EqualBytes(RawValue.GetView().Mid(HalfSize / 2, HalfSize)));
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetData(Requests[6]).IsNull());
	#endif

		CHECK(Response.GetSize(Requests[0]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[1]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[2]) == HalfSize * 2);
		CHECK(Response.GetSize(Requests[3]) == HalfSize);
		CHECK(Response.GetSize(Requests[4]) == HalfSize);
		CHECK(Response.GetSize(Requests[5]) == HalfSize);
	#if WITH_EDITORONLY_DATA
		CHECK(Response.GetSize(Requests[6]) == HalfSize * 2);
	#endif

	#if WITH_EDITORONLY_DATA
		const FCompressedBuffer* Compressed = Response.GetCompressedData(Requests[6]);
		CHECKED_IF(Compressed)
		{
			CHECK(Compressed->GetRawHash() == Value.GetRawHash());
			CHECK(Compressed->GetRawSize() == Value.GetRawSize());
		}
	#endif
	}
#endif // WITH_EDITORONLY_DATA
}

} // UE

#endif // WITH_LOW_LEVEL_TESTS
