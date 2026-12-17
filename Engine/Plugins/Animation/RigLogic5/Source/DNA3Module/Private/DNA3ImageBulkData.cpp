// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3ImageBulkData.h"

#include "DNA3AssetCustomVersion.h"
#include "DNA3Image.h"
#include "DNA3ImageExtension.h"
#include "DNA3LoadArchive.h"
#include "DNA3Module.h"

#include "Algo/BinarySearch.h"
#include "Async/AsyncFileHandle.h"
#include "HAL/PlatformProperties.h"
#include "IO/IoBuffer.h"
#include "Serialization/Archive.h"
#include "Templates/UniquePtr.h"
#include "UObject/Object.h"

#include <dna3/DNA.h>
#include <dna3/Filters.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/Descriptor.h>
#include <dna3algo/Objects.h>
#include <n2io/Filter.h>
#include <n2io/Manifest.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>
#include <n2io/Unit.h>

namespace UE::DNA3Module::Private
{
	// More ranges than a stored layout gives: one a unit at most.
	static constexpr int32 MaxStoredRanges = 1 << 20;

	// The length of the file holding Payload, as the payload's own read handle gives it; INDEX_NONE where it gives none
	// or Payload is read from no file. Waits for the size request where the load waits for its archive's reads.
	static int64 FileLengthOf(const FByteBulkData& Payload)
	{
		if (Payload.IsBulkDataLoaded() || Payload.GetBulkDataSize() <= 0 || !Payload.CanLoadFromDisk())
		{
			return INDEX_NONE;
		}
		// Declared ahead of its request, which it outlives.
		const TUniquePtr<IAsyncReadFileHandle> Handle(Payload.OpenAsyncReadHandle());
		const TUniquePtr<IAsyncReadRequest> Request(Handle.IsValid() ? Handle->SizeRequest() : nullptr);
		if (!Request.IsValid())
		{
			return INDEX_NONE;
		}
		Request->WaitCompletion();
		return Request->GetSizeResults();
	}

	// Stored outside the package's exports, so a reader of a range reads that range alone.
	static FByteBulkData* MakePayload(TConstArrayView<uint8> Held)
	{
		FByteBulkData* Payload = new FByteBulkData();
		Payload->SetBulkDataFlags(BULKDATA_Force_NOT_InlinePayload);
		Payload->Lock(LOCK_READ_WRITE);
		void* Destination = Payload->Realloc(Held.Num());
		FMemory::Memcpy(Destination, Held.GetData(), Held.Num());
		Payload->Unlock();
		return Payload;
	}

	// The coarsest LOD below NumLODs of the ranges a unit is active at, as the fragment's stated sets give them: the
	// payload that holds the unit. The last LOD where it is active at none below NumLODs, or its sets cannot be read.
	class FCoarsestLOD final : public dna3algo::LODRangeEnumerator
	{
	public:
		explicit FCoarsestLOD(uint32 InNumLODs)
			: LOD(InNumLODs - 1u)
			, NumLODs(InNumLODs)
		{
		}

		bool visit(const dna3::LODRange& Range) override
		{
			if (Range.first < NumLODs && Range.first <= Range.last)
			{
				Active = FMath::Max(Active, FMath::Min(Range.last, NumLODs - 1u));
				LOD = Active;
			}
			return true;
		}

		uint32 LOD;

	private:
		const uint32 NumLODs;
		uint32 Active = 0u;
	};

	// Whether a layout keeping Kept leaves the units of Type out by type: below Everything every type no game's rig reads.
	// Asked of a unit that is not inline.
	static bool IsLeftOutOf(const UE::DNA3Module::FRigUnitTypes& RigTypes, EDNA3CookedContent Kept, n2io::UnitType Type)
	{
		return Kept != EDNA3CookedContent::Everything && !RigTypes.Holds(Type);
	}

	// A fragment's units a filter keeps, in UnitKey order.
	struct FKeptUnits
	{
		n2io::AssetId AssetId;
		n2io::FragmentId FragmentId;
		TArray<n2io::UnitKey> Keys;
	};

