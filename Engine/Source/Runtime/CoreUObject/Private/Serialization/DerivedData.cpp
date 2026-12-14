// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Serialization/DerivedData.h"

#include "Containers/ArrayView.h"
#include "IO/IoDispatcher.h"
#include "Memory/SharedBuffer.h"
#include "Misc/StringBuilder.h"
#include "Misc/TVariant.h"
#include "Serialization/Archive.h"
#include <atomic>
#include <type_traits>

#if WITH_EDITORONLY_DATA
#include "Async/SharedLock.h"
#include "Async/SharedMutex.h"
#include "Async/UniqueLock.h"
#include "Compression/CompressedBuffer.h"
#include "Containers/Map.h"
#include "Containers/SharedString.h"
#include "DerivedDataCache.h"
#include "DerivedDataCacheKey.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataRequestTypes.h"
#include "DerivedDataValue.h"
#include "DerivedDataValueId.h"
#include "IO/IoHash.h"
#include "Logging/LogMacros.h"
#include "Memory/CompositeBuffer.h"
#include "Templates/UniquePtr.h"
#include "UObject/LinkerSave.h"
#endif // WITH_EDITORONLY_DATA


///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// TEMPORARY SERIALIZATION AS BULK DATA
#if WITH_EDITORONLY_DATA
#include "Async/ManualResetEvent.h"
#include "Serialization/BulkData.h"
#endif // WITH_EDITORONLY_DATA
// TEMPORARY SERIALIZATION AS BULK DATA
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

static_assert(sizeof(UE::FDerivedData) == 16);
#if !WITH_EDITORONLY_DATA
static_assert(std::is_trivially_copyable_v<UE::FDerivedData>);
static_assert(std::is_trivially_destructible_v<UE::FDerivedData>);
#endif

namespace UE::DerivedData::Private { class FIoResponseDispatcher; }

namespace UE::DerivedData::Private
{

/** Serializes the on-disk format of a reference, which is the 12 raw chunk ID bytes followed by the flags. */
static void SerializeChunkIdAndFlags(FArchive& Ar, FIoChunkId& ChunkId, EDerivedDataFlags& Flags)
{
	static_assert(sizeof(FIoChunkId) == 12);
	Ar << ChunkId;
	Ar << Flags;
}

static bool IsEditorDataChunkId(const FIoChunkId& ChunkId)
{
	return ChunkId.GetChunkType() == EIoChunkType::EditorDerivedData;
}

} // UE::DerivedData::Private

#if WITH_EDITORONLY_DATA
DEFINE_LOG_CATEGORY_STATIC(LogDerivedDataReference, Log, All);

namespace UE::DerivedData::Private
{

struct FCacheKeyWithId
{
	FCacheKey Key;
	FValueId Id;

	inline FCacheKeyWithId(const FCacheKey& InKey, const FValueId& InId)
		: Key(InKey)
		, Id(InId)
	{
	}

	inline bool operator==(const FCacheKeyWithId& Other) const
	{
		return Key == Other.Key && Id == Other.Id;
	}
};

struct FCompositeBufferWithHash
{
	FCompositeBuffer Buffer;
	FIoHash Hash;

	template <typename... ArgTypes>
	inline explicit FCompositeBufferWithHash(ArgTypes&&... Args)
		: Buffer(Forward<ArgTypes>(Args)...)
		, Hash(FIoHash::HashBuffer(Buffer))
	{
	}

	inline bool operator==(const FCompositeBufferWithHash& Other) const
	{
		return Hash == Other.Hash;
	}
};

class FEditorData
{
public:
	template <typename... ArgTypes>
	inline FEditorData(const FSharedString& InName, ArgTypes&&... Args)
		: Name(InName)
		, Data(Forward<ArgTypes>(Args)...)
	{
	}

	const FSharedString& GetName() const { return Name; }

	friend FStringBuilderBase& operator<<(FStringBuilderBase& Builder, const FEditorData& EditorData);

	bool ReferenceEquals(const FEditorData& Other) const;
	uint32 ReferenceHash() const;

	template <typename VisitorType>
	inline void Visit(VisitorType&& Visitor) const
	{
		::Visit(Visitor, Data);
	}

	inline void AddRef() const
	{
		RefCount.fetch_add(1, std::memory_order_relaxed);
	}

