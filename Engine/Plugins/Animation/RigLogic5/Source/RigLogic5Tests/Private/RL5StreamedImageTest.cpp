// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "DNA3Asset.h"
#include "DNA3BulkByteSource.h"
#include "DNA3Image.h"
#include "DNA3ImageBulkData.h"
#include "RL5AuthoredRig.h"
#include "RL5StoredAsset.h"
#include "RL5StreamedImage.h"

#include "CoreMinimal.h"
#include "Async/Async.h"
#include "Containers/ArrayView.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"

#include <dna3/Filters.h>
#include <dna3/Types.h>
#include <n2io/Image.h>
#include <n2io/Streaming.h>
#include <n2io/Utils.h>

namespace UE::RL5Module::StreamedImageTests
{
	using namespace UE::RL5Module::Tests;

	// What a byte source answered one read with, and how often.
	struct FReadOutcome
	{
		static void OnRead(void* UserData, n2io::ReadResult Result)
		{
			FReadOutcome* Outcome = static_cast<FReadOutcome*>(UserData);
			Outcome->Status = static_cast<int32>(Result.status);
			Outcome->NumBytes = static_cast<uint64>(Result.bytesRead);
			++Outcome->NumCalls;
		}

		bool Is(n2io::ReadResult::Status Expected, uint64 ExpectedBytes) const
		{
			return NumCalls == 1 && Status == static_cast<int32>(Expected) && NumBytes == ExpectedBytes;
		}

		int32 NumCalls = 0;
		int32 Status = -1;
		uint64 NumBytes = 0;
	};

	static bool HoldsTheImagesBytes(TConstArrayView<uint8> Read, TConstArrayView<uint8> ImageBytes, int32 Offset)
	{
		return Offset + Read.Num() <= ImageBytes.Num() && FMemory::Memcmp(Read.GetData(), ImageBytes.GetData() + Offset, Read.Num()) == 0;
	}

	static bool HoldsOnly(TConstArrayView<uint8> Read, uint8 Value)
	{
		for (const uint8 Byte : Read)
		{
			if (Byte != Value)
			{
				return false;
			}
		}
		return true;
	}

	// A fetch through Locked of what Filter admits (null: every unit); its OnFetched.
	static UE::Tasks::FTaskEvent IssueFetch(FDNA3ImageLock<UE::DNA3Module::FMutableResidency>& Locked, const n2io::ImageFilter* Filter)
	{
		UE::Tasks::FTaskEvent OnFetched(UE_SOURCE_LOCATION);
		Locked.ExpectFetch(OnFetched).Fetch(Filter, OnFetched);
		return OnFetched;
	}

	// Whether OnFetched completed within half a minute.
	static bool WaitForFetch(const UE::Tasks::FTaskEvent& OnFetched)
	{
		return WaitUntil([&OnFetched]() { return OnFetched.IsCompleted(); });
	}

	// Whether a fetch through Locked of what Filter admits lands and commits Done.
	static bool FetchesDone(FDNA3ImageLock<UE::DNA3Module::FMutableResidency>& Locked, const n2io::ImageFilter* Filter)
	{
		return WaitForFetch(IssueFetch(Locked, Filter)) && Locked.Commit() == n2io::ReadResult::Status::Done;
	}

	// The image of ImageBytes streamed from Source, bootstrapped from the bytes' manifest alone.
	static FDNA3ImageTestSeam::FImageResult LoadStreamed(TConstArrayView<uint8> ImageBytes, TUniquePtr<FDNA3ByteSource>&& Source)
	{
		return FDNA3ImageTestSeam::Load(ImageBytes.Left(ManifestLength(ImageBytes)), MoveTemp(Source));
	}

	// Whether every unit of the locked image is there and the image passes every structural gate.
	static bool IsWholeAndValid(const FDNA3LockedImage& LockedImage)
	{
		const TArray<FUnitState> Units = UnitsOf(LockedImage);
		return NumWithStatus(Units, n2io::UnitStatus::Ready) == Units.Num() && static_cast<bool>(LockedImage.GetDNA().validate(dna3::ValidationTier::All));
	}
}