	class FUnitKeys final : public n2io::Enumerator
	{
	public:
		explicit FUnitKeys(TArray<n2io::UnitKey>& InKeys)
			: Keys(InKeys)
		{
		}

		virtual bool visit(n2io::Unit Unit) override
		{
			Keys.Add(n2io::UnitKey{Unit.type(), Unit.version(), Unit.id()});
			return true;
		}

	private:
		TArray<n2io::UnitKey>& Keys;
	};

	// A range as a save writes it: its two offsets and its payload.
	static constexpr int64 StoredRangeSize = static_cast<int64>(2 * sizeof(uint64) + sizeof(int32));
}

UE::DNA3Module::FRigUnitTypes::FRigUnitTypes(const IDNA3ImageExtension* InExtension)
	: DNA3Types(dna3::filters::presets::dna())
	, RuntimeTypes(dna3::filters::presets::runtime())
	, Extension(InExtension)
{
}

bool UE::DNA3Module::FRigUnitTypes::Holds(n2io::UnitType Type) const
{
	return RuntimeTypes.holdsType(Type) || Type == MeshChannelsUnitType || (!DNA3Types.holdsType(Type) && Extension != nullptr && Extension->HoldsUnitType(Type));
}

const TCHAR* FDNA3ImageBulkData::WhatFixesIt()
{
	return FPlatformProperties::RequiresCookedData() ? TEXT("; cook it again") : TEXT("; import or convert the asset again");
}

FString FDNA3ImageBulkData::LoadErrorOf(const TCHAR* Fault)
{
	return FString::Printf(TEXT("the stored image's layout is refused: %s%s"), Fault, WhatFixesIt());
}

FDNA3ImageBulkData::FDNA3ImageBulkData()
{
}