	/** Returns true if this released the last reference. */
	inline bool Release() const
	{
		return RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1;
	}

private:
	FSharedString Name;
	TVariant<FCompositeBufferWithHash, FCompressedBuffer, FCacheKeyWithId> Data;
	/** Starts at 1 for the reference that registers the entry. */
	mutable std::atomic<int32> RefCount = 1;
};

FStringBuilderBase& operator<<(FStringBuilderBase& Builder, const FEditorData& EditorData)
{
	struct FVisitor
	{
		inline void operator()(const FCompositeBufferWithHash& BufferWithHash) const
		{
			Builder
				<< TEXTVIEW("Buffer: Size ") << BufferWithHash.Buffer.GetSize()
				<< TEXTVIEW(" Hash ") << BufferWithHash.Hash;
		}

		inline void operator()(const FCompressedBuffer& Buffer) const
		{
			Builder
				<< TEXTVIEW("Buffer: CompressedSize ") << Buffer.GetCompressedSize()
				<< TEXTVIEW(" Size ") << Buffer.GetRawSize()
				<< TEXTVIEW(" Hash ") << Buffer.GetRawHash();
		}

		inline void operator()(const FCacheKeyWithId& CacheKeyWithId) const
		{
			Builder << TEXTVIEW("Cache: Key ") << CacheKeyWithId.Key;
			if (CacheKeyWithId.Id.IsValid())
			{
				Builder << TEXTVIEW(" ID ") << CacheKeyWithId.Id;
			}
		}

		FStringBuilderBase& Builder;
	};

	Visit(FVisitor{Builder}, EditorData.Data);
	if (!EditorData.Name.IsEmpty())
	{
		Builder << TEXTVIEW(" for ") << EditorData.Name;
	}
	return Builder;
}

bool FEditorData::ReferenceEquals(const FEditorData& Other) const
{
	if (Data.GetIndex() != Other.Data.GetIndex())
	{
		return false;
	}

	if (const FCompositeBufferWithHash* BufferWithHash = Data.TryGet<FCompositeBufferWithHash>())
	{
		return Other.Data.Get<FCompositeBufferWithHash>().Hash == BufferWithHash->Hash;
	}

	if (const FCompressedBuffer* Buffer = Data.TryGet<FCompressedBuffer>())
	{
		return Other.Data.Get<FCompressedBuffer>().GetRawHash() == Buffer->GetRawHash();
	}

	if (const FCacheKeyWithId* CacheKeyWithId = Data.TryGet<FCacheKeyWithId>())
	{
		return Other.Data.Get<FCacheKeyWithId>() == *CacheKeyWithId;
	}

	checkNoEntry();
	return false;
}

uint32 FEditorData::ReferenceHash() const
{
	struct FVisitor
	{
		inline void operator()(const FCompositeBufferWithHash& BufferWithHash)
		{
			Hash = GetTypeHash(BufferWithHash.Hash);
		}

		inline void operator()(const FCompressedBuffer& Buffer)
		{
			Hash = GetTypeHash(Buffer.GetRawHash());
		}

		inline void operator()(const FCacheKeyWithId& CacheKeyWithId)
		{
			Hash = HashCombineFast(GetTypeHash(CacheKeyWithId.Key), GetTypeHash(CacheKeyWithId.Id));
		}
		uint32 Hash = 0;
	};

	FVisitor Visitor;
	Visit(Visitor);
	return Visitor.Hash;
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

static FIoChunkId MakeEditorDataChunkId(uint64 EditorDataId)
{
	return CreateIoChunkId(EditorDataId, 0, EIoChunkType::EditorDerivedData);
}

static uint64 GetEditorDataId(const FIoChunkId& ChunkId)
{
	uint64 EditorDataId;
	FMemory::Memcpy(&EditorDataId, ChunkId.GetData(), sizeof(EditorDataId));
	return EditorDataId;
}

class FEditorDataRef;

/**
 * Global table of editor derived data entries, keyed by the ID stored in the first 8 bytes of an editor chunk ID.
 *
 * An entry is immutable after registration and its ID is never reused.
 * A thread that holds a reference to an entry may access the entry without the lock.
 */
class FEditorDataTable
{
public:
	static FEditorDataTable& Get()
	{
		static FEditorDataTable Table;
		return Table;
	}

	/** Registers a new entry with one reference and returns its ID. */
	uint64 Register(TUniquePtr<FEditorData>&& EditorData);

	void AddRef(uint64 Id);
	void Release(uint64 Id);

	/** Returns a reference to the entry, or a null reference if the ID is not registered. */
	FEditorDataRef Find(uint64 Id);

	/** Re-enables registration after Shutdown. */
	void Initialize();

	/** Frees every entry and rejects registration until Initialize is called. */
	void Shutdown();

	int32 Num() const;

private:
	FEditorDataTable() = default;

	inline const FEditorData* FindLocked(uint64 Id) const
	{
		const TUniquePtr<FEditorData>* EditorData = Entries.Find(Id);
		return EditorData ? EditorData->Get() : nullptr;
	}

	mutable FSharedMutex Mutex;
	TMap<uint64, TUniquePtr<FEditorData>> Entries;
	std::atomic<uint64> NextId = 1;
	bool bIsShutDown = false;
};

/** Move-only owner of one reference to an entry in FEditorDataTable. */
class FEditorDataRef
{
public:
	FEditorDataRef() = default;

	FEditorDataRef(const FEditorDataRef&) = delete;
	FEditorDataRef& operator=(const FEditorDataRef&) = delete;

	inline FEditorDataRef(FEditorDataRef&& Other)
		: Id(Other.Id)
		, EditorData(Other.EditorData)
	{
		Other.Id = 0;
		Other.EditorData = nullptr;
	}

	inline FEditorDataRef& operator=(FEditorDataRef&& Other)
	{
		if (this != &Other)
		{
			Reset();
			Id = Other.Id;
			EditorData = Other.EditorData;
			Other.Id = 0;
			Other.EditorData = nullptr;
		}
		return *this;
	}

	inline ~FEditorDataRef()
	{
		Reset();
	}

	inline void Reset()
	{
		if (EditorData)
		{
			EditorData = nullptr;
			FEditorDataTable::Get().Release(Id);
			Id = 0;
		}
	}

	inline explicit operator bool() const { return !!EditorData; }

	inline const FEditorData& operator*() const { return *EditorData; }
	inline const FEditorData* operator->() const { return EditorData; }

private:
	/** Adopts a reference that the table has already added. */
	inline FEditorDataRef(uint64 InId, const FEditorData* InEditorData)
		: Id(InId)
		, EditorData(InEditorData)
	{
	}

	uint64 Id = 0;
	const FEditorData* EditorData = nullptr;

	friend FEditorDataTable;
};

uint64 FEditorDataTable::Register(TUniquePtr<FEditorData>&& EditorData)
{
	const uint64 Id = NextId.fetch_add(1, std::memory_order_relaxed);
	UE::TUniqueLock Lock(Mutex);
	checkf(!bIsShutDown, TEXT("FDerivedData may not be constructed from editor data after the table is shut down."));
	Entries.Add(Id, MoveTemp(EditorData));
	return Id;
}

void FEditorDataTable::AddRef(const uint64 Id)
{
	UE::TSharedLock Lock(Mutex);
	const FEditorData* EditorData = FindLocked(Id);
	checkf(EditorData || bIsShutDown, TEXT("FDerivedData editor data ID %" UINT64_FMT " is not registered."), Id);
	if (EditorData)
	{
		EditorData->AddRef();
	}
}

void FEditorDataTable::Release(const uint64 Id)
{
	{
		UE::TSharedLock Lock(Mutex);
		const FEditorData* EditorData = FindLocked(Id);
		checkf(EditorData || bIsShutDown, TEXT("FDerivedData editor data ID %" UINT64_FMT " is not registered."), Id);
		if (!EditorData || !EditorData->Release())
		{
			return;
		}
	}

	// The shared lock must be released before taking the exclusive lock.
	// Nothing can add a reference to this entry in the gap because the count reached zero and IDs are never reused.
	TUniquePtr<FEditorData> Removed;
	{
		UE::TUniqueLock Lock(Mutex);
		Entries.RemoveAndCopyValue(Id, Removed);
	}
}

FEditorDataRef FEditorDataTable::Find(const uint64 Id)
{
	UE::TSharedLock Lock(Mutex);
	if (const FEditorData* EditorData = FindLocked(Id))
	{
		EditorData->AddRef();
		return FEditorDataRef(Id, EditorData);
	}
	return FEditorDataRef();
}

void FEditorDataTable::Initialize()
{
	UE::TUniqueLock Lock(Mutex);
	bIsShutDown = false;
}

void FEditorDataTable::Shutdown()
{
	TMap<uint64, TUniquePtr<FEditorData>> Removed;
	{
		UE::TUniqueLock Lock(Mutex);
		Removed = MoveTemp(Entries);
		Entries.Reset();
		bIsShutDown = true;
	}

	// Any remaining entry is referenced by a leaked object or by a static that is destroyed later.
	UE_CLOGF(!Removed.IsEmpty(), LogDerivedDataReference, Warning,
		"%d editor derived data entries are still referenced at shutdown and are being freed.", Removed.Num());
}

int32 FEditorDataTable::Num() const
{
	UE::TSharedLock Lock(Mutex);
	return Entries.Num();
}

} // UE::DerivedData::Private
#endif // WITH_EDITORONLY_DATA

namespace UE
{

const FDerivedData FDerivedData::Null;

FDerivedData::FDerivedData(const FIoChunkId& InChunkId, const EDerivedDataFlags InFlags)
	: ChunkId(InChunkId)
	, Flags(InFlags)
{
	checkf(!DerivedData::Private::IsEditorDataChunkId(ChunkId),
		TEXT("A cooked FDerivedData may not use an EditorDerivedData chunk ID. ID %s"), *WriteToString<32>(ChunkId));
}

FStringBuilderBase& operator<<(FStringBuilderBase& Builder, const FDerivedData& Data)
{
#if WITH_EDITORONLY_DATA
	using namespace DerivedData::Private;
	if (IsEditorDataChunkId(Data.ChunkId))
	{
		if (const FEditorDataRef EditorData = FEditorDataTable::Get().Find(GetEditorDataId(Data.ChunkId)))
		{
			return Builder << *EditorData;
		}
	}
#endif

	if (!Data.IsNull())
	{
		return Builder << ANSITEXTVIEW("Chunk: ID ") << Data.ChunkId;
	}

	return Builder << TEXTVIEW("Null");
}

bool FDerivedData::ReferenceEquals(const FDerivedData& Other) const
{
	if (ChunkId == Other.ChunkId)
	{
		return true;
	}
#if WITH_EDITORONLY_DATA
	using namespace DerivedData::Private;
	if (IsEditorDataChunkId(ChunkId) && IsEditorDataChunkId(Other.ChunkId))
	{
		FEditorDataTable& Table = FEditorDataTable::Get();
		const FEditorDataRef EditorData = Table.Find(GetEditorDataId(ChunkId));
		const FEditorDataRef OtherEditorData = Table.Find(GetEditorDataId(Other.ChunkId));
		return EditorData && OtherEditorData && EditorData->ReferenceEquals(*OtherEditorData);
	}
#endif
	return false;
}

uint32 FDerivedData::ReferenceHash() const
{
#if WITH_EDITORONLY_DATA
	using namespace DerivedData::Private;
	if (IsEditorDataChunkId(ChunkId))
	{
		if (const FEditorDataRef EditorData = FEditorDataTable::Get().Find(GetEditorDataId(ChunkId)))
		{
			return EditorData->ReferenceHash();
		}
	}
#endif
	return GetTypeHash(ChunkId);
}

void FDerivedData::Serialize(FArchive& Ar, UObject* Owner)
{
	using namespace DerivedData::Private;

	if (!Ar.IsPersistent() || Ar.IsObjectReferenceCollector() || Ar.ShouldSkipBulkData())
	{
		return;
	}

#if WITH_EDITORONLY_DATA
	if (Ar.IsSaving() && IsEditorDataChunkId(ChunkId) && EnumHasAnyFlags(Flags, EDerivedDataFlags::Required | EDerivedDataFlags::Optional))
	{
		checkf(Ar.IsCooking(),
			TEXT("FEditorData for FDerivedData only supports saving to cooked packages. %s"), *WriteToString<256>(*this));
		FLinkerSave* Linker = Cast<FLinkerSave>(Ar.GetLinker());
		checkf(Linker, TEXT("Serializing FDerivedData requires a linker. %s"), *WriteToString<256>(*this));

		///////////////////////////////////////////////////////////////////////////////////////////////////////////////
		// TEMPORARY SERIALIZATION AS BULK DATA
#if 1
		const FDerivedData LinkerData = Linker->AddDerivedData(*this);
		uint8 CookedChunkIdBytes[sizeof(FIoChunkId)];
		FMemory::Memcpy(CookedChunkIdBytes, LinkerData.ChunkId.GetData(), sizeof(CookedChunkIdBytes));
		CookedChunkIdBytes[8] = 0;
		CookedChunkIdBytes[9] = 0;
		CookedChunkIdBytes[10] = 0;
		CookedChunkIdBytes[11] = uint8(EIoChunkType::BulkData);

		uint32 BulkDataFlags = BULKDATA_PayloadAtEndOfFile | BULKDATA_Size64Bit | BULKDATA_NoOffsetFixUp;
		// Required AND Optional is the equivalent of DuplicateNonOptional, which is implemented by writing appending
		// the bulk data twice, but that may have different offsets, and this stores one offset. Only save as Required.
		if (EnumHasAnyFlags(Flags, EDerivedDataFlags::Optional) && !EnumHasAnyFlags(Flags, EDerivedDataFlags::Required))
		{
			BulkDataFlags |= BULKDATA_OptionalPayload;
			CookedChunkIdBytes[11] = uint8(EIoChunkType::OptionalBulkData);
		}
		// Bulk Data does not support memory-mapped optional data. Optional takes priority over memory-mapped here.
		else if (EnumHasAnyFlags(Flags, EDerivedDataFlags::MemoryMapped))
		{
			BulkDataFlags |= BULKDATA_MemoryMappedPayload;
			CookedChunkIdBytes[11] = uint8(EIoChunkType::MemoryMappedBulkData);
		}

		// The linker serializes the payload into its own writer before SerializeBulkData returns.
		FByteBulkData BulkData;

		// Blocking read to populate the bulk data to be serialized later by the linker.
		{
			FManualResetEvent BatchComplete;
			FDerivedDataIoBatch Batch;
			FDerivedDataIoRequest Request = Batch.Read(*this);
			FDerivedDataIoResponse Response;
			Batch.Dispatch(Response, [&BatchComplete] { BatchComplete.Notify(); });
			BatchComplete.Wait();

			const FSharedBuffer Data = Response.GetData(Request);
			checkf(Data, TEXT("FDerivedData failed to save because data was not fetched. %s"), *WriteToString<256>(*this));

			BulkData.Lock(LOCK_READ_WRITE);
			MakeMemoryView(BulkData.Realloc(Data.GetSize()), Data.GetSize()).CopyFrom(Data);
			BulkData.Unlock();
			BulkData.SetBulkDataFlags(BulkDataFlags | BULKDATA_Force_NOT_InlinePayload);
		}

		const int32 ElementSize = 1;
		const EFileRegionType FileRegionType = EFileRegionType::None;
		Ar.SerializeBulkData(BulkData, FBulkDataSerializationParams {Owner, ElementSize, FileRegionType, EBulkDataMappingMode::None});

		FIoChunkId CookedChunkId;
		CookedChunkId.Set(CookedChunkIdBytes, sizeof(CookedChunkIdBytes));
		EDerivedDataFlags CookedFlags = LinkerData.Flags;
		return SerializeChunkIdAndFlags(Ar, CookedChunkId, CookedFlags);

		// TEMPORARY SERIALIZATION AS BULK DATA
		///////////////////////////////////////////////////////////////////////////////////////////////////////////////
#else
		FDerivedData LinkerData = Linker->AddDerivedData(*this);
		return SerializeChunkIdAndFlags(Ar, LinkerData.ChunkId, LinkerData.Flags);
#endif
	}
#endif

	// Editor chunk IDs are process-local and must never be serialized.
	if (Ar.IsSaving())
	{
		FIoChunkId SavedChunkId = IsEditorDataChunkId(ChunkId) ? FIoChunkId{} : ChunkId;
		EDerivedDataFlags SavedFlags = Flags;
		SerializeChunkIdAndFlags(Ar, SavedChunkId, SavedFlags);
	}
	else
	{
		FIoChunkId LoadedChunkId{};
		EDerivedDataFlags LoadedFlags = EDerivedDataFlags::None;
		SerializeChunkIdAndFlags(Ar, LoadedChunkId, LoadedFlags);
		if (IsEditorDataChunkId(LoadedChunkId))
		{
			LoadedChunkId = FIoChunkId{};
		}
		*this = FDerivedData(LoadedChunkId, LoadedFlags);
	}
}

#if WITH_EDITORONLY_DATA

FDerivedData::FDerivedData(const FSharedString& Name, const FSharedBuffer& Data)
	: ChunkId(DerivedData::Private::MakeEditorDataChunkId(DerivedData::Private::FEditorDataTable::Get().Register(
		MakeUnique<DerivedData::Private::FEditorData>(Name, TInPlaceType<DerivedData::Private::FCompositeBufferWithHash>(), Data))))
	, Flags(EDerivedDataFlags::Required)
{
}

FDerivedData::FDerivedData(const FSharedString& Name, const FCompositeBuffer& Data)
	: ChunkId(DerivedData::Private::MakeEditorDataChunkId(DerivedData::Private::FEditorDataTable::Get().Register(
		MakeUnique<DerivedData::Private::FEditorData>(Name, TInPlaceType<DerivedData::Private::FCompositeBufferWithHash>(), Data))))
	, Flags(EDerivedDataFlags::Required)
{
}

FDerivedData::FDerivedData(const FSharedString& Name, const FCompressedBuffer& Data)
	: ChunkId(DerivedData::Private::MakeEditorDataChunkId(DerivedData::Private::FEditorDataTable::Get().Register(
		MakeUnique<DerivedData::Private::FEditorData>(Name, TInPlaceType<FCompressedBuffer>(), Data))))
	, Flags(EDerivedDataFlags::Required)
{
}

FDerivedData::FDerivedData(const FSharedString& Name, const DerivedData::FCacheKey& Key)
	: ChunkId(DerivedData::Private::MakeEditorDataChunkId(DerivedData::Private::FEditorDataTable::Get().Register(
		MakeUnique<DerivedData::Private::FEditorData>(Name, TInPlaceType<DerivedData::Private::FCacheKeyWithId>(), Key, DerivedData::FValueId::Null))))
	, Flags(EDerivedDataFlags::Required)
{
}

FDerivedData::FDerivedData(
	const FSharedString& Name,
	const DerivedData::FCacheKey& Key,
	const DerivedData::FValueId& ValueId)
	: ChunkId(DerivedData::Private::MakeEditorDataChunkId(DerivedData::Private::FEditorDataTable::Get().Register(
		MakeUnique<DerivedData::Private::FEditorData>(Name, TInPlaceType<DerivedData::Private::FCacheKeyWithId>(), Key, ValueId))))
	, Flags(EDerivedDataFlags::Required)
{
}

FDerivedData::FDerivedData(const FDerivedData& Other)
	: ChunkId(Other.ChunkId)
	, Flags(Other.Flags)
{
	if (DerivedData::Private::IsEditorDataChunkId(ChunkId))
	{
		DerivedData::Private::FEditorDataTable::Get().AddRef(DerivedData::Private::GetEditorDataId(ChunkId));
	}
}

FDerivedData::FDerivedData(FDerivedData&& Other)
	: ChunkId(Other.ChunkId)
	, Flags(Other.Flags)
{
	Other.ChunkId = FIoChunkId{};
	Other.Flags = EDerivedDataFlags::None;
}

FDerivedData& FDerivedData::operator=(const FDerivedData& Other)
{
	// Add the new reference before releasing the old one to handle assignment from a reference to the same entry.
	if (DerivedData::Private::IsEditorDataChunkId(Other.ChunkId))
	{
		DerivedData::Private::FEditorDataTable::Get().AddRef(DerivedData::Private::GetEditorDataId(Other.ChunkId));
	}
	ReleaseEditorData();
	ChunkId = Other.ChunkId;
	Flags = Other.Flags;
	return *this;
}

FDerivedData& FDerivedData::operator=(FDerivedData&& Other)
{
	if (this != &Other)
	{
		ReleaseEditorData();
		ChunkId = Other.ChunkId;
		Flags = Other.Flags;
		Other.ChunkId = FIoChunkId{};
		Other.Flags = EDerivedDataFlags::None;
	}
	return *this;
}

FDerivedData::~FDerivedData()
{
	ReleaseEditorData();
}

void FDerivedData::ReleaseEditorData()
{
	if (DerivedData::Private::IsEditorDataChunkId(ChunkId))
	{
		DerivedData::Private::FEditorDataTable::Get().Release(DerivedData::Private::GetEditorDataId(ChunkId));
	}
}

FSharedString FDerivedData::GetName() const
{
	using namespace DerivedData::Private;
	if (IsEditorDataChunkId(ChunkId))
	{
		if (const FEditorDataRef EditorData = FEditorDataTable::Get().Find(GetEditorDataId(ChunkId)))
		{
			return EditorData->GetName();
		}
	}
	return FSharedString::Empty;
}

void FDerivedData::SetFlags(EDerivedDataFlags InFlags)
{
	Flags = InFlags;
}

#endif // WITH_EDITORONLY_DATA

} // UE

namespace UE::DerivedData::IoStore
{

void InitializeIoDispatcher()
{
#if WITH_EDITORONLY_DATA
	Private::FEditorDataTable::Get().Initialize();
#endif
}

void TearDownIoDispatcher()
{
#if WITH_EDITORONLY_DATA
	Private::FEditorDataTable::Get().Shutdown();
#endif
}

} // UE::DerivedData::IoStore

#if WITH_EDITORONLY_DATA
namespace UE::DerivedData::Private
{

/** Returns the number of live editor derived data entries. Declared by the tests that use it. */
COREUOBJECT_API int32 GetEditorDataCount()
{
	return FEditorDataTable::Get().Num();
}

} // UE::DerivedData::Private
#endif // WITH_EDITORONLY_DATA

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

namespace UE::DerivedData::Private
{

#if WITH_EDITORONLY_DATA
static inline EDerivedDataIoStatus ConvertToIoStatus(EStatus Status)
{
	switch (Status)
	{
	case EStatus::Ok:
		return EDerivedDataIoStatus::Ok;
	case EStatus::Error:
		return EDerivedDataIoStatus::Error;
	case EStatus::Canceled:
		return EDerivedDataIoStatus::Canceled;
	default:
		return EDerivedDataIoStatus::Unknown;
	}
}

static inline EPriority ConvertToDerivedDataPriority(FDerivedDataIoPriority Priority)
{
	if (Priority == FDerivedDataIoPriority::Blocking())
	{
		return EPriority::Blocking;
	}
	if (FDerivedDataIoPriority::Highest().InterpolateTo(FDerivedDataIoPriority::High(), 0.8f) < Priority)
	{
		return EPriority::Highest;
	}
	if (FDerivedDataIoPriority::High().InterpolateTo(FDerivedDataIoPriority::Normal(), 0.6f) < Priority)
	{
		return EPriority::High;
	}
	if (FDerivedDataIoPriority::Normal().InterpolateTo(FDerivedDataIoPriority::Low(), 0.4f) < Priority)
	{
		return EPriority::Normal;
	}
	if (FDerivedDataIoPriority::Low().InterpolateTo(FDerivedDataIoPriority::Lowest(), 0.2f) < Priority)
	{
		return EPriority::Low;
	}
	else
	{
		return EPriority::Lowest;
	}
}
#endif

static inline int32 ConvertToIoDispatcherPriority(FDerivedDataIoPriority Priority)
{
	static_assert(IoDispatcherPriority_Min == FDerivedDataIoPriority::Lowest().Value);
	static_assert(IoDispatcherPriority_Max == FDerivedDataIoPriority::Blocking().Value);
	static_assert(IoDispatcherPriority_Medium == FDerivedDataIoPriority::Normal().Value);
	return Priority.Value;
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

enum class EIoRequestType : uint8
{
	Read,
	Cache,
	Exists,
#if WITH_EDITORONLY_DATA
	Compress,
#endif
};

struct FIoCookedState
{
	FIoRequest Request;
	FIoChunkId ChunkId;
	std::atomic<bool> bCanceled = false;

	inline explicit FIoCookedState(const FIoChunkId& InChunkId)
		: ChunkId(InChunkId)
	{
	}
};

struct FIoEditorState
{
#if WITH_EDITORONLY_DATA
	FEditorDataRef EditorData;
	FCacheKey CacheKey;
	FValueId CacheValueId;
	FIoHash Hash;
	FCompressedBuffer CompressedData;

	inline explicit FIoEditorState(FEditorDataRef&& InEditorData)
		: EditorData(MoveTemp(InEditorData))
	{
	}
#endif
};

struct FIoRequestState
{
	TVariant<TYPE_OF_NULLPTR, FIoCookedState, FIoEditorState> State;
	FDerivedDataIoOptions Options;
	FSharedBuffer Data;
	uint64 Size = 0;
	EIoRequestType Type = EIoRequestType::Read;
	std::atomic<EDerivedDataIoStatus> Status = EDerivedDataIoStatus::Unknown;

	inline void SetStatus(EDerivedDataIoStatus NewStatus)
	{
		Status.store(NewStatus, std::memory_order_release);
	}
};

class FIoResponse
{
public:
	static FDerivedDataIoRequest Queue(
		TPimplPtr<FIoResponse>& Self,
		const FDerivedData& Data,
		const FDerivedDataIoOptions& Options,
		EIoRequestType Type);

	static void Dispatch(
		TPimplPtr<FIoResponse>& Self,
		FDerivedDataIoResponse& OutResponse,
		FDerivedDataIoPriority Priority,
		FDerivedDataIoComplete&& OnComplete);

	static inline FIoRequestState* TryGetRequest(const TPimplPtr<FIoResponse>& Self, const FDerivedDataIoRequest Handle)
	{
		return Self && Self->Requests.IsValidIndex(Handle.Index) ? &Self->Requests[Handle.Index] : nullptr;
	}

#if WITH_EDITORONLY_DATA
	static void SetCache(TPimplPtr<FIoResponse>& Self, ICache& Cache);
#endif

	~FIoResponse();

	void SetPriority(FDerivedDataIoPriority Priority);
	bool Cancel();
	bool Poll() const;

	EDerivedDataIoStatus GetOverallStatus() const;

private:
	inline void BeginRequest() { RemainingRequests.fetch_add(1, std::memory_order_relaxed); }
	void EndRequest();

#if WITH_EDITORONLY_DATA
	FRequestOwner Owner{EPriority::Normal};
	ICache* Cache = nullptr;
#endif
	TArray<FIoRequestState> Requests;
	std::atomic<uint32> RemainingRequests = 0;
	std::atomic<EDerivedDataIoStatus> OverallStatus = EDerivedDataIoStatus::Unknown;
	FDerivedDataIoComplete ResponseComplete;

	friend FIoResponseDispatcher;
};

class FIoResponseDispatcher
{
public:
	static void Dispatch(FIoResponse& Response, FDerivedDataIoPriority Priority);

private:
	FIoResponseDispatcher() = default;

	void DispatchCooked(FIoResponse& Response, FIoRequestState& Request, FIoCookedState& State);

	static FIoReadOptions MakeIoReadOptions(const FDerivedDataIoOptions& Options);
	static void OnIoRequestComplete(FIoResponse& Response, FIoRequestState& Request, TIoStatusOr<FIoBuffer> Buffer);

#if WITH_EDITORONLY_DATA
	void DispatchEditor(FIoResponse& Response, FIoRequestState& Request, FIoEditorState& Editor, int32 RequestIndex);
	static void OnCacheRecordRequestComplete(FIoResponse& Response, FCacheGetResponse&& CacheResponse);
	static void OnCacheValueRequestComplete(FIoResponse& Response, FCacheGetValueResponse&& CacheResponse);
	static void OnCacheChunkRequestComplete(FIoResponse& Response, FCacheGetChunkResponse&& CacheResponse);

	TArray<FCacheGetRequest> CacheRecordRequests;
	TArray<FCacheGetValueRequest> CacheValueRequests;
	TArray<FCacheGetChunkRequest> CacheChunkRequests;
#endif

	FIoBatch Batch;
	FDerivedDataIoPriority Priority;
};

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

FDerivedDataIoRequest FIoResponse::Queue(
	TPimplPtr<FIoResponse>& Self,
	const FDerivedData& Data,
	const FDerivedDataIoOptions& Options,
	const EIoRequestType Type)
{
	if (!Self)
	{
		Self = MakePimpl<FIoResponse>();
	}

	const int32 Index = Self->Requests.AddDefaulted();
	FIoRequestState& RequestState = Self->Requests[Index];
	RequestState.Options = Options;
	RequestState.Type = Type;

	FDerivedDataIoRequest Handle;
	Handle.Index = Index;

#if WITH_EDITORONLY_DATA
	if (IsEditorDataChunkId(Data.ChunkId))
	{
		if (FEditorDataRef EditorData = FEditorDataTable::Get().Find(GetEditorDataId(Data.ChunkId)))
		{
			RequestState.State.Emplace<FIoEditorState>(MoveTemp(EditorData));
		}
	}
	else
#endif
	if (!Data.IsNull())
	{
		RequestState.State.Emplace<FIoCookedState>(Data.ChunkId);
	}

	return Handle;
}

#if WITH_EDITORONLY_DATA
void FIoResponse::SetCache(TPimplPtr<FIoResponse>& Self, ICache& Cache)
{
	if (!Self)
	{
		Self = MakePimpl<FIoResponse>();
	}
	Self->Cache = &Cache;
}
#endif

void FIoResponse::Dispatch(
	TPimplPtr<FIoResponse>& InResponse,
	FDerivedDataIoResponse& OutResponse,
	FDerivedDataIoPriority Priority,
	FDerivedDataIoComplete&& OnComplete)
{
	// An empty batch completes immediately.
	if (!InResponse)
	{
		OutResponse.Reset();
		if (OnComplete)
		{
			Invoke(OnComplete);
		}
	}

	// Assign OutResponse early because OnComplete may reference it.
	FIoResponse& Self = *InResponse;
	Self.ResponseComplete = MoveTemp(OnComplete);
	OutResponse.Response = MoveTemp(InResponse);

	// The Begin/End pair blocks completion until dispatch is complete.
	Self.BeginRequest();
	FIoResponseDispatcher::Dispatch(Self, Priority);
	Self.EndRequest();
}

FIoResponse::~FIoResponse()
{
	verifyf(Cancel(), TEXT("Requests must be complete before the response is destroyed but it has %u remaining."),
		RemainingRequests.load(std::memory_order_relaxed));
}

void FIoResponse::SetPriority(FDerivedDataIoPriority Priority)
{
#if WITH_EDITORONLY_DATA
	Owner.SetPriority(ConvertToDerivedDataPriority(Priority));
#endif

	const int32 IoDispatcherPriority = ConvertToIoDispatcherPriority(Priority);
	for (FIoRequestState& Request : Requests)
	{
		if (FIoCookedState* CookedState = Request.State.TryGet<FIoCookedState>())
		{
			CookedState->Request.UpdatePriority(IoDispatcherPriority);
		}
	}
}

bool FIoResponse::Cancel()
{
	if (Poll())
	{
		return true;
	}

#if WITH_EDITORONLY_DATA
	// Request cancellation is synchronous but is expected to be very fast.
	Owner.Cancel();
#endif

	for (FIoRequestState& Request : Requests)
	{
		if (FIoCookedState* CookedState = Request.State.TryGet<FIoCookedState>())
		{
			// Request cancellation only once because every call wakes the dispatcher.
			if (!CookedState->bCanceled.exchange(true, std::memory_order_relaxed))
			{
				CookedState->Request.Cancel();
			}
		}
	}

	return Poll();
}

bool FIoResponse::Poll() const
{
	return OverallStatus.load(std::memory_order_relaxed) != EDerivedDataIoStatus::Unknown;
}

EDerivedDataIoStatus FIoResponse::GetOverallStatus() const
{
	return OverallStatus.load(std::memory_order_relaxed);
}

void FIoResponse::EndRequest()
{
	if (RemainingRequests.fetch_sub(1, std::memory_order_acq_rel) == 1)
	{
		// Calculate the overall status for the response.
		static_assert(EDerivedDataIoStatus::Ok < EDerivedDataIoStatus::Error);
		static_assert(EDerivedDataIoStatus::Error < EDerivedDataIoStatus::Canceled);
		static_assert(EDerivedDataIoStatus::Canceled < EDerivedDataIoStatus::Unknown);
		EDerivedDataIoStatus Status = EDerivedDataIoStatus::Ok;
		for (FIoRequestState& Request : Requests)
		{
			Status = FMath::Max(Status, Request.Status.load(std::memory_order_relaxed));
		}
		OverallStatus.store(Status, std::memory_order_relaxed);

		// Invoke the completion callback, but move it to the stack first because it may delete the response.
		if (FDerivedDataIoComplete OnComplete = MoveTemp(ResponseComplete))
		{
			Invoke(OnComplete);
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void FIoResponseDispatcher::Dispatch(FIoResponse& Response, FDerivedDataIoPriority Priority)
{
#if WITH_EDITORONLY_DATA
	FRequestBarrier Barrier(Response.Owner);
#endif

	FIoResponseDispatcher Dispatcher;
	Dispatcher.Priority = Priority;

	int32 RequestIndex = -1;
	for (FIoRequestState& Request : Response.Requests)
	{
		++RequestIndex;
		if (FIoCookedState* CookedState = Request.State.TryGet<FIoCookedState>())
		{
			Dispatcher.DispatchCooked(Response, Request, *CookedState);
		}
	#if WITH_EDITORONLY_DATA
		else if (FIoEditorState* EditorState = Request.State.TryGet<FIoEditorState>())
		{
			Dispatcher.DispatchEditor(Response, Request, *EditorState, RequestIndex);
		}
	#endif
		else
		{
			Request.SetStatus(EDerivedDataIoStatus::Error);
		}
	}

	Dispatcher.Batch.Issue();

#if WITH_EDITORONLY_DATA
	ICache& Cache = Response.Cache ? *Response.Cache : GetCache();

	if (!Dispatcher.CacheRecordRequests.IsEmpty())
	{
		Cache.Get(Dispatcher.CacheRecordRequests, Response.Owner,
			[Response = &Response](FCacheGetResponse&& CacheResponse)
			{
				OnCacheRecordRequestComplete(*Response, MoveTemp(CacheResponse));
			});
	}

	if (!Dispatcher.CacheValueRequests.IsEmpty())
	{
		Cache.GetValue(Dispatcher.CacheValueRequests, Response.Owner,
			[Response = &Response](FCacheGetValueResponse&& CacheResponse)
			{
				OnCacheValueRequestComplete(*Response, MoveTemp(CacheResponse));
			});
	}

	if (!Dispatcher.CacheChunkRequests.IsEmpty())
	{
		Cache.GetChunks(Dispatcher.CacheChunkRequests, Response.Owner,
			[Response = &Response](FCacheGetChunkResponse&& CacheResponse)
			{
				OnCacheChunkRequestComplete(*Response, MoveTemp(CacheResponse));
			});
	}
#endif
}

void FIoResponseDispatcher::DispatchCooked(FIoResponse& Response, FIoRequestState& Request, FIoCookedState& State)
{
	const FIoChunkId& ChunkId = State.ChunkId;

	if (IsEditorDataChunkId(ChunkId))
	{
		Request.SetStatus(EDerivedDataIoStatus::Error);
		return;
	}

	if (Request.Type == EIoRequestType::Read)
	{
		Response.BeginRequest();
		State.Request = Batch.ReadWithCallback(
			ChunkId,
			MakeIoReadOptions(Request.Options),
			ConvertToIoDispatcherPriority(Priority),
			[Response = &Response, &Request](TIoStatusOr<FIoBuffer> Buffer)
			{
				OnIoRequestComplete(*Response, Request, MoveTemp(Buffer));
			});
	}
	else
	{
		TIoStatusOr<uint64> Size = FIoDispatcher::Get().GetSizeForChunk(ChunkId);
		if (Size.IsOk())
		{
			const uint64 TotalSize = Size.ValueOrDie();
			const uint64 RequestOffset = Request.Options.GetOffset();
			const uint64 AvailableSize = RequestOffset <= TotalSize ? TotalSize - RequestOffset : 0;
			Request.Size = FMath::Min(Request.Options.GetSize(), AvailableSize);
			Request.SetStatus(EDerivedDataIoStatus::Ok);
		}
		else
		{
			Request.SetStatus(EDerivedDataIoStatus::Error);
		}
	}
}

FIoReadOptions FIoResponseDispatcher::MakeIoReadOptions(const FDerivedDataIoOptions& Options)
{
	FIoReadOptions ReadOptions;
	ReadOptions.SetTargetVa(Options.GetTarget());
	ReadOptions.SetRange(Options.GetOffset(), Options.GetSize());
	return ReadOptions;
}

void FIoResponseDispatcher::OnIoRequestComplete(
	FIoResponse& Response,
	FIoRequestState& Request,
	TIoStatusOr<FIoBuffer> StatusOrBuffer)
{
	FIoCookedState& State = Request.State.Get<FIoCookedState>();

	if (StatusOrBuffer.IsOk())
	{
		FIoBuffer Data = StatusOrBuffer.ConsumeValueOrDie();
		const uint64 DataSize = Data.GetSize();

		// Return a view of the target when one was provided, otherwise take ownership of the buffer.
		if (Request.Options.GetTarget())
		{
			Request.Data = FSharedBuffer::MakeView(Request.Options.GetTarget(), DataSize);
		}
		else
		{
			Request.Data = FSharedBuffer::TakeOwnership(Data.Release().ConsumeValueOrDie(), DataSize, FMemory::Free);
		}

		Request.Size = DataSize;

		Request.SetStatus(EDerivedDataIoStatus::Ok);
	}
	else
	{
		const bool bCanceled = StatusOrBuffer.Status().GetErrorCode() == EIoErrorCode::Cancelled;
		Request.SetStatus(bCanceled ? EDerivedDataIoStatus::Canceled : EDerivedDataIoStatus::Error);
	}

	State.Request.Release();
	Response.EndRequest();
}

#if WITH_EDITORONLY_DATA

void FIoResponseDispatcher::DispatchEditor(
	FIoResponse& Response,
	FIoRequestState& Request,
	FIoEditorState& Editor,
	int32 RequestIndex)
{
	struct FVisitor
	{
		void operator()(const FCompositeBufferWithHash& BufferWithHash) const
		{
			const uint64 TotalSize = BufferWithHash.Buffer.GetSize();
			Editor->Hash = BufferWithHash.Hash;

			const uint64 RequestOffset = Request->Options.GetOffset();
			const uint64 AvailableSize = RequestOffset <= TotalSize ? TotalSize - RequestOffset : 0;
			const uint64 RequestSize = FMath::Min(Request->Options.GetSize(), AvailableSize);
			Request->Size = RequestSize;

			if (Request->Type == EIoRequestType::Read)
			{
				auto Execute = [Response = Response, Request = Request, &BufferWithHash, RequestSize]
				{
					if (void* Target = Request->Options.GetTarget())
					{
						const FMutableMemoryView TargetView(Target, RequestSize);
						BufferWithHash.Buffer.CopyTo(TargetView, Request->Options.GetOffset());
						Request->Data = FSharedBuffer::MakeView(TargetView);
					}
					else
					{
						Request->Data = BufferWithHash.Buffer.Mid(Request->Options.GetOffset(), RequestSize).ToShared();
					}
					Request->SetStatus(EDerivedDataIoStatus::Ok);
					Response->EndRequest();
				};

				// Execute small copy tasks inline to avoid task overhead.
				Response->BeginRequest();
				if (RequestSize <= 64 * 1024)
				{
					Execute();
				}
				else
				{
					FRequestBarrier Barrier(Response->Owner);
					Response->Owner.LaunchTask(TEXT("DerivedDataCopy"), MoveTemp(Execute));
				}
			}
			else if (Request->Type == EIoRequestType::Compress)
			{
				Response->BeginRequest();
				FRequestBarrier Barrier(Response->Owner);
				Response->Owner.LaunchTask(TEXT("DerivedDataCompress"), [Response = Response, Request = Request, &BufferWithHash]
				{
					Request->State.Get<FIoEditorState>().CompressedData = FValue::Compress(BufferWithHash.Buffer).GetData();
					Request->SetStatus(EDerivedDataIoStatus::Ok);
					Response->EndRequest();
				});
			}
			else
			{
				Request->SetStatus(EDerivedDataIoStatus::Ok);
			}
		}

		void operator()(const FCompressedBuffer& Buffer) const
		{
			const uint64 TotalSize = Buffer.GetRawSize();
			Editor->Hash = Buffer.GetRawHash();

			const uint64 RequestOffset = Request->Options.GetOffset();
			const uint64 AvailableSize = RequestOffset <= TotalSize ? TotalSize - RequestOffset : 0;
			const uint64 RequestSize = FMath::Min(Request->Options.GetSize(), AvailableSize);
			Request->Size = RequestSize;

			if (Request->Type == EIoRequestType::Read)
			{
				auto Execute = [Response = Response, Request = Request, &Buffer, RequestSize]
				{
					FCompressedBufferReader Reader(Buffer);
					if (void* Target = Request->Options.GetTarget())
					{
						const FMutableMemoryView TargetView(Target, RequestSize);
						if (Reader.TryDecompressTo(TargetView, Request->Options.GetOffset()))
						{
							Request->Data = FSharedBuffer::MakeView(TargetView);
						}
					}
					else
					{
						Request->Data = Reader.Decompress(Request->Options.GetOffset(), RequestSize);
					}
					Request->SetStatus(Request->Data ? EDerivedDataIoStatus::Ok : EDerivedDataIoStatus::Error);
					Response->EndRequest();
				};

				// Execute small decompression tasks inline to avoid task overhead.
				Response->BeginRequest();
				if (RequestSize <= 16 * 1024)
				{
					Execute();
				}
				else
				{
					FRequestBarrier Barrier(Response->Owner);
					Response->Owner.LaunchTask(TEXT("DerivedDataDecompress"), MoveTemp(Execute));
				}
			}
			else if (Request->Type == EIoRequestType::Compress)
			{
				Request->State.Get<FIoEditorState>().CompressedData = Buffer;
				Request->SetStatus(EDerivedDataIoStatus::Ok);
			}
			else
			{
				Request->SetStatus(EDerivedDataIoStatus::Ok);
			}
		}

		void operator()(const FCacheKeyWithId& CacheKeyWithId) const
		{
			Editor->CacheKey = CacheKeyWithId.Key;
			Editor->CacheValueId = CacheKeyWithId.Id;

			if (Request->Type == EIoRequestType::Compress)
			{
				if (CacheKeyWithId.Id.IsValid())
				{
					// Requesting multiple values from the same record can be optimized by making
					// one request for the record with a policy that requests each of the values,
					// rather than one record request for each value.

					FCacheRecordPolicyBuilder Policy(ECachePolicy::None | ECachePolicy::SkipMeta);
					Policy.AddValuePolicy(CacheKeyWithId.Id, ECachePolicy::Default);

					FCacheGetRequest& CacheRequest = Dispatcher->CacheRecordRequests.AddDefaulted_GetRef();
					CacheRequest.Name = Editor->EditorData->GetName();
					CacheRequest.Key = CacheKeyWithId.Key;
					CacheRequest.Policy = Policy.Build();
					CacheRequest.UserData = uint64(RequestIndex);
				}
				else
				{
					FCacheGetValueRequest& CacheRequest = Dispatcher->CacheValueRequests.AddDefaulted_GetRef();
					CacheRequest.Name = Editor->EditorData->GetName();
					CacheRequest.Key = CacheKeyWithId.Key;
					CacheRequest.UserData = uint64(RequestIndex);
				}
			}
			else
			{
				FCacheGetChunkRequest& CacheRequest = Dispatcher->CacheChunkRequests.AddDefaulted_GetRef();
				CacheRequest.Name = Editor->EditorData->GetName();
				CacheRequest.Key = CacheKeyWithId.Key;
				CacheRequest.Id = CacheKeyWithId.Id;
				CacheRequest.RawOffset = Request->Options.GetOffset();
				CacheRequest.RawSize = Request->Options.GetSize();
				CacheRequest.Policy =
					Request->Type == EIoRequestType::Read  ? (ECachePolicy::Default) :
					Request->Type == EIoRequestType::Cache ? (ECachePolicy::Default | ECachePolicy::SkipData) :
															 (ECachePolicy::Query   | ECachePolicy::SkipData);
				CacheRequest.UserData = uint64(RequestIndex);
			}

			Response->BeginRequest();
		}

		FIoResponseDispatcher* Dispatcher;
		FIoResponse* Response;
		FIoRequestState* Request;
		FIoEditorState* Editor;
		int32 RequestIndex;
	};

	FVisitor Visitor{this, &Response, &Request, &Editor, RequestIndex};
	Editor.EditorData->Visit(Visitor);
}

void FIoResponseDispatcher::OnCacheRecordRequestComplete(FIoResponse& Response, FCacheGetResponse&& CacheResponse)
{
	FIoRequestState& Request = Response.Requests[int32(CacheResponse.UserData)];
	FIoEditorState& Editor = Request.State.Get<FIoEditorState>();
	const FValue& Value = CacheResponse.Record.GetValue(Editor.CacheValueId);
	Editor.CompressedData = Value.GetData();
	Editor.Hash = Value.GetRawHash();
	Request.Size = Value.GetRawSize();
	Request.SetStatus(ConvertToIoStatus(CacheResponse.Status));
	Response.EndRequest();
}

void FIoResponseDispatcher::OnCacheValueRequestComplete(FIoResponse& Response, FCacheGetValueResponse&& CacheResponse)
{
	FIoRequestState& Request = Response.Requests[int32(CacheResponse.UserData)];
	FIoEditorState& Editor = Request.State.Get<FIoEditorState>();
	Editor.CompressedData = CacheResponse.Value.GetData();
	Editor.Hash = CacheResponse.Value.GetRawHash();
	Request.Size = CacheResponse.Value.GetRawSize();
	Request.SetStatus(ConvertToIoStatus(CacheResponse.Status));
	Response.EndRequest();
}

void FIoResponseDispatcher::OnCacheChunkRequestComplete(FIoResponse& Response, FCacheGetChunkResponse&& CacheResponse)
{
	FIoRequestState& Request = Response.Requests[int32(CacheResponse.UserData)];
	FIoEditorState& Editor = Request.State.Get<FIoEditorState>();
	Editor.Hash = CacheResponse.RawHash;
	Request.Size = CacheResponse.RawSize;
	Request.Data = MoveTemp(CacheResponse.RawData);
	Request.SetStatus(ConvertToIoStatus(CacheResponse.Status));
	Response.EndRequest();
}

#endif // WITH_EDITORONLY_DATA

} // UE::DerivedData::Private

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

namespace UE
{

void FDerivedDataIoResponse::SetPriority(FDerivedDataIoPriority Priority)
{
	if (Response)
	{
		Response->SetPriority(Priority);
	}
}

bool FDerivedDataIoResponse::Cancel()
{
	return Response ? Response->Cancel() : true;
}

bool FDerivedDataIoResponse::Poll() const
{
	return Response ? Response->Poll() : true;
}

EDerivedDataIoStatus FDerivedDataIoResponse::GetOverallStatus() const
{
	return Response ? Response->GetOverallStatus() : EDerivedDataIoStatus::Ok;
}

EDerivedDataIoStatus FDerivedDataIoResponse::GetStatus(FDerivedDataIoRequest Handle) const
{
	using namespace DerivedData::Private;
	if (FIoRequestState* Request = FIoResponse::TryGetRequest(Response, Handle))
	{
		return Request->Status.load(std::memory_order_relaxed);
	}
	return EDerivedDataIoStatus::Error;
}

FSharedBuffer FDerivedDataIoResponse::GetData(FDerivedDataIoRequest Handle) const
{
	using namespace DerivedData::Private;
	if (FIoRequestState* Request = FIoResponse::TryGetRequest(Response, Handle))
	{
		if (Request->Status.load(std::memory_order_acquire) == EDerivedDataIoStatus::Ok)
		{
			return Request->Data;
		}
	}
	return FSharedBuffer();
}

uint64 FDerivedDataIoResponse::GetSize(FDerivedDataIoRequest Handle) const
{
	using namespace DerivedData::Private;
	if (FIoRequestState* Request = FIoResponse::TryGetRequest(Response, Handle))
	{
		if (Request->Status.load(std::memory_order_acquire) == EDerivedDataIoStatus::Ok)
		{
			return Request->Size;
		}
	}
	return 0;
}

#if WITH_EDITORONLY_DATA
const FIoHash* FDerivedDataIoResponse::GetHash(FDerivedDataIoRequest Handle) const
{
	using namespace DerivedData::Private;
	if (FIoRequestState* Request = FIoResponse::TryGetRequest(Response, Handle))
	{
		if (Request->Status.load(std::memory_order_acquire) == EDerivedDataIoStatus::Ok)
		{
			if (FIoEditorState* EditorState = Request->State.TryGet<FIoEditorState>())
			{
				return &EditorState->Hash;
			}
		}
	}
	return nullptr;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITORONLY_DATA
const DerivedData::FCacheKey* FDerivedDataIoResponse::GetCacheKey(FDerivedDataIoRequest Handle) const
{
	using namespace DerivedData;
	using namespace DerivedData::Private;
	if (FIoRequestState* Request = FIoResponse::TryGetRequest(Response, Handle))
	{
		if (Request->Status.load(std::memory_order_acquire) == EDerivedDataIoStatus::Ok)
		{
			if (FIoEditorState* EditorState = Request->State.TryGet<FIoEditorState>())
			{
				if (EditorState->CacheKey != FCacheKey::Empty)
				{
					return &EditorState->CacheKey;
				}
			}
		}
	}
	return nullptr;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITORONLY_DATA
const DerivedData::FValueId* FDerivedDataIoResponse::GetCacheValueId(FDerivedDataIoRequest Handle) const
{
	using namespace DerivedData;
	using namespace DerivedData::Private;
	if (FIoRequestState* Request = FIoResponse::TryGetRequest(Response, Handle))
	{
		if (Request->Status.load(std::memory_order_acquire) == EDerivedDataIoStatus::Ok)
		{
			if (FIoEditorState* EditorState = Request->State.TryGet<FIoEditorState>())
			{
				if (EditorState->CacheValueId != FValueId::Null)
				{
					return &EditorState->CacheValueId;
				}
			}
		}
	}
	return nullptr;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITORONLY_DATA
const FCompressedBuffer* FDerivedDataIoResponse::GetCompressedData(FDerivedDataIoRequest Handle) const
{
	using namespace DerivedData::Private;
	if (FIoRequestState* Request = FIoResponse::TryGetRequest(Response, Handle))
	{
		if (Request->Status.load(std::memory_order_acquire) == EDerivedDataIoStatus::Ok)
		{
			if (FIoEditorState* EditorState = Request->State.TryGet<FIoEditorState>())
			{
				if (EditorState->CompressedData)
				{
					return &EditorState->CompressedData;
				}
			}
		}
	}
	return nullptr;
}
#endif // WITH_EDITORONLY_DATA

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

FDerivedDataIoRequest FDerivedDataIoBatch::Read(const FDerivedData& Data, const FDerivedDataIoOptions& Options)
{
	using namespace DerivedData::Private;
	return FIoResponse::Queue(Response, Data, Options, EIoRequestType::Read);
}

FDerivedDataIoRequest FDerivedDataIoBatch::Cache(const FDerivedData& Data, const FDerivedDataIoOptions& Options)
{
	using namespace DerivedData::Private;
	checkf(!Options.GetTarget(), TEXT("Target is not supported by Cache. %s"), *WriteToString<256>(Data));
	return FIoResponse::Queue(Response, Data, Options, EIoRequestType::Cache);
}

FDerivedDataIoRequest FDerivedDataIoBatch::Exists(const FDerivedData& Data, const FDerivedDataIoOptions& Options)
{
	using namespace DerivedData::Private;
	checkf(!Options.GetTarget(), TEXT("Target is not supported by Exists. %s"), *WriteToString<256>(Data));
	return FIoResponse::Queue(Response, Data, Options, EIoRequestType::Exists);
}

#if WITH_EDITORONLY_DATA
FDerivedDataIoRequest FDerivedDataIoBatch::Compress(const FDerivedData& Data)
{
	using namespace DerivedData::Private;
	return FIoResponse::Queue(Response, Data, {}, EIoRequestType::Compress);
}

void FDerivedDataIoBatch::SetCache(UE::DerivedData::ICache& Cache)
{
	using namespace DerivedData::Private;
	FIoResponse::SetCache(Response, Cache);
}
#endif // WITH_EDITORONLY_DATA

void FDerivedDataIoBatch::Dispatch(FDerivedDataIoResponse& OutResponse)
{
	Dispatch(OutResponse, {}, {});
}

void FDerivedDataIoBatch::Dispatch(FDerivedDataIoResponse& OutResponse, FDerivedDataIoPriority Priority)
{
	Dispatch(OutResponse, Priority, {});
}

void FDerivedDataIoBatch::Dispatch(FDerivedDataIoResponse& OutResponse, FDerivedDataIoComplete&& OnComplete)
{
	Dispatch(OutResponse, {}, MoveTemp(OnComplete));
}

void FDerivedDataIoBatch::Dispatch(
	FDerivedDataIoResponse& OutResponse,
	FDerivedDataIoPriority Priority,
	FDerivedDataIoComplete&& OnComplete)
{
	using namespace DerivedData::Private;
	FIoResponse::Dispatch(Response, OutResponse, Priority, MoveTemp(OnComplete));
}

} // UE