// The byte source over an asset loaded from its package: ranges of the image are read from the package's
// payload, which is in memory neither before nor after, each read answered once, by an Advance behind the
// flush that issues it, with the image's bytes of that range. A read no range holds whole is Failed at once, and a
// flush with nothing held back triggers its event inside the call. A batch's landing triggers its flush's event and
// answers nothing: its reads answer in the Advance behind it, once, and the batch ends at an Advance behind its handle's
// completion, no Flush behind it. Over an image held in memory a read answers before readAsync returns.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ByteSourceServesAStoredPackageByRange,
	"RigLogic5.DNA3.ByteSource.TheBytesOfAStoredPackageTravelByRange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ByteSourceServesAStoredPackageByRange::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const FAuthoredRig Rig = AuthorRig(*this, 1u);
	if (!Rig.Image.IsValid())
	{
		return false;
	}
	const TArray<uint8> Bytes(Rig.Image->GetBytes());
	const int32 Num = Bytes.Num();
	if (!TestTrue(TEXT("the authored image is long enough to read ranges of"), Num >= 256))
	{
		return false;
	}

	const FStreamInEditor KeepsTheBulkData;
	FStoredAsset Stored;
	if (!Stored.Store(*this, TEXT("ByRange"), Bytes, [](UDNA3Asset&) {}, [](TArrayView<uint8>) {}))
	{
		return false;
	}
	const TSharedRef<const FDNA3ImageBulkData> BulkData = FDNA3AssetTestSeam::GetBulkData(*Stored.Asset);
	if (!TestTrue(TEXT("the loaded asset stores the image's stored layout, a payload in its package"), BulkData->GetImageSize() == Num && BulkData->GetNumPayloads() >= 1 && BulkData->GetRanges().Num() >= 1))
	{
		return false;
	}
	TestFalse(TEXT("the package's payload is not in memory before a read"), BulkData->GetPayload(0).IsBulkDataLoaded());
	{
		const TSharedPtr<FDNA3Image> Streamed = FDNA3ImageTestSeam::Load(BulkData->GetFirstInlineRange(), MakeUnique<FDNA3BulkByteSource>(BulkData)).Image;
		bool bFetched = false;
		if (Streamed.IsValid())
		{
			FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Streamed->TryLockToFetch();
			bFetched = FetchesDone(Locked, nullptr);
		}
		const FDNA3ReadCount Count = bFetched ? FDNA3ImageTestSeam::GetReadCount(*Streamed) : FDNA3ReadCount();
		const uint64 Resident = bFetched ? ResidentSizeOf(Streamed->TryLock()) : 0u;
		TestTrue(TEXT("a whole fetch through the bulk source of the package, its payload on disk, counts the payload's bytes read, and read and copied are the resident bytes but the units the load's first inline range held"),
			bFetched && Count.NumBytesRead > 0u && Count.NumBytesRead + Count.NumBytesCopied + FirstInlineRangeUnitBytes(Bytes) == Resident && !BulkData->GetPayload(0).IsBulkDataLoaded());
	}
	{
		FDNA3BulkByteSource Source(BulkData);
		TestTrue(TEXT("the source is as long as the image"), Source.size() == static_cast<std::uint64_t>(Num));

		// Every range a payload holds, whole, and sixteen bytes from the middle of each longer than 32: a
		// read lies in one range.
		TArray<int32> Offsets;
		TArray<int32> Sizes;
		// The longest range a payload holds, which the reads below read in.
		int32 Longest = 0;
		int32 LongestSize = 0;
		const TConstArrayView<FDNA3StoredRange> Ranges = BulkData->GetRanges();
		for (int32 Index = 0; Index < Ranges.Num(); ++Index)
		{
			if (Ranges[Index].Payload == INDEX_NONE)
			{
				continue;
			}
			const int32 Start = static_cast<int32>(Ranges[Index].ImageOffset);
			const int32 Length = (Index + 1 < Ranges.Num() ? static_cast<int32>(Ranges[Index + 1].ImageOffset) : Num) - Start;
			Offsets.Add(Start);
			Sizes.Add(Length);
			if (Length > LongestSize)
			{
				Longest = Start;
				LongestSize = Length;
			}
			if (Length > 32)
			{
				Offsets.Add(Start + Length / 2);
				Sizes.Add(16);
			}
		}
		if (!TestTrue(TEXT("a payload holds a range of 64 bytes at least"), LongestSize >= 64))
		{
			return false;
		}
		const int32 NumReads = Offsets.Num();
		TArray<TArray<uint8>> Buffers;
		Buffers.SetNum(NumReads);
		TArray<FReadOutcome> Outcomes;
		Outcomes.SetNum(NumReads);
		for (int32 Index = 0; Index < NumReads; ++Index)
		{
			Buffers[Index].Init(0xCD, Sizes[Index]);
			Source.readAsync(static_cast<std::uint64_t>(Offsets[Index]), reinterpret_cast<char*>(Buffers[Index].GetData()), static_cast<std::size_t>(Sizes[Index]), &FReadOutcome::OnRead, &Outcomes[Index], n2io::CancelToken());
		}
		bool bAnsweredAheadOfTheFlush = false;
		for (const FReadOutcome& Outcome : Outcomes)
		{
			bAnsweredAheadOfTheFlush |= Outcome.NumCalls != 0;
		}
		TestFalse(TEXT("no read of the package's bytes answers ahead of the flush"), bAnsweredAheadOfTheFlush);
		Source.Flush(UE::Tasks::FTaskEvent(UE_SOURCE_LOCATION));
		const auto HaveAllAnswered = [&Outcomes]()
		{
			bool bAnswered = true;
			for (const FReadOutcome& Outcome : Outcomes)
			{
				bAnswered &= Outcome.NumCalls != 0;
			}
			return bAnswered;
		};
		if (!TestTrue(TEXT("the reads answer"), WaitUntil([&Source, &HaveAllAnswered]() { Source.Advance(); return HaveAllAnswered(); })))
		{
			return false;
		}
		for (int32 Index = 0; Index < NumReads; ++Index)
		{
			TestTrue(*FString::Printf(TEXT("read %d: answered once, Done, with its length"), Index), Outcomes[Index].Is(EStatus::Done, static_cast<uint64>(Sizes[Index])));
			TestTrue(*FString::Printf(TEXT("read %d: the image's bytes of its range"), Index), HoldsTheImagesBytes(Buffers[Index], Bytes, Offsets[Index]));
		}
		TestFalse(TEXT("the package's payload is not in memory after the reads"), BulkData->GetPayload(0).IsBulkDataLoaded());

		// Sixteen bytes from eight ahead of the image's end.
		TArray<uint8> PastTheEnd;
		PastTheEnd.Init(0xCD, 16);
		FReadOutcome PastTheEndOutcome;
		Source.readAsync(static_cast<std::uint64_t>(Num - 8), reinterpret_cast<char*>(PastTheEnd.GetData()), 16, &FReadOutcome::OnRead, &PastTheEndOutcome, n2io::CancelToken());
		TestTrue(TEXT("a read past the image's end is Failed at once"), PastTheEndOutcome.Is(EStatus::Failed, 0) && HoldsOnly(PastTheEnd, 0xCD));
		const UE::Tasks::FTaskEvent NothingHeld(UE_SOURCE_LOCATION);
		Source.Flush(NothingHeld);
		TestTrue(TEXT("a flush with no read held back triggers its event inside the call"), NothingHeld.IsCompleted());

		TArray<uint8> Batched;
		Batched.Init(0xCD, 64);
		FReadOutcome BatchedOutcome;
		Source.readAsync(static_cast<std::uint64_t>(Longest), reinterpret_cast<char*>(Batched.GetData()), 64, &FReadOutcome::OnRead, &BatchedOutcome, n2io::CancelToken());
		const UE::Tasks::FTaskEvent BatchFetched(UE_SOURCE_LOCATION);
		Source.Flush(BatchFetched);
		if (!TestTrue(TEXT("the batch lands"), WaitForFetch(BatchFetched)))
		{
			return false;
		}
		const bool bUnansweredAtTheLanding = BatchedOutcome.NumCalls == 0;
		Source.Advance();
		const bool bAnsweredBehindIt = BatchedOutcome.Is(EStatus::Done, 64) && HoldsTheImagesBytes(Batched, Bytes, Longest);
		Source.Advance();
		TestTrue(TEXT("a batch's landing triggers its flush's event and answers nothing; the Advance behind it answers its read, and a later Advance nothing again"),
			bUnansweredAtTheLanding && bAnsweredBehindIt && BatchedOutcome.Is(EStatus::Done, 64));
		TestTrue(TEXT("an answered batch ends at an Advance once its handle has completed, with no Flush behind it: nothing of it stands"),
			WaitUntil([&Source]() { Source.Advance(); return Source.GetNumBatches() == 0; }) && BatchedOutcome.Is(EStatus::Done, 64));
	}
	{
		const TSharedRef<const FDNA3ImageBulkData> InMemory = StoredLayoutOf(Bytes);
		FDNA3BulkByteSource Source(InMemory);
		// The last range, a payload's.
		const FDNA3StoredRange& Last = InMemory->GetRanges().Last();
		const int32 At = static_cast<int32>(Last.ImageOffset);
		const int32 Size = FMath::Min(Num - At, 100);
		TArray<uint8> Buffer;
		Buffer.Init(0xCD, Size);
		FReadOutcome Outcome;
		Source.readAsync(static_cast<std::uint64_t>(At), reinterpret_cast<char*>(Buffer.GetData()), static_cast<std::size_t>(Size), &FReadOutcome::OnRead, &Outcome, n2io::CancelToken());
		TestTrue(TEXT("over a payload in memory a read answers before readAsync returns, with the image's bytes"),
			Last.Payload != INDEX_NONE && Outcome.Is(EStatus::Done, static_cast<uint64>(Size)) && HoldsTheImagesBytes(Buffer, Bytes, At));
	}
	return true;
}