TSharedPtr<FDNA3ImageBulkData> FDNA3ImageBulkData::Create(const FDNA3Image& Image, EDNA3CookedContent Kept, const n2io::ImageFilter* CompiledRigUnits)
{
	using namespace UE::DNA3Module::Private;

	const TConstArrayView<uint8> Bytes = Image.GetBytes();
	if (Image.IsStreamed() || Bytes.Num() == 0 || (Kept == EDNA3CookedContent::Compiled && CompiledRigUnits == nullptr))
	{
		return nullptr;
	}

	// The most LODs a fragment declares, one at least.
	uint32 NumLODs = 1;
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked = Image.TryLock();
	for (const dna3::Fragment* Fragment : Locked->GetDNA().fragments())
	{
		NumLODs = FMath::Max(NumLODs, static_cast<uint32>(Fragment->descriptor().numLODs()));
	}
	NumLODs = FMath::Min(NumLODs, dna3::kMaxNumLODs);

	const n2io::ImageFilter& Inline = FDNA3Module::Get().GetInlineUnits();
	const UE::DNA3Module::FRigUnitTypes RigTypes(FDNA3Module::Get().GetImageExtension());

	// Under Compiled, each fragment walked once; a refused walk makes no layout.
	TArray<FKeptUnits> KeptUnits;
	if (Kept == EDNA3CookedContent::Compiled)
	{
		for (const dna3::Fragment* Each : Locked->GetDNA().fragments())
		{
			FKeptUnits& Units = KeptUnits.AddDefaulted_GetRef();
			Units.AssetId = Each->assetId();
			Units.FragmentId = Each->fragmentId();
			FUnitKeys Sink(Units.Keys);
			if (!Each->enumerate(&Sink, CompiledRigUnits))
			{
				return nullptr;
			}
			Units.Keys.Sort();
		}
	}

	const TSharedRef<FDNA3ImageBulkData> BulkData = MakeShared<FDNA3ImageBulkData>();
	BulkData->Ranges.Add(FDNA3StoredRange{0, 0, INDEX_NONE});
	TArray<TArray<uint8>> Held;
	Held.SetNum(static_cast<int32>(NumLODs));

	// A whole image's bytes passed the library's load gates at its load (FDNA3Image::Load): every entry names a unit
	// inside them, aligned, not empty, in the index's order and disjoint, so the entries are read through the library's
	// accessors and no bound is checked here.
	const char* Base = reinterpret_cast<const char*>(Bytes.GetData());
	const uint64 ImageEnd = static_cast<uint64>(Bytes.Num());
	// A unit takes the bytes between it and the unit ahead of it into its range; the bytes ahead of the
	// first unit, the manifest, are the inline data's.
	uint64 Cursor = 0;
	int32 Last = INDEX_NONE;
	// The fragment of the entry and, under Compiled, its kept units, each found again only where the entry's partition
	// changes.
	const dna3::Fragment* Fragment = nullptr;
	const FKeptUnits* FragmentKept = nullptr;
	for (const n2io::Index& Entry : *n2io::indexTableOf(Base))
	{
		int32 Payload = INDEX_NONE;
		// The inline units are asked bare: by unit type alone.
		if (!Inline.isUnitRangeNeeded(n2io::UnitRangeQuery(Entry.type, n2io::VersionType(), n2io::UnitId(), n2io::UnitId(), n2io::AssetId(), n2io::FragmentId()), nullptr))
		{
			if (Kept == EDNA3CookedContent::Compiled && (FragmentKept == nullptr || FragmentKept->AssetId != Entry.assetId || FragmentKept->FragmentId != Entry.fragmentId))
			{
				FragmentKept = KeptUnits.FindByPredicate([&Entry](const FKeptUnits& Each) { return Each.AssetId == Entry.assetId && Each.FragmentId == Entry.fragmentId; });
			}
			if (IsLeftOutOf(RigTypes, Kept, Entry.type)
				|| (Kept == EDNA3CookedContent::Compiled && (FragmentKept == nullptr || Algo::BinarySearch(FragmentKept->Keys, n2io::UnitKey{Entry.type, Entry.version, Entry.id}) == INDEX_NONE)))
			{
				Payload = FDNA3StoredRange::NoBytes;
			}
			else
			{
				if (Fragment == nullptr || Fragment->assetId() != Entry.assetId || Fragment->fragmentId() != Entry.fragmentId)
				{
					Fragment = Locked->GetDNA().find(Entry.assetId, Entry.fragmentId);
				}
				FCoarsestLOD Coarsest(NumLODs);
				if (Fragment != nullptr)
				{
					dna3algo::lodsOf(*Fragment, n2io::UnitKey{Entry.type, Entry.version, Entry.id}, &Coarsest);
				}
				Payload = static_cast<int32>(Coarsest.LOD);
			}
		}
		const uint64 Offset = static_cast<uint64>(Entry.offset(Base));
		const uint64 End = Offset + static_cast<uint64>(Entry.size);
		if (Cursor == 0)
		{
			BulkData->InlineData.Append(Bytes.GetData(), static_cast<int32>(Offset));
			Cursor = Offset;
		}
		if (Payload != Last)
		{
			if (BulkData->Ranges.Num() == MaxStoredRanges)
			{
				return nullptr;
			}
			const int32 NumHeld = Payload == INDEX_NONE ? BulkData->InlineData.Num() : Payload == FDNA3StoredRange::NoBytes ? 0 : Held[Payload].Num();
			BulkData->Ranges.Add(FDNA3StoredRange{Cursor, static_cast<uint64>(NumHeld), Payload});
			Last = Payload;
		}
		if (Payload != FDNA3StoredRange::NoBytes)
		{
			TArray<uint8>& PayloadBytes = Payload == INDEX_NONE ? BulkData->InlineData : Held[Payload];
			PayloadBytes.Append(Bytes.GetData() + Cursor, static_cast<int32>(End - Cursor));
		}
		Cursor = End;
	}
	if (Cursor < ImageEnd && Last != FDNA3StoredRange::NoBytes)
	{
		TArray<uint8>& PayloadBytes = Last == INDEX_NONE ? BulkData->InlineData : Held[Last];
		PayloadBytes.Append(Bytes.GetData() + Cursor, static_cast<int32>(ImageEnd - Cursor));
	}
	BulkData->ImageSize = static_cast<int64>(Bytes.Num());

	BulkData->Payloads.Empty();
	for (const TArray<uint8>& OfALOD : Held)
	{
		BulkData->Payloads.Add(MakePayload(OfALOD));
	}
	// What a load of the stored layout would refuse is not written.
	if (!BulkData->Validate().IsEmpty())
	{
		return nullptr;
	}
	return BulkData;
}

void FDNA3ImageBulkData::Serialize(FArchive& Ar, UObject* Owner, int32 Layout)
{
	using namespace UE::DNA3Module::Private;

	if (!Ar.IsLoading())
	{
		Ar << InlineData;
		int32 NumPayloads = Payloads.Num();
		Ar << NumPayloads;
		for (FByteBulkData& Payload : Payloads)
		{
			Payload.Serialize(Ar, Owner);
		}
		int32 NumRanges = Ranges.Num();
		Ar << NumRanges;
		for (FDNA3StoredRange& Range : Ranges)
		{
			Ar << Range.ImageOffset;
			Ar << Range.PayloadOffset;
			Ar << Range.Payload;
		}
		int64 NumImageBytes = ImageSize;
		Ar << NumImageBytes;
		return;
	}

	InlineData.Reset();
	Payloads.Empty();
	Ranges.Reset();
	FileLengths.Reset();
	LoadError.Reset();
	ImageSize = INDEX_NONE;
	const FLoadArchive Archive(Ar, Owner);
	const TCHAR* const EndsShort = TEXT("its archive does not give it whole");
	// Bytes of a layout this build does not know are not read as the one it does.
	if (Ar.IsLoadingFromCookedPackage() && Layout != FDNA3AssetCustomVersion::LatestVersion)
	{
		LoadError = FString::Printf(TEXT("the package is cooked in layout %d and this build reads cooked layout %d; cook it again"),
			Layout, static_cast<int32>(FDNA3AssetCustomVersion::LatestVersion));
	}
	else if (Layout < FDNA3AssetCustomVersion::InitialVersion || Layout > FDNA3AssetCustomVersion::LatestVersion)
	{
		LoadError = FString::Printf(TEXT("the asset is stored in layout %d and this build reads layout %d%s"),
			Layout, static_cast<int32>(FDNA3AssetCustomVersion::LatestVersion), WhatFixesIt());
	}
	else
	{
		int32 NumInlineData = 0;
		int32 NumPayloads = 0;
		int32 NumRanges = 0;
		const TCHAR* Fault = nullptr;
		if (!Archive.Read(NumInlineData))
		{
			Fault = EndsShort;
		}
		else if (!Archive.ReadBytes(NumInlineData, InlineData))
		{
			Fault = TEXT("it names inline data its archive does not hold");
		}
		else if (!Archive.Read(NumPayloads))
		{
			Fault = EndsShort;
		}
		else if (NumPayloads < 0 || NumPayloads > static_cast<int32>(dna3::kMaxNumLODs))
		{
			Fault = TEXT("it names more payloads than a stored layout gives");
		}
		else
		{
			// A payload's header is the engine's read, and the engine's to hold to the archive.
			for (int32 Payload = 0; Payload < NumPayloads && !Ar.IsError(); ++Payload)
			{
				Payloads.Add(new FByteBulkData());
				Payloads.Last().Serialize(Ar, Owner);
			}
			if (!Archive.Read(NumRanges))
			{
				Fault = EndsShort;
			}
			else if (NumRanges < 0 || NumRanges > MaxStoredRanges)
			{
				Fault = TEXT("it names more ranges than a stored layout gives");
			}
			else if (!Archive.Holds(NumRanges * StoredRangeSize))
			{
				Fault = EndsShort;
			}
		}
		if (Fault != nullptr)
		{
			LoadError = LoadErrorOf(Fault);
		}
		for (int32 Index = 0; LoadError.IsEmpty() && Index < NumRanges && !Ar.IsError(); ++Index)
		{
			FDNA3StoredRange Range;
			Ar << Range.ImageOffset;
			Ar << Range.PayloadOffset;
			Ar << Range.Payload;
			Ranges.Add(Range);
		}
		if (LoadError.IsEmpty() && !Ar.IsError())
		{
			if (Archive.Holds(static_cast<int64>(sizeof(ImageSize))))
			{
				Ar << ImageSize;
			}
			else
			{
				LoadError = LoadErrorOf(EndsShort);
			}
		}
	}
	if (LoadError.IsEmpty())
	{
		LoadError = Ar.IsError() ? LoadErrorOf(EndsShort) : Validate();
	}
	if (!LoadError.IsEmpty())
	{
		InlineData.Empty();
		Payloads.Empty();
		Ranges.Empty();
		ImageSize = 0;
		FirstInlineRangeSize = 0;
		Archive.SkipToTheEnd(false);
		return;
	}
	for (const FByteBulkData& Payload : Payloads)
	{
		FileLengths.Add(FileLengthOf(Payload));
	}
}