// The inline bytes a streamed image's DNA holds in blocks of its own, released behind the committed fetch of its inline
// units: of a stored layout whose inline ranges hold the manifest and the inline units alone nothing inline is kept, no
// manifest, the ranges and the image's length as they were; a second release changes nothing. A read of a released range
// answers Failed inside the call and writes nothing; a read of a payload's range answers as over the twin layout nothing was
// released of, and a fetch of every unit over each brings the same units, Done, every one past the unit layout gate.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageBulkDataReleasesItsInlineData,
	"RigLogic5.DNA3.StreamedImage.TheInlineBytesTheImageHoldsAreReleasedAndAReadOfThemIsRefused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageBulkDataReleasesItsInlineData::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	const TSharedRef<FDNA3ImageBulkData> Released = StoredLayoutOf(Bytes);
	const TSharedRef<FDNA3ImageBulkData> Twin = StoredLayoutOf(Bytes);
	const TArray<uint8> Manifest(Twin->GetFirstInlineRange());
	const n2io::UnitTypeFilter InlineUnits = dna3::filters::presets::required();
	// Streamed over Layout, its inline units fetched and committed, as an asset's load leaves it.
	const auto LoadWithItsInlineUnits = [&Manifest, &InlineUnits](const TSharedRef<FDNA3ImageBulkData>& Layout)
	{
		TSharedPtr<FDNA3Image> Streamed = FDNA3ImageTestSeam::Load(Manifest, MakeUnique<FDNA3BulkByteSource>(Layout)).Image;
		bool bFetched = false;
		if (Streamed.IsValid())
		{
			FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Streamed->TryLockToFetch();
			const UE::Tasks::FTaskEvent Fetched(UE_SOURCE_LOCATION);
			Locked.ExpectFetch(Fetched).Fetch(&InlineUnits, Fetched);
			bFetched = Fetched.IsCompleted() && Locked.Commit() == EStatus::Done;
		}
		return bFetched ? Streamed : TSharedPtr<FDNA3Image>();
	};
	const TSharedPtr<FDNA3Image> OverReleased = LoadWithItsInlineUnits(Released);
	const TSharedPtr<FDNA3Image> OverTwin = LoadWithItsInlineUnits(Twin);
	const int32 NumInlineBytes = Released->GetInlineData().Num();
	if (!TestTrue(TEXT("two images streamed over twin stored layouts, their inline units fetched, the first inline range all of the inline data and more than the manifest"),
		OverReleased.IsValid() && OverTwin.IsValid() && NumInlineBytes == Manifest.Num() && NumInlineBytes > ManifestLength(Bytes)))
	{
		return false;
	}
	Released->ReleaseInlineData();
	const bool bNoneKept = Released->GetInlineData().Num() == 0 && Released->GetFirstInlineRange().Num() == 0
		&& Released->GetRanges().Num() == Twin->GetRanges().Num() && Released->GetImageSize() == Twin->GetImageSize();
	Released->ReleaseInlineData();
	TestTrue(TEXT("the release keeps no inline byte and no first inline range, the ranges and the image's length as they were, and a second changes nothing"),
		bNoneKept && Released->GetInlineData().Num() == 0 && Released->GetRanges().Num() == Twin->GetRanges().Num());
	AddInfo(FString::Printf(TEXT("the inline bytes released: %d of the image's %lld"), NumInlineBytes, Released->GetImageSize()));

	{
		FDNA3BulkByteSource Source(Released);
		const int32 Size = FMath::Min(NumInlineBytes, 64);
		TArray<uint8> Buffer;
		Buffer.Init(0xCD, Size);
		FReadOutcome Outcome;
		Source.readAsync(0u, reinterpret_cast<char*>(Buffer.GetData()), static_cast<std::size_t>(Size), &FReadOutcome::OnRead, &Outcome, n2io::CancelToken());
		TestTrue(TEXT("a read of a released range answers Failed inside the call and writes nothing"), Outcome.Is(EStatus::Failed, 0u) && HoldsOnly(Buffer, 0xCD));
		const FDNA3StoredRange& Last = Released->GetRanges().Last();
		const int32 At = static_cast<int32>(Last.ImageOffset);
		const int32 LastSize = FMath::Min(Bytes.Num() - At, 100);
		TArray<uint8> FromAPayload;
		FromAPayload.Init(0xCD, LastSize);
		FReadOutcome PayloadOutcome;
		Source.readAsync(static_cast<std::uint64_t>(At), reinterpret_cast<char*>(FromAPayload.GetData()), static_cast<std::size_t>(LastSize), &FReadOutcome::OnRead, &PayloadOutcome, n2io::CancelToken());
		TestTrue(TEXT("a read of a payload's range answers with the image's bytes"),
			Last.Payload != INDEX_NONE && PayloadOutcome.Is(EStatus::Done, static_cast<uint64>(LastSize)) && HoldsTheImagesBytes(FromAPayload, Bytes, At));
	}

	const auto FetchEveryUnit = [](FDNA3Image& Image, uint64& OutResidentSize)
	{
		FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Image.TryLockToFetch();
		const UE::Tasks::FTaskEvent Fetched(UE_SOURCE_LOCATION);
		Locked.ExpectFetch(Fetched).Fetch(nullptr, Fetched);
		const bool bDone = Fetched.IsCompleted() && Locked.Commit() == EStatus::Done && static_cast<bool>(Locked->GetDNA().validate(dna3::ValidationTier::UnitLayout));
		OutResidentSize = ResidentSizeOf(Locked);
		return bDone;
	};
	uint64 ReleasedSize = 0;
	uint64 TwinSize = 0;
	const bool bReleasedDone = FetchEveryUnit(*OverReleased, ReleasedSize);
	const bool bTwinDone = FetchEveryUnit(*OverTwin, TwinSize);
	TestTrue(TEXT("a fetch of every unit over the released layout brings what it brings over the twin, Done, past the unit layout gate"),
		bReleasedDone && bTwinDone && ReleasedSize == TwinSize && ReleasedSize > 0u);
	return true;
}

// An image bootstrapped from its manifest alone names every unit the whole image holds - type, id, version
// and size - and holds none: nothing resident, the unit layout gate UnitNotResident, no fetch in flight. A
// whole image has nothing to fetch and nothing to unload. A load without a source, one from a truncated
// manifest, one from a manifest a file version above the library's latest (NewerFileVersion) and one
// from a manifest whose version word the load's header gate refuses (InvalidHeader) is refused.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageAManifestAloneAnswersTheIndex,
	"RigLogic5.DNA3.Image.AManifestAloneAnswersTheIndexAndNoUnit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageAManifestAloneAnswersTheIndex::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	const TSharedPtr<FDNA3Image> Whole = FDNA3ImageTestSeam::Load(TArray<uint8>(Bytes)).Image;
	const FDNA3ImageTestSeam::FImageResult Loaded = LoadStreamed(Bytes, MakeUnique<FDNA3BulkByteSource>(StoredLayoutOf(Bytes)));
	const TSharedPtr<FDNA3Image> Streamed = Loaded.Image;
	if (!TestTrue(TEXT("the whole image loads"), Whole.IsValid()) || !TestTrue(TEXT("the manifest loads"), Streamed.IsValid() && static_cast<bool>(Loaded.Result)))
	{
		return false;
	}
	TestTrue(TEXT("the manifest is a part of the image"), ManifestLength(Bytes) > 0 && ManifestLength(Bytes) < Bytes.Num());
	TestTrue(TEXT("the image is streamed and holds no bytes of its own; the whole one is not and does"),
		Streamed->IsStreamed() && Streamed->GetBytes().Num() == 0 && !Whole->IsStreamed() && Whole->GetBytes().Num() == Bytes.Num());

	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedWhole = Whole->TryLockToFetch();
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> LockedStreamed = Streamed->TryLock();
	const TArray<FUnitState> WholeUnits = UnitsOf(LockedWhole);
	const TArray<FUnitState> Units = UnitsOf(LockedStreamed);
	TestTrue(TEXT("the whole image holds every unit"), WholeUnits.Num() > 3 && NumWithStatus(WholeUnits, n2io::UnitStatus::Ready) == WholeUnits.Num());
	bool bSameIndex = Units.Num() == WholeUnits.Num();
	for (int32 Index = 0; bSameIndex && Index < Units.Num(); ++Index)
	{
		bSameIndex = Units[Index].AsReady() == WholeUnits[Index];
	}
	TestTrue(TEXT("the manifest names every unit of the image: its type, id, version and size"), bSameIndex);
	TestTrue(TEXT("and holds none"), NumWithStatus(Units, n2io::UnitStatus::Unfetched) == Units.Num() && ResidentSizeOf(LockedStreamed) == 0);
	TestTrue(TEXT("the unit layout gate answers UnitNotResident"), LockedStreamed->GetDNA().validate(dna3::ValidationTier::UnitLayout).status == dna3::Status::UnitNotResident);
	TestFalse(TEXT("no fetch is in flight"), Streamed->HasFetchInFlight());

	const UE::Tasks::FTaskEvent OfTheWhole = IssueFetch(LockedWhole, nullptr);
	TestTrue(TEXT("a whole image has nothing to fetch and nothing to unload: its fetch's event is triggered inside the call"),
		OfTheWhole.IsCompleted() && LockedWhole.Commit() == n2io::ReadResult::Status::Done && LockedWhole.Unload(nullptr) == 0 && NumWithStatus(UnitsOf(LockedWhole), n2io::UnitStatus::Ready) == WholeUnits.Num());

	const FDNA3ImageTestSeam::FImageResult NoSource = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>());
	TestTrue(TEXT("a load without a source is refused"), !NoSource.Image.IsValid() && NoSource.Result.status == dna3::Status::LoadFailed);
	const FDNA3ImageTestSeam::FImageResult StreamedWithNoResources =
		FDNA3ImageTestSeam::LoadWithNoResources(TConstArrayView<uint8>(Bytes).Left(ManifestLength(Bytes)), MakeUnique<FDNA3BulkByteSource>(StoredLayoutOf(Bytes)));
	TestTrue(TEXT("a streamed load without memory resources is refused"), !StreamedWithNoResources.Image.IsValid() && StreamedWithNoResources.Result.status == dna3::Status::LoadFailed);
	const FDNA3ImageTestSeam::FImageResult WholeWithNoResources = FDNA3ImageTestSeam::LoadWithNoResources(TArray<uint8>(Bytes));
	TestTrue(TEXT("a whole load without memory resources is refused"), !WholeWithNoResources.Image.IsValid() && WholeWithNoResources.Result.status == dna3::Status::LoadFailed);
	const TConstArrayView<uint8> Truncated = TConstArrayView<uint8>(Bytes).Left(ManifestLength(Bytes) - 64);
	const FDNA3ImageTestSeam::FImageResult OfTheTruncated = FDNA3ImageTestSeam::Load(Truncated, MakeUnique<FDNA3BulkByteSource>(StoredLayoutOf(Bytes)));
	TestTrue(TEXT("a truncated manifest is refused"), !OfTheTruncated.Image.IsValid() && !OfTheTruncated.Result);

	// The header's version word, behind its signature.
	const auto AtFileVersion = [&Bytes](uint32 Version)
	{
		TArray<uint8> Manifest(TConstArrayView<uint8>(Bytes).Left(ManifestLength(Bytes)));
		FMemory::Memcpy(Manifest.GetData() + offsetof(n2io::ImageHeader, version), &Version, sizeof(Version));
		return Manifest;
	};
	const uint32 Latest = static_cast<uint32>(dna3::FileVersion::latest);
	const TArray<uint8> Newer = AtFileVersion(Latest + 1);
	// Every file version from minSupported to latest is of latest's generation (the header gate compares the high 16 bits
	// alone): the generation below latest's is another one wherever the floor and the latest stand.
	const TArray<uint8> OfAnotherGeneration = AtFileVersion(n2io::rev(static_cast<uint16>(n2io::high16(Latest) - 1u), n2io::low16(Latest)));
	const FDNA3ImageTestSeam::FImageResult OfTheNewer = FDNA3ImageTestSeam::Load(Newer, MakeUnique<FDNA3BulkByteSource>(StoredLayoutOf(Bytes)));
	TestTrue(TEXT("a manifest one file version above the latest is refused as NewerFileVersion"),
		!OfTheNewer.Image.IsValid() && OfTheNewer.Result.status == dna3::Status::NewerFileVersion);
	const FDNA3ImageTestSeam::FImageResult OfTheOtherGeneration = FDNA3ImageTestSeam::Load(OfAnotherGeneration, MakeUnique<FDNA3BulkByteSource>(StoredLayoutOf(Bytes)));
	TestTrue(TEXT("a manifest whose version word names another generation is refused by the load's header gate, as InvalidHeader"),
		!OfTheOtherGeneration.Image.IsValid() && OfTheOtherGeneration.Result.status == dna3::Status::InvalidHeader);
	return true;
}