FString FDNA3ImageBulkData::Validate()
{
	using namespace UE::DNA3Module::Private;

	const int64 Size = ImageSize;
	ImageSize = 0;
	FirstInlineRangeSize = 0;
	if ((InlineData.Num() == 0) != (Payloads.Num() == 0) || (InlineData.Num() == 0 && Ranges.Num() != 0))
	{
		return LoadErrorOf(TEXT("it holds inline data without payloads, or payloads or ranges without inline data"));
	}
	int64 NumHeld = InlineData.Num();
	for (const FByteBulkData& Payload : Payloads)
	{
		const int64 Held = Payload.GetBulkDataSize();
		if (Held < 0 || Held > MAX_int32 - NumHeld)
		{
			return LoadErrorOf(TEXT("the image is longer than one this build loads"));
		}
		NumHeld += Held;
	}
	if (Size > MAX_int32)
	{
		return LoadErrorOf(TEXT("the image is longer than one this build loads"));
	}
	if (Size < NumHeld)
	{
		return LoadErrorOf(TEXT("its inline data and payloads hold more bytes than its image"));
	}
	const uint64 ImageEnd = static_cast<uint64>(Size);
	if (Ranges.Num() == 0 ? ImageEnd != 0 : Ranges[0].ImageOffset != 0)
	{
		return LoadErrorOf(TEXT("its ranges do not start at the image's first byte"));
	}
	// The bytes of the inline data and of each payload that the ranges so far took. The ranges take as many
	// bytes as the payloads hold and none past a payload's end: every byte of every payload, once.
	uint64 InlineTaken = 0;
	TArray<uint64, TInlineAllocator<8>> Taken;
	Taken.Init(0, Payloads.Num());
	for (int32 Index = 0; Index < Ranges.Num(); ++Index)
	{
		const FDNA3StoredRange& Range = Ranges[Index];
		const uint64 End = Index + 1 < Ranges.Num() ? Ranges[Index + 1].ImageOffset : ImageEnd;
		if (End <= Range.ImageOffset || End > ImageEnd)
		{
			return LoadErrorOf(TEXT("its ranges do not ascend to the image's last byte"));
		}
		if (Range.Payload == FDNA3StoredRange::NoBytes)
		{
			continue;
		}
		if (Range.Payload < INDEX_NONE || Range.Payload >= Payloads.Num())
		{
			return LoadErrorOf(TEXT("a range names a payload it does not hold"));
		}
		const bool bInline = Range.Payload == INDEX_NONE;
		const uint64 Held = bInline ? static_cast<uint64>(InlineData.Num()) : static_cast<uint64>(Payloads[Range.Payload].GetBulkDataSize());
		uint64& PayloadCursor = bInline ? InlineTaken : Taken[Range.Payload];
		if (Range.PayloadOffset != PayloadCursor)
		{
			return LoadErrorOf(TEXT("a range does not start where the range ahead of it in its payload ends"));
		}
		if (End - Range.ImageOffset > Held - PayloadCursor)
		{
			return LoadErrorOf(TEXT("a range runs past its payload's end"));
		}
		PayloadCursor += End - Range.ImageOffset;
	}
	// Every byte of the inline data and of every payload, once: where ranges hold no bytes the image's length is no sum
	// of what is held.
	bool bTakenWhole = InlineTaken == static_cast<uint64>(InlineData.Num());
	for (int32 Payload = 0; Payload < Payloads.Num(); ++Payload)
	{
		bTakenWhole = bTakenWhole && Taken[Payload] == static_cast<uint64>(Payloads[Payload].GetBulkDataSize());
	}
	if (!bTakenWhole)
	{
		return LoadErrorOf(TEXT("its ranges do not take every byte of its inline data and payloads"));
	}
	// The ranges stand: FindRange answers from here on.
	ImageSize = Size;
	if (InlineData.Num() > 0)
	{
		// The streaming load is handed range 0 and gates the manifest it starts with; a layout whose first bytes lie in a
		// payload hands it none.
		if (Ranges[0].Payload != INDEX_NONE)
		{
			return LoadErrorOf(TEXT("its inline data does not hold the image's first bytes"));
		}
		const uint64 FirstEnd = Ranges.Num() > 1 ? Ranges[1].ImageOffset : ImageEnd;
		FirstInlineRangeSize = static_cast<int32>(FirstEnd);
	}
	return FString();
}

template <typename FVisit>
void FDNA3ImageBulkData::ForEachEntry(FVisit&& Visit) const
{
	// The entries read through the library's accessors over range 0, which the streaming load was handed and gated: the
	// manifest whole in it, every unit inside the image, and FindRange answers any offset, none past the image. Range 0
	// starts the inline data at the image's first byte.
	const n2io::ImageFilter& Inline = FDNA3Module::Get().GetInlineUnits();
	const char* Base = reinterpret_cast<const char*>(InlineData.GetData());
	for (const n2io::Index& Entry : *n2io::indexTableOf(Base))
	{
		const bool bInline = Inline.isUnitRangeNeeded(n2io::UnitRangeQuery(Entry.type, n2io::VersionType(), n2io::UnitId(), n2io::UnitId(), n2io::AssetId(), n2io::FragmentId()), nullptr);
		Visit(Entry, bInline, FindRange(static_cast<uint64>(Entry.offset(Base))));
	}
}

FString FDNA3ImageBulkData::GateUnitExtents() const
{
	check(IsInGameThread());
	if (FirstInlineRangeSize == 0)
	{
		return FString();
	}
	// Bounded in the write direction, no sum formed.
	const n2io::UnitTypeFilter Required = dna3::filters::presets::required();
	bool bRequiredHeld = true;
	bool bEachHeld = true;
	ForEachEntry([this, &Required, &bRequiredHeld, &bEachHeld](const n2io::Index& Entry, bool bInline, const TOptional<FDNA3FoundRange>& Found)
	{
		const bool bWhole = Found.IsSet() && static_cast<uint64>(Entry.size) <= Found->Size;
		if (Required.holdsType(Entry.type))
		{
			bRequiredHeld = bRequiredHeld && bWhole && Found->Range == Ranges.GetData();
		}
		if (!bInline)
		{
			bEachHeld = bEachHeld && bWhole;
		}
	});
	if (!bRequiredHeld)
	{
		return TEXT("the stored image's first inline range does not hold its fragments' Required units whole");
	}
	if (!bEachHeld)
	{
		return TEXT("the stored image's layout does not hold each unit that is not inline whole in one range");
	}
	return FString();
}