// A fetch through one LOD's filter brings the units that filter admits and no other: they pass the unit
// layout and hash gates under that filter, a typed read of one answers, and the image whole is still
// UnitNotResident. An unload through the filter releases units it admits and no other; a fetch brings them
// back as they were. A fetch of the rest leaves the image whole and valid.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageOneLODsUnitsAreFetched,
	"RigLogic5.DNA3.Image.OneLODsUnitsAreFetchedUnloadedAndFetchedAgain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageOneLODsUnitsAreFetched::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	const TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, MakeUnique<FDNA3BulkByteSource>(StoredLayoutOf(Bytes))).Image;
	if (!TestTrue(TEXT("the manifest loads"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	// The inline units first, as the asset's load lands them: a LOD filter is asked with the descriptors.
	const bool bTheInlineUnits = FetchTheInlineUnits(LockedStreamed);
	const dna3::filters::LODFilter Coarsest(2u, nullptr, FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	const UE::Tasks::FTaskEvent First = IssueFetch(LockedStreamed, &Coarsest);
	TestTrue(TEXT("a fetch from bytes in memory has landed as it returns, and commits Done"), bTheInlineUnits && First.IsCompleted() && LockedStreamed.Commit() == n2io::ReadResult::Status::Done);

	const TArray<FUnitState> Units = UnitsOf(LockedStreamed);
	int32 NumAdmitted = 0;
	bool bAsAdmitted = true;
	for (const FUnitState& Unit : Units)
	{
		const bool bAdmitted = dna3::filters::evaluate(&Coarsest, LockedStreamed->GetDNA().find(Unit.AssetId, Unit.FragmentId), n2io::UnitRangeQuery(Unit.Type, Unit.Version, Unit.Id, Unit.Id, Unit.AssetId, Unit.FragmentId)) == dna3::filters::Outcome::Kept;
		NumAdmitted += bAdmitted ? 1 : 0;
		bAsAdmitted &= Unit.Status == (bAdmitted ? n2io::UnitStatus::Ready : n2io::UnitStatus::Unfetched);
	}
	TestTrue(TEXT("the units the LOD's filter admits are there and the others are absent"), bAsAdmitted && NumAdmitted > 0 && NumAdmitted < Units.Num());
	TestTrue(TEXT("under the filter they were fetched with they pass the unit layout and hash gates"),
		static_cast<bool>(LockedStreamed->GetDNA().validate(dna3::ValidationTier::UnitLayout, &Coarsest)) && static_cast<bool>(LockedStreamed->GetDNA().validate(dna3::ValidationTier::Hash, &Coarsest)));
	TestTrue(TEXT("the image whole is still UnitNotResident"), LockedStreamed->GetDNA().validate(dna3::ValidationTier::UnitLayout).status == dna3::Status::UnitNotResident);
	TestTrue(TEXT("a typed read of a fetched unit answers"), LockedStreamed->GetDNA().fragments()[0]->descriptor().numLODs() == 3u);
	const uint64 ResidentAfterTheFetch = ResidentSizeOf(LockedStreamed);

	const uint32 NumUnloaded = LockedStreamed.Unload(&Coarsest);
	const TArray<FUnitState> Unloaded = UnitsOf(LockedStreamed);
	uint32 NumReleased = 0;
	bool bNoOtherChanged = Unloaded.Num() == Units.Num();
	for (int32 Index = 0; bNoOtherChanged && Index < Units.Num(); ++Index)
	{
		if (Units[Index].Status == n2io::UnitStatus::Ready && Unloaded[Index].Status == n2io::UnitStatus::Unfetched)
		{
			++NumReleased;
		}
		else
		{
			bNoOtherChanged = Unloaded[Index] == Units[Index];
		}
	}
	TestTrue(TEXT("an unload releases units its filter admits and no other, and says how many"),
		NumUnloaded > 0 && NumUnloaded == NumReleased && bNoOtherChanged && ResidentSizeOf(LockedStreamed) < ResidentAfterTheFetch);

	const bool bSecond = FetchesDone(LockedStreamed, &Coarsest);
	TestTrue(TEXT("a fetch brings the unloaded units back as they were"),
		bSecond && UnitsOf(LockedStreamed) == Units && ResidentSizeOf(LockedStreamed) == ResidentAfterTheFetch && static_cast<bool>(LockedStreamed->GetDNA().validate(dna3::ValidationTier::Hash, &Coarsest)));

	const bool bRest = FetchesDone(LockedStreamed, nullptr);
	TestTrue(TEXT("a fetch of the rest leaves the image whole and valid"), bRest && IsWholeAndValid(LockedStreamed));
	return true;
}

// Reads that fail: the fetch has not landed while they are held - its locked image stands, and one ended leaves the
// image answering no locked image -, and commits Failed once they land, the image as it was before the fetch; a fetch
// handed an event already completed is refused and commits Failed, nothing read. Where
// one read of a fetch fails the fetch is Failed and that read's unit alone is absent; the next fetch asks for that unit
// alone and leaves the image whole and valid. A locked image that ended ahead of its fetch's landing leaves the fetch to
// the image, whose next fetch lock answers it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageAFailedReadIsReported,
	"RigLogic5.DNA3.Image.AFailedReadIsReportedAndLeavesTheImageAsItWas",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageAFailedReadIsReported::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	// The image's from here on.
	FHeldByteSource* Held = new FHeldByteSource(Bytes);
	const TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>(Held)).Image;
	if (!TestTrue(TEXT("the manifest loads"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	const TArray<FUnitState> Before = UnitsOf(LockedStreamed);

	const UE::Tasks::FTaskEvent Failing = IssueFetch(LockedStreamed, nullptr);
	TestTrue(TEXT("a fetch has not landed while its reads are held: one read a unit, issued behind one flush, the image locked meanwhile"),
		!Failing.IsCompleted() && Streamed->HasFetchInFlight() && Streamed->IsLocked() && Held->NumHeld() == Before.Num() && Held->NumFlushes == 1
		&& !Streamed->TryLock().IsValid());
	Held->Release([](int32) { return EStatus::Failed; });
	TestTrue(TEXT("every read failed: the fetch lands and commits Failed"), Failing.IsCompleted() && !Streamed->HasFetchInFlight() && LockedStreamed.Commit() == EStatus::Failed);
	TestTrue(TEXT("and the image is as it was"), UnitsOf(LockedStreamed) == Before && ResidentSizeOf(LockedStreamed) == 0);

	UE::Tasks::FTaskEvent Completed(UE_SOURCE_LOCATION);
	Completed.Trigger();
	LockedStreamed.ExpectFetch(Completed).Fetch(nullptr, Completed);
	TestTrue(TEXT("a fetch handed an event already completed is refused: no read issued, no flush, it commits Failed and the image is as it was"),
		Held->NumHeld() == 0 && Held->NumFlushes == 1 && !Streamed->HasFetchInFlight() && LockedStreamed.Commit() == EStatus::Failed && UnitsOf(LockedStreamed) == Before);

	const UE::Tasks::FTaskEvent Partly = IssueFetch(LockedStreamed, nullptr);
	Held->Release([](int32 Index) { return Index == 1 ? EStatus::Failed : EStatus::Done; });
	const EStatus PartlyCommitted = Partly.IsCompleted() ? LockedStreamed.Commit() : EStatus::Done;
	const TArray<FUnitState> AfterPartly = UnitsOf(LockedStreamed);
	TestTrue(TEXT("one read failed: the fetch is Failed and that read's unit alone is absent"),
		PartlyCommitted == EStatus::Failed && NumWithStatus(AfterPartly, n2io::UnitStatus::Unfetched) == 1 && NumWithStatus(AfterPartly, n2io::UnitStatus::Ready) == Before.Num() - 1);

	// Its locked image ends with the read held: the image answers none until it lands, then answers it as it hands one out.
	IssueFetch(LockedStreamed, nullptr);
	TestTrue(TEXT("the next fetch asks for the absent unit alone"), Held->NumHeld() == 1);
	LockedStreamed = FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	const bool bNoneWhileInFlight = !Streamed->TryLock().IsValid() && Streamed->IsLocked();
	Held->Release([](int32) { return EStatus::Done; });
	LockedStreamed = Streamed->TryLockToFetch();
	TestTrue(TEXT("a fetch whose locked image ended holds the image until it lands; the next fetch lock finds it answered, and the image whole and valid"),
		bNoneWhileInFlight && LockedStreamed.IsValid() && !Streamed->HasFetchInFlight() && LockedStreamed.Commit() == EStatus::Done && IsWholeAndValid(LockedStreamed));
	return true;
}

namespace UE::RL5Module::StreamedImageTests
{
	template <typename TImage, typename = void>
	constexpr bool bLocksToFetch = false;
	template <typename TImage>
	constexpr bool bLocksToFetch<TImage, std::void_t<decltype(DeclVal<TImage&>().TryLockToFetch())>> = true;

	template <typename TLocked, typename = void>
	constexpr bool bFetches = false;
	template <typename TLocked>
	constexpr bool bFetches<TLocked, std::void_t<
		decltype(DeclVal<TLocked&>().ExpectFetch(DeclVal<UE::Tasks::FTaskEvent&>())),
		decltype(DeclVal<TLocked&>().Fetch(nullptr, DeclVal<UE::Tasks::FTaskEvent&>())),
		decltype(DeclVal<TLocked&>().Commit()),
		decltype(DeclVal<TLocked&>().Unload(nullptr))>> = true;

	// What a const image hands out changes no unit of it.
	static_assert(!bLocksToFetch<const FDNA3Image> && bLocksToFetch<FDNA3Image>, "a const image hands out no fetch lock");
	static_assert(!bFetches<FDNA3ImageLock<UE::DNA3Module::FFixedResidency>> && !bFetches<const FDNA3ImageLock<UE::DNA3Module::FFixedResidency>> && !bFetches<const FDNA3ImageLock<UE::DNA3Module::FMutableResidency>> && bFetches<FDNA3ImageLock<UE::DNA3Module::FMutableResidency>>,
		"only a changeable FMutableResidency lock fetches, commits and unloads");
	static_assert(!bFetches<FDNA3LockedImage> && !bFetches<const FDNA3LockedImage>, "the locked image a lock reads changes no residency");
	static_assert(std::is_constructible_v<FDNA3ImageLock<UE::DNA3Module::FFixedResidency>, FDNA3ImageLock<UE::DNA3Module::FMutableResidency>&&>
		&& !std::is_constructible_v<FDNA3ImageLock<UE::DNA3Module::FMutableResidency>, FDNA3ImageLock<UE::DNA3Module::FFixedResidency>&&>,
		"a FMutableResidency lock converts to a FFixedResidency one, never the reverse");
	static_assert(std::is_convertible_v<const FDNA3ImageLock<UE::DNA3Module::FFixedResidency>&, const FDNA3LockedImage&> && std::is_convertible_v<const FDNA3ImageLock<UE::DNA3Module::FMutableResidency>&, const FDNA3LockedImage&>,
		"either lock reads as its locked image");
	static_assert(!std::is_default_constructible_v<FDNA3LockedImage> && !std::is_copy_constructible_v<FDNA3LockedImage> && !std::is_move_constructible_v<FDNA3LockedImage>,
		"a locked image is had through a lock alone");
}

// A read lock answers no landed read: behind a fetch whose fetch lock ended first, a read lock finds the units as the
// fetch's issue left them, and the next fetch lock answers the reads.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageAReadLockLeavesTheLandedReads,
	"RigLogic5.DNA3.Image.AReadLockLeavesTheLandedReadsToTheNextFetchLock",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageAReadLockLeavesTheLandedReads::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	// The image's from here on.
	FHeldByteSource* Held = new FHeldByteSource(Bytes);
	const TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>(Held)).Image;
	if (!TestTrue(TEXT("the manifest loads"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	const int32 NumReadyBefore = NumWithStatus(UnitsOf(LockedStreamed), n2io::UnitStatus::Ready);
	const UE::Tasks::FTaskEvent Fetched = IssueFetch(LockedStreamed, nullptr);
	LockedStreamed = FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	Held->Release([](int32) { return EStatus::Done; });
	if (!TestTrue(TEXT("the fetch lands behind the end of its fetch lock"), Fetched.IsCompleted() && !Streamed->HasFetchInFlight()))
	{
		return false;
	}
	{
		const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Read = Streamed->TryLock();
		TestTrue(TEXT("a read lock of the image finds no unit the fetch brought resident"),
			Read.IsValid() && NumWithStatus(UnitsOf(Read), n2io::UnitStatus::Ready) == NumReadyBefore);
	}
	LockedStreamed = Streamed->TryLockToFetch();
	TestTrue(TEXT("the next fetch lock answers the landed reads: nothing left to commit, the image whole and valid"),
		LockedStreamed.IsValid() && LockedStreamed.Commit() == EStatus::Done && IsWholeAndValid(LockedStreamed));
	return true;
}

// A fetch whose reads land Cancelled commits Cancelled and leaves the image as it was; a fetch behind it is its own.
// A fetch its image cancels, no locked image standing, lands Cancelled at its source's Cancel and leaves the image
// as it was; with no fetch in flight the image then ends at once, every read answered before its source ends.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageACancelledFetch,
	"RigLogic5.DNA3.Image.ACancelledFetchLeavesTheImageAsItWas",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageACancelledFetch::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	// The image's from here on.
	FHeldByteSource* Held = new FHeldByteSource(Bytes);
	TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>(Held)).Image;
	if (!TestTrue(TEXT("the manifest loads"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	const TArray<FUnitState> Before = UnitsOf(LockedStreamed);

	const UE::Tasks::FTaskEvent Cancelled = IssueFetch(LockedStreamed, nullptr);
	Held->Release([](int32) { return EStatus::Cancelled; });
	TestTrue(TEXT("its reads landed Cancelled, the fetch commits Cancelled and the image is as it was"),
		Cancelled.IsCompleted() && LockedStreamed.Commit() == EStatus::Cancelled && UnitsOf(LockedStreamed) == Before && ResidentSizeOf(LockedStreamed) == 0);

	const UE::Tasks::FTaskEvent Again = IssueFetch(LockedStreamed, nullptr);
	Held->Release([](int32) { return EStatus::Done; });
	TestTrue(TEXT("a fetch behind a cancelled one is its own: the image is whole and valid"), Again.IsCompleted() && LockedStreamed.Commit() == EStatus::Done && IsWholeAndValid(LockedStreamed));

	TestTrue(TEXT("an unload of everything releases units"), LockedStreamed.Unload(nullptr) > 0);
	const TArray<FUnitState> Unloaded = UnitsOf(LockedStreamed);
	const uint64 UnloadedSize = ResidentSizeOf(LockedStreamed);
	const UE::Tasks::FTaskEvent Outstanding = IssueFetch(LockedStreamed, nullptr);
	TestTrue(TEXT("a fetch of the unloaded units has not landed"), !Outstanding.IsCompleted() && Held->NumHeld() > 0);
	LockedStreamed = FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	Streamed->CancelFetch();
	const bool bLanded = Held->NumCancels == 1 && Held->NumHeld() == 0 && Outstanding.IsCompleted() && !Streamed->HasFetchInFlight();
	LockedStreamed = Streamed->TryLockToFetch();
	TestTrue(TEXT("a fetch its image cancels lands Cancelled at its source's Cancel"), bLanded);
	TestTrue(TEXT("the next fetch lock finds it answered: no fetch left to commit, the image as the unload left it"),
		LockedStreamed.IsValid() && LockedStreamed.Commit() == EStatus::Done && UnitsOf(LockedStreamed) == Unloaded && ResidentSizeOf(LockedStreamed) == UnloadedSize);
	const TSharedRef<FHeldByteSource::FEnd> SourceEnd = Held->End;
	LockedStreamed = FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	Streamed.Reset();
	TestTrue(TEXT("with no fetch in flight the image ends at once, every read answered before its source ends"), SourceEnd->Num == 1 && SourceEnd->NumUnanswered == 0);
	return true;
}

// An image ended with a fetch in flight is its holder's defect: one Error line, and the image cancels the reads,
// which its source's Cancel lands, and answers them before its source ends - no wait on a read nothing would land.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageEndedWithAFetchInFlight,
	"RigLogic5.DNA3.Image.AnImageEndedWithAFetchInFlightLogsOneErrorAndCancelsItsReads",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageEndedWithAFetchInFlight::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	// The image's from here on.
	FHeldByteSource* Held = new FHeldByteSource(Bytes);
	TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>(Held)).Image;
	if (!TestTrue(TEXT("the manifest loads"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	const UE::Tasks::FTaskEvent Outstanding = IssueFetch(LockedStreamed, nullptr);
	if (!TestTrue(TEXT("the fetch is in flight, its reads held"), !Outstanding.IsCompleted() && Held->NumHeld() > 0))
	{
		return false;
	}
	const TSharedRef<FHeldByteSource::FEnd> SourceEnd = Held->End;
	AddExpectedErrorPlain(TEXT("a streamed DNA3 image ends with a fetch in flight"), EAutomationExpectedErrorFlags::Contains, 1);
	LockedStreamed = FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	Streamed.Reset();
	TestTrue(TEXT("ended with its fetch in flight, the image cancels the reads - they land, though the test released none - and answers them before its source ends"),
		SourceEnd->Num == 1 && SourceEnd->NumUnanswered == 0 && Outstanding.IsCompleted());
	return true;
}

// The image of an asset loaded from its package, streamed from the package's payload: a fetch of every
// unit lands, its batch's completion triggering its event, commits Done and leaves the image whole and valid, the
// payload never in memory. Unloaded and fetched through one LOD's filter, the units that filter admits are back, and
// the next fetch of every unit leaves no unit in flight and the image whole and valid.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageStreamsFromAStoredPackage,
	"RigLogic5.DNA3.Image.AStoredPackagesImageIsFetchedByRange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageStreamsFromAStoredPackage::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	const FStreamInEditor KeepsTheBulkData;
	FStoredAsset Stored;
	if (!Stored.Store(*this, TEXT("StreamedByRange"), Bytes, [](UDNA3Asset&) {}, [](TArrayView<uint8>) {}))
	{
		return false;
	}
	const TSharedRef<const FDNA3ImageBulkData> BulkData = FDNA3AssetTestSeam::GetBulkData(*Stored.Asset);
	TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, MakeUnique<FDNA3BulkByteSource>(BulkData)).Image;
	if (!TestTrue(TEXT("the manifest loads"), Streamed.IsValid()))
	{
		return false;
	}

	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	if (!TestTrue(TEXT("a fetch of every unit lands"), WaitForFetch(IssueFetch(LockedStreamed, nullptr))))
	{
		return false;
	}
	TestTrue(TEXT("Done, the image whole and valid"), LockedStreamed.Commit() == EStatus::Done && IsWholeAndValid(LockedStreamed));
	TestFalse(TEXT("the package's payload is not in memory"), BulkData->GetPayload(0).IsBulkDataLoaded());

	LockedStreamed.Unload(nullptr);
	const TArray<FUnitState> Unloaded = UnitsOf(LockedStreamed);
	const dna3::filters::LODFilter Finest(0u, nullptr, FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	if (!TestTrue(TEXT("a fetch through one LOD's filter lands"), WaitForFetch(IssueFetch(LockedStreamed, &Finest))))
	{
		return false;
	}
	const EStatus OneLOD = LockedStreamed.Commit();
	const TArray<FUnitState> Units = UnitsOf(LockedStreamed);
	bool bAsAdmitted = Units.Num() == Unloaded.Num();
	for (int32 Index = 0; bAsAdmitted && Index < Units.Num(); ++Index)
	{
		const FUnitState& Unit = Units[Index];
		const bool bAdmitted = dna3::filters::evaluate(&Finest, LockedStreamed->GetDNA().find(Unit.AssetId, Unit.FragmentId), n2io::UnitRangeQuery(Unit.Type, Unit.Version, Unit.Id, Unit.Id, Unit.AssetId, Unit.FragmentId)) == dna3::filters::Outcome::Kept;
		bAsAdmitted = Unit.Status == (bAdmitted || Unloaded[Index].Status == n2io::UnitStatus::Ready ? n2io::UnitStatus::Ready : n2io::UnitStatus::Unfetched);
	}
	TestTrue(TEXT("Done: the units that filter admits are back, valid under it, and no other"),
		OneLOD == EStatus::Done && bAsAdmitted && static_cast<bool>(LockedStreamed->GetDNA().validate(dna3::ValidationTier::UnitLayout, &Finest)) && static_cast<bool>(LockedStreamed->GetDNA().validate(dna3::ValidationTier::Hash, &Finest)));

	LockedStreamed.Unload(nullptr);
	if (!TestTrue(TEXT("the next fetch of every unit lands"), WaitForFetch(IssueFetch(LockedStreamed, nullptr))))
	{
		return false;
	}
	const EStatus Last = LockedStreamed.Commit();
	TestTrue(TEXT("no unit is left in flight, and the image is whole and valid"),
		Last == EStatus::Done && NumWithStatus(UnitsOf(LockedStreamed), n2io::UnitStatus::Pending) == 0 && IsWholeAndValid(LockedStreamed));

	return true;
}

// A landed fetch's reads answer only where the image's holder asks: none inside the release that lands them, all of them
// inside the next Fetch, which answers the one ahead of it before it issues - its units resident behind it, the next
// one's reads of them none - or inside a Commit. A holder that commits the landed fetch twice finds it Done the second time.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageAFetchAnswersTheLandedOneAhead,
	"RigLogic5.DNA3.Image.AFetchAnswersTheOneThatLandedAheadOfIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageAFetchAnswersTheLandedOneAhead::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 3u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	// The image's from here on.
	FHeldByteSource* Held = new FHeldByteSource(Bytes);
	const TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>(Held)).Image;
	if (!TestTrue(TEXT("the manifest loads"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	// The inline units first, as the asset's load lands them: a LOD filter is asked with the descriptors.
	if (!TestTrue(TEXT("the inline units land"), FetchTheInlineUnits(LockedStreamed, Held)))
	{
		return false;
	}
	const int32 NumInline = NumWithStatus(UnitsOf(LockedStreamed), n2io::UnitStatus::Ready);
	const dna3::filters::LODFilter Coarsest(2u, nullptr, FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	const UE::Tasks::FTaskEvent First = IssueFetch(LockedStreamed, &Coarsest);
	const int32 NumReads = Held->NumHeld();
	Held->Release([](int32) { return EStatus::Done; });
	TestTrue(TEXT("the release lands the first fetch and answers none of its reads"),
		NumInline > 0 && NumReads > 0 && First.IsCompleted() && NumWithStatus(UnitsOf(LockedStreamed), n2io::UnitStatus::Ready) == NumInline);

	const UE::Tasks::FTaskEvent Second = IssueFetch(LockedStreamed, nullptr);
	const int32 NumOfTheSecond = Held->NumHeld();
	const TArray<FUnitState> AtTheSecond = UnitsOf(LockedStreamed);
	TestTrue(TEXT("the next fetch answers the landed one first: its units resident, and it reads the others alone"),
		NumWithStatus(AtTheSecond, n2io::UnitStatus::Ready) == NumInline + NumReads && NumOfTheSecond == AtTheSecond.Num() - NumInline - NumReads && !Second.IsCompleted());
	Held->Release([](int32) { return EStatus::Done; });
	const bool bCommitted = Second.IsCompleted() && LockedStreamed.Commit() == EStatus::Done;
	TestTrue(TEXT("its own commits Done, the image whole and valid, and a second commit finds none outstanding"),
		bCommitted && LockedStreamed.Commit() == EStatus::Done && IsWholeAndValid(LockedStreamed));
	return true;
}

// A fetch's fragments answer Ready, Issued or both: a fragment whose every unit admitted is Ready issues no read and
// counts its answer inside the Fetch. An image of two fragments, the first whole and the second's inline units alone:
// a fetch of every unit reads the second alone and completes on the landing of its last read, not ahead of it, and
// commits Done; a fetch behind it, every unit Ready, issues no read, has completed as Fetch returns, commits Done, and
// a second commit finds none outstanding.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageAFetchOfReadyFragmentsCompletesInsideIt,
	"RigLogic5.DNA3.Image.AFetchOfReadyFragmentsCompletesInsideItAndOneOfReadyAndIssuedOnesOnItsLastRead",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageAFetchOfReadyFragmentsCompletesInsideIt::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, 2u, 2u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	// The image's from here on.
	FHeldByteSource* Held = new FHeldByteSource(Bytes);
	const TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>(Held)).Image;
	if (!TestTrue(TEXT("the manifest of two fragments loads"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed->TryLockToFetch();
	if (!TestTrue(TEXT("its inline units land"), LockedStreamed->GetDNA().fragments().size() == 2u && FetchTheInlineUnits(LockedStreamed, Held)))
	{
		return false;
	}
	const dna3::Fragment& First = *LockedStreamed->GetDNA().fragments()[0];
	const dna3::filters::FragmentFilter OfTheFirst(First.assetId(), First.fragmentId());
	const UE::Tasks::FTaskEvent OfTheFirstFragment = IssueFetch(LockedStreamed, &OfTheFirst);
	Held->Release([](int32) { return EStatus::Done; });
	if (!TestTrue(TEXT("the first fragment lands whole"), OfTheFirstFragment.IsCompleted() && LockedStreamed.Commit() == EStatus::Done && First.residentSize() > 0u))
	{
		return false;
	}

	const int32 IssuedAhead = Held->NumReadsInto(0u, MAX_uint64);
	const UE::Tasks::FTaskEvent Mixed = IssueFetch(LockedStreamed, nullptr);
	const int32 NumOfTheSecond = Held->NumHeld();
	const bool bReadsTheSecondAlone = NumOfTheSecond > 0 && Held->NumReadsInto(0u, MAX_uint64) == IssuedAhead + NumOfTheSecond && !Mixed.IsCompleted();
	Held->Release([](int32) { return EStatus::Done; }, FMath::Max(NumOfTheSecond - 1, 0));
	const bool bOpenAheadOfTheLast = !Mixed.IsCompleted() && Held->NumHeld() == 1;
	Held->Release([](int32) { return EStatus::Done; });
	TestTrue(TEXT("a fetch of a Ready fragment and an Issued one reads the Issued one's units alone"), bReadsTheSecondAlone);
	TestTrue(TEXT("it has not completed while its last read is held, completes on that read's landing, and commits Done"),
		bOpenAheadOfTheLast && Mixed.IsCompleted() && LockedStreamed.Commit() == EStatus::Done && IsWholeAndValid(LockedStreamed));

	const int32 IssuedBeforeTheReady = Held->NumReadsInto(0u, MAX_uint64);
	const UE::Tasks::FTaskEvent Ready = IssueFetch(LockedStreamed, nullptr);
	const bool bReadyCompleted = Ready.IsCompleted() && Held->NumHeld() == 0 && Held->NumReadsInto(0u, MAX_uint64) == IssuedBeforeTheReady;
	const EStatus FirstCommit = LockedStreamed.Commit();
	const EStatus SecondCommit = LockedStreamed.Commit();
	TestTrue(TEXT("a fetch of fragments every unit of which is Ready issues no read, has completed as Fetch returns, commits Done, and a second commit finds none outstanding"),
		bReadyCompleted && FirstCommit == EStatus::Done && SecondCommit == EStatus::Done);
	return true;
}

// An image of two fragments, the second of one LOD more: a fetch asks every fragment and issues the reads
// of them all behind one flush; it has not landed until the last read lands and is Failed where one read of
// the second fragment fails, that unit alone absent; the next fetch leaves the image whole and valid. Stored as a stored layout,
// the image has one payload a LOD of the fragment with the most, and streamed from the stored layout it is whole and
// valid behind one fetch.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageOfSeveralFragments,
	"RigLogic5.DNA3.Image.AnImageOfSeveralFragmentsIsFetchedAcrossThem",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageOfSeveralFragments::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;
	using EStatus = n2io::ReadResult::Status;

	constexpr uint32 NumLODs = 2u;
	const TArray<uint8> Bytes = AuthorLODImageBytes(*this, NumLODs, 2u);
	if (Bytes.IsEmpty())
	{
		return false;
	}
	// The image's from here on.
	FHeldByteSource* Held = new FHeldByteSource(Bytes);
	const TSharedPtr<FDNA3Image> Streamed = LoadStreamed(Bytes, TUniquePtr<FDNA3ByteSource>(Held)).Image;
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedStreamed = Streamed.IsValid() ? Streamed->TryLockToFetch() : FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	if (!TestTrue(TEXT("the manifest loads as two fragments"), Streamed.IsValid() && LockedStreamed->GetDNA().fragments().size() == 2u))
	{
		return false;
	}
	const TArray<FUnitState> Before = UnitsOf(LockedStreamed);
	// The last unit, and with it the last read of a fetch of every unit, is the second fragment's.
	const n2io::FragmentId Second = Before.Num() > 0 ? Before.Last().FragmentId : 0;
	int32 NumOfTheSecond = 0;
	for (const FUnitState& Unit : Before)
	{
		NumOfTheSecond += Unit.FragmentId == Second ? 1 : 0;
	}
	if (!TestTrue(TEXT("each fragment names units"), NumOfTheSecond > 0 && NumOfTheSecond < Before.Num()))
	{
		return false;
	}

	const UE::Tasks::FTaskEvent Failing = IssueFetch(LockedStreamed, nullptr);
	TestTrue(TEXT("one fetch issues the reads of both fragments behind one flush"), !Failing.IsCompleted() && Held->NumHeld() == Before.Num() && Held->NumFlushes == 1);
	const int32 LastRead = Before.Num() - 1;
	Held->Release([LastRead](int32 Index) { return Index == LastRead ? EStatus::Failed : EStatus::Done; }, LastRead);
	const bool bPendingAheadOfTheLast = !Failing.IsCompleted();
	Held->Release([](int32) { return EStatus::Failed; });
	const EStatus FailingCommitted = Failing.IsCompleted() ? LockedStreamed.Commit() : EStatus::Done;
	const TArray<FUnitState> AfterFailing = UnitsOf(LockedStreamed);
	int32 NumAbsentOfTheSecond = 0;
	for (const FUnitState& Unit : AfterFailing)
	{
		NumAbsentOfTheSecond += Unit.FragmentId == Second && Unit.Status == n2io::UnitStatus::Unfetched ? 1 : 0;
	}
	TestTrue(TEXT("the fetch lands with its last read alone; that read of the second fragment failed: the fetch is Failed and that unit alone is absent"),
		bPendingAheadOfTheLast && FailingCommitted == EStatus::Failed && NumWithStatus(AfterFailing, n2io::UnitStatus::Unfetched) == 1 && NumAbsentOfTheSecond == 1);
	const UE::Tasks::FTaskEvent Last = IssueFetch(LockedStreamed, nullptr);
	TestTrue(TEXT("the next fetch asks for the absent unit alone"), Held->NumHeld() == 1);
	Held->Release([](int32) { return EStatus::Done; });
	TestTrue(TEXT("and leaves the image whole and valid"), Last.IsCompleted() && LockedStreamed.Commit() == EStatus::Done && IsWholeAndValid(LockedStreamed));

	const TSharedPtr<FDNA3Image> Whole = FDNA3ImageTestSeam::Load(TArray<uint8>(Bytes)).Image;
	const TSharedPtr<FDNA3ImageBulkData> StoredLayout = Whole.IsValid() ? FDNA3ImageBulkData::Create(*Whole) : nullptr;
	if (!TestTrue(TEXT("the stored layout of the image is created"), StoredLayout.IsValid()))
	{
		return false;
	}
	TOptional<TArray<uint8>> PutTogether;
	TestTrue(TEXT("into one payload a LOD of the fragment with the most, which put together with the inline data are the image"),
		StoredLayout->GetNumPayloads() == static_cast<int32>(NumLODs + 1) && (PutTogether = FDNA3AssetTestSeam::ReadWhole(StoredLayout.ToSharedRef())).IsSet() && *PutTogether == Bytes);
	const TSharedPtr<FDNA3Image> FromTheStoredLayout = FDNA3ImageTestSeam::Load(StoredLayout->GetFirstInlineRange(), MakeUnique<FDNA3BulkByteSource>(StoredLayout.ToSharedRef())).Image;
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Fetching = FromTheStoredLayout.IsValid() ? FromTheStoredLayout->TryLockToFetch() : FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	const bool bFetched = Fetching.IsValid() && FetchesDone(Fetching, nullptr);
	Fetching = FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> LockedFromTheStoredLayout = bFetched ? FromTheStoredLayout->TryLock() : FDNA3ImageLock<UE::DNA3Module::FFixedResidency>();
	TestTrue(TEXT("streamed from the stored layout, one fetch leaves both fragments whole and valid"),
		bFetched && UnitsOf(LockedFromTheStoredLayout).Num() == Before.Num() && IsWholeAndValid(LockedFromTheStoredLayout));
	return true;
}


// A fetch hands back the reads it asked its byte source for, one a unit: over a package's payload on disk, the units it
// made resident and the bytes the source then read or copied for them; a fetch with every unit resident asks none, and a
// whole image's fetch none.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImageAFetchHandsBackTheReadsItAsked,
	"RigLogic5.DNA3.Image.AFetchHandsBackTheReadsItAskedItsByteSourceForOneAUnit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImageAFetchHandsBackTheReadsItAsked::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::StreamedImageTests;

	const FAuthoredRig Rig = AuthorRig(*this, 2u);
	if (!Rig.Image.IsValid())
	{
		return false;
	}
	const TArray<uint8> Bytes(Rig.Image->GetBytes());
	const FStreamInEditor KeepsTheBulkData;
	FStoredAsset Stored;
	if (!Stored.Store(*this, TEXT("FetchHandsBack"), Bytes, [](UDNA3Asset&) {}, [](TArrayView<uint8>) {}))
	{
		return false;
	}
	const TSharedRef<const FDNA3ImageBulkData> BulkData = FDNA3AssetTestSeam::GetBulkData(*Stored.Asset);
	const TSharedPtr<FDNA3Image> Streamed = FDNA3ImageTestSeam::Load(BulkData->GetFirstInlineRange(), MakeUnique<FDNA3BulkByteSource>(BulkData)).Image;
	if (!TestTrue(TEXT("the stored asset's image loads streamed from its package"), Streamed.IsValid()))
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Streamed->TryLockToFetch();
	const int32 ReadyAhead = NumWithStatus(UnitsOf(Locked), n2io::UnitStatus::Ready);
	UE::Tasks::FTaskEvent OnFetched(UE_SOURCE_LOCATION);
	const FDNA3IssuedReads Issued = Locked.ExpectFetch(OnFetched).Fetch(nullptr, OnFetched);
	const bool bFetched = WaitForFetch(OnFetched) && Locked.Commit() == n2io::ReadResult::Status::Done;
	const int32 ReadyBehind = bFetched ? NumWithStatus(UnitsOf(Locked), n2io::UnitStatus::Ready) : 0;
	const FDNA3ReadCount Record = FDNA3ImageTestSeam::GetReadCount(*Streamed);
	TestTrue(*FString::Printf(TEXT("a whole fetch hands back one read a unit it made resident and the bytes the source read or copied for them (%u units, %llu bytes)"), Issued.NumUnits, Issued.NumBytes),
		bFetched && Issued.NumUnits > 0u && Issued.NumUnits == static_cast<uint32>(ReadyBehind - ReadyAhead) && Issued.NumBytes == Record.NumBytesRead + Record.NumBytesCopied
		&& Record.Issued.NumUnits == Issued.NumUnits && Record.Issued.NumBytes == Issued.NumBytes);
	UE::Tasks::FTaskEvent OnRefetched(UE_SOURCE_LOCATION);
	const FDNA3IssuedReads Reissued = Locked.ExpectFetch(OnRefetched).Fetch(nullptr, OnRefetched);
	TestTrue(TEXT("a fetch with every unit resident asks the source for no read"),
		WaitForFetch(OnRefetched) && Locked.Commit() == n2io::ReadResult::Status::Done && Reissued.NumUnits == 0u && Reissued.NumBytes == 0u);
	Locked = FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	const TSharedPtr<FDNA3Image> Whole = FDNA3ImageTestSeam::Load(TArray<uint8>(Bytes)).Image;
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> LockedWhole = Whole.IsValid() ? Whole->TryLockToFetch() : FDNA3ImageLock<UE::DNA3Module::FMutableResidency>();
	UE::Tasks::FTaskEvent OnWholeFetched(UE_SOURCE_LOCATION);
	const FDNA3IssuedReads OfTheWhole = LockedWhole.IsValid() ? LockedWhole.ExpectFetch(OnWholeFetched).Fetch(nullptr, OnWholeFetched) : FDNA3IssuedReads{1u, 1u};
	TestTrue(TEXT("a whole image's fetch asks for no read"), OfTheWhole.NumUnits == 0u && OfTheWhole.NumBytes == 0u);
	return true;
}

#endif