bool FDNA3ImageBulkData::HoldsEveryRigUnit(const IDNA3ImageExtension* Extension) const
{
	check(IsInGameThread());
	if (FirstInlineRangeSize == 0)
	{
		return true;
	}
	bool bHoldsEvery = true;
	const UE::DNA3Module::FRigUnitTypes RigTypes(Extension);
	ForEachEntry([&RigTypes, &bHoldsEvery](const n2io::Index& Entry, bool bInline, const TOptional<FDNA3FoundRange>& Found)
	{
		bHoldsEvery = bHoldsEvery && !(!bInline && Found.IsSet() && Found->Range->Payload == FDNA3StoredRange::NoBytes && RigTypes.Holds(Entry.type));
	});
	return bHoldsEvery;
}

void FDNA3ImageBulkData::ReleaseInlineData()
{
	using namespace UE::DNA3Module::Private;

	check(IsInGameThread());
	// An image of no bytes, or one released: no first inline range left.
	if (FirstInlineRangeSize == 0)
	{
		return;
	}
	// The inline ranges holding a unit of a type that is not inline.
	TArray<bool, TInlineAllocator<8>> Stands;
	Stands.Init(false, Ranges.Num());
	ForEachEntry([this, &Stands](const n2io::Index&, bool bInline, const TOptional<FDNA3FoundRange>& Found)
	{
		if (!bInline && Found.IsSet() && Found->Range->Payload == INDEX_NONE)
		{
			Stands[static_cast<int32>(Found->Range - Ranges.GetData())] = true;
		}
	});
	// The inline ranges take the inline data in their order, so the last that stands ends what is kept.
	uint64 KeptEnd = 0;
	for (int32 Index = 0; Index < Ranges.Num(); ++Index)
	{
		FDNA3StoredRange& Range = Ranges[Index];
		if (Range.Payload != INDEX_NONE)
		{
			continue;
		}
		if (Stands[Index])
		{
			const uint64 End = Index + 1 < Ranges.Num() ? Ranges[Index + 1].ImageOffset : static_cast<uint64>(ImageSize);
			KeptEnd = Range.PayloadOffset + (End - Range.ImageOffset);
		}
		else
		{
			Range.Payload = FDNA3StoredRange::NoBytes;
			Range.PayloadOffset = 0;
		}
	}
	InlineData.SetNum(static_cast<int32>(KeptEnd), EAllowShrinking::No);
	InlineData.Shrink();
	FirstInlineRangeSize = 0;
}

const FString& FDNA3ImageBulkData::GetLoadError() const
{
	return LoadError;
}

int64 FDNA3ImageBulkData::GetImageSize() const
{
	return ImageSize;
}

bool FDNA3ImageBulkData::HoldsEveryByte() const
{
	return !Ranges.ContainsByPredicate([](const FDNA3StoredRange& Range) { return Range.Payload == FDNA3StoredRange::NoBytes; });
}

TConstArrayView<uint8> FDNA3ImageBulkData::GetFirstInlineRange() const
{
	return TConstArrayView<uint8>(InlineData).Left(FirstInlineRangeSize);
}

TConstArrayView<uint8> FDNA3ImageBulkData::GetInlineData() const
{
	return InlineData;
}

int32 FDNA3ImageBulkData::GetNumPayloads() const
{
	return Payloads.Num();
}

const FByteBulkData& FDNA3ImageBulkData::GetPayload(int32 Payload) const
{
	return Payloads[Payload];
}

TConstArrayView<FDNA3StoredRange> FDNA3ImageBulkData::GetRanges() const
{
	return Ranges;
}

TOptional<FDNA3FoundRange> FDNA3ImageBulkData::FindRange(uint64 ImageOffset) const
{
	if (ImageOffset >= static_cast<uint64>(ImageSize))
	{
		return {};
	}
	// The last range starting at or before the offset: the first starts at the image's first byte.
	const int32 Next = Algo::UpperBoundBy(Ranges, ImageOffset, [](const FDNA3StoredRange& Range) { return Range.ImageOffset; });
	const uint64 End = Next < Ranges.Num() ? Ranges[Next].ImageOffset : static_cast<uint64>(ImageSize);
	return FDNA3FoundRange{&Ranges[Next - 1], End - ImageOffset};
}

bool FDNA3ImageBulkData::IsHeldToItsFile(int32 Payload) const
{
	const FByteBulkData& Stored = Payloads[Payload];
	const int64 Offset = Stored.GetBulkDataOffsetInFile();
	const int64 Size = Stored.GetBulkDataSize();
	// A layout Create made holds no lengths: its payloads are in memory.
	const int64 Length = FileLengths.IsValidIndex(Payload) ? FileLengths[Payload] : INDEX_NONE;
	// Bounded in the write direction, no sum formed: a hostile header names any offset. A payload of no bytes reads none.
	return Stored.IsBulkDataLoaded() || Size <= 0 || (Length >= 0 && Offset >= 0 && Size <= Length - Offset);
}

TOptional<TArray<uint8>> FDNA3ImageBulkData::ReadWhole() const
{
	// The lengths summed, and each payload held to its file, ahead of the allocation for the image.
	int64 NumHeld = InlineData.Num();
	bool bHeldToTheFile = true;
	for (int32 Payload = 0; Payload < Payloads.Num(); ++Payload)
	{
		NumHeld += Payloads[Payload].GetBulkDataSize();
		bHeldToTheFile = bHeldToTheFile && IsHeldToItsFile(Payload);
	}
	if (NumHeld != ImageSize || !bHeldToTheFile || !HoldsEveryByte())
	{
		return {};
	}
	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(static_cast<int32>(ImageSize));
	const auto EndOf = [this](int32 Index)
	{
		return Index + 1 < Ranges.Num() ? Ranges[Index + 1].ImageOffset : static_cast<uint64>(ImageSize);
	};
	// A payload in memory is copied; one in its package is read by range straight into the image and never
	// loaded, so nothing of it stays resident behind the join.
	const auto IsRead = [this](const FDNA3StoredRange& Range)
	{
		return Range.Payload != INDEX_NONE && !Payloads[Range.Payload].IsBulkDataLoaded();
	};
	int32 NumReads = 0;
	for (int32 Index = 0; Index < Ranges.Num(); ++Index)
	{
		const FDNA3StoredRange& Range = Ranges[Index];
		const uint64 Size = EndOf(Index) - Range.ImageOffset;
		uint8* Into = Bytes.GetData() + Range.ImageOffset;
		if (IsRead(Range))
		{
			++NumReads;
		}
		else if (Range.Payload == INDEX_NONE)
		{
			FMemory::Memcpy(Into, InlineData.GetData() + Range.PayloadOffset, Size);
		}
		else
		{
			const FByteBulkData& Payload = Payloads[Range.Payload];
			FMemory::Memcpy(Into, static_cast<const uint8*>(Payload.LockReadOnly()) + Range.PayloadOffset, Size);
			Payload.Unlock();
		}
	}
	if (NumReads > 0)
	{
		FBulkDataBatchRequest::FBatchBuilder Builder = FBulkDataBatchRequest::NewBatch(NumReads);
		for (int32 Index = 0; Index < Ranges.Num(); ++Index)
		{
			const FDNA3StoredRange& Range = Ranges[Index];
			if (IsRead(Range))
			{
				FIoBuffer Destination(FIoBuffer::Wrap, Bytes.GetData() + Range.ImageOffset, EndOf(Index) - Range.ImageOffset);
				Builder.Read(Payloads[Range.Payload], Range.PayloadOffset, EndOf(Index) - Range.ImageOffset, FBulkDataRequest::DefaultPriority, Destination);
			}
		}
		FBulkDataBatchRequest Request;
		Builder.Issue(Request);
		Request.Wait();
		if (!Request.IsOk())
		{
			return {};
		}
	}
	return Bytes;
}
