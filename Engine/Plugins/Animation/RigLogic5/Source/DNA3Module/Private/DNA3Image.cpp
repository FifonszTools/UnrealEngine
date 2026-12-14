// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3Image.h"

#include "DNA3ByteSource.h"
#include "DNA3ImageTestSeam.h"
#include "DNA3ImportReport.h"
#include "DNA3Module.h"

#if WITH_EDITOR
#include <dna3algo/Validation.h>
#endif

#include <dna3/Filters.h>
#include <dna3/Fragment.h>
#include <n2io/Manifest.h>
#include <n2io/Unit.h>

#include <cstddef>
#include <cstdint>

void FDNA3FetchRequest::OnFragmentFetched(void* UserData, n2io::ReadResult Result)
{
	static_cast<FDNA3FetchRequest*>(UserData)->OnFragmentCompleted(Result.status);
}

void FDNA3FetchRequest::OnFragmentCompleted(n2io::ReadResult::Status Answer)
{
	if (Answer != n2io::ReadResult::Status::Done && Status == n2io::ReadResult::Status::Done)
	{
		Status = Answer;
	}
	--NumPending;
}

TArray<uint8> UE::DNA3Module::BytesOf(trio::MemoryStream& Stream)
{
	const std::size_t Size = Stream.mappedSize();
	TArray<uint8> Bytes;
	if (Size > static_cast<std::size_t>(MAX_int32))
	{
		return Bytes;
	}
	Bytes.SetNumUninitialized(static_cast<int32>(Size));
	if (Size > 0)
	{
		FMemory::Memcpy(Bytes.GetData(), Stream.mappedData(), Size);
	}
	return Bytes;
}

TValueOrError<TSharedRef<FDNA3Image>, dna3::Result> FDNA3Image::Load(TArray<uint8>&& InBytes, const TSharedPtr<FDNA3MemoryResources>& InMemoryResources)
{
	if (!InMemoryResources.IsValid())
	{
		return MakeError(dna3::Result(dna3::Status::LoadFailed, 0));
	}
	const TSharedRef<FDNA3Image> Image = MakeShareable(new FDNA3Image(InMemoryResources.ToSharedRef()));
	Image->Bytes = MoveTemp(InBytes);
	Image->DNA = pma::makeScoped<dna3::DNA>(InMemoryResources->Get(EDNA3MemoryCategory::Image));
	const dna3::Result Result = Image->DNA->load(reinterpret_cast<const char*>(Image->Bytes.GetData()), static_cast<std::size_t>(Image->Bytes.Num()));
	if (!Result)
	{
		return MakeError(Result);
	}
	return MakeValue(Image);
}

#if WITH_EDITOR
namespace UE::DNA3Module::Private
{
	static FString Describe(const FDNA3Issue& Issue)
	{
		return FString::Printf(TEXT("[%s] %s fragment=%lld lod=%lld unit=%s unitId=%lld field=%s object=(type=%d ordinal=%lld) reference=(type=%d ordinal=%lld) index=%lld subIndex=%lld measure=%g"),
			Issue.Severity == EDNA3IssueSeverity::Error ? TEXT("Error") : TEXT("Warning"),
			*Issue.Code.ToString(),
			Issue.FragmentId,
			Issue.LOD,
			Issue.Unit.IsNone() ? TEXT("-") : *Issue.Unit.ToString(),
			Issue.UnitId,
			Issue.Field.IsNone() ? TEXT("-") : *Issue.Field.ToString(),
			Issue.ObjectType,
			Issue.ObjectOrdinal,
			Issue.ReferenceType,
			Issue.ReferenceOrdinal,
			Issue.Index,
			Issue.SubIndex,
			Issue.Measure);
	}

	static FDNA3Issue IssueOf(const dna3algo::Issue& Found)
	{
		FDNA3Issue Issue;
		Issue.Severity = Found.severity == dna3algo::Severity::Error ? EDNA3IssueSeverity::Error : EDNA3IssueSeverity::Warning;
		Issue.Code = FName(UTF8_TO_TCHAR(dna3algo::issueCodeName(Found.code)));
		Issue.CodeNumber = static_cast<int32>(Found.code);
		Issue.AssetId = static_cast<int64>(Found.assetId);
		Issue.FragmentId = static_cast<int64>(Found.fragmentId);
		Issue.LOD = static_cast<int64>(Found.lod);
		Issue.Unit = Found.unit != nullptr ? FName(UTF8_TO_TCHAR(Found.unit)) : FName();
		Issue.UnitId = static_cast<int64>(Found.unitId);
		Issue.Field = Found.field != nullptr ? FName(UTF8_TO_TCHAR(Found.field)) : FName();
		Issue.ObjectType = static_cast<int32>(Found.object.objectType().value);
		Issue.ObjectOrdinal = static_cast<int64>(Found.object.ordinal());
		Issue.ReferenceType = static_cast<int32>(Found.reference.objectType().value);
		Issue.ReferenceOrdinal = static_cast<int64>(Found.reference.ordinal());
		Issue.Index = static_cast<int64>(Found.index);
		Issue.SubIndex = static_cast<int64>(Found.subIndex);
		Issue.Measure = static_cast<double>(Found.measure);
		Issue.Message = Describe(Issue);
		return Issue;
	}

	static FDNA3IssueStats StatsOf(uint32 Code, EDNA3IssueSeverity Severity, int32 NumIssues)
	{
		FDNA3IssueStats Stats;
		Stats.Code = FName(UTF8_TO_TCHAR(dna3algo::issueCodeName(static_cast<dna3algo::IssueCode>(Code))));
		Stats.CodeNumber = static_cast<int32>(Code);
		Stats.Severity = Severity;
		Stats.NumIssues = NumIssues;
		return Stats;
	}
}

FDNA3ImportReport FDNA3LockedImage::ValidateForImport(dna3::ValidationTier Tiers, bool bSemantic, int32 MaxNumIssues) const
{
	using namespace UE::DNA3Module::Private;

	check(Image.IsValid());
	FDNA3ImportReport Report;
	const dna3::Result Structural = Validate(bSemantic ? Tiers | dna3::ValidationTier::Structural : Tiers);
	if (!Structural)
	{
		Report.Refusal = EDNA3ImportRefusal::Structural;
		Report.Verdict = UTF8_TO_TCHAR(dna3::statusName(Structural.status));
		return Report;
	}
	if (!bSemantic)
	{
		return Report;
	}
	pma::MemoryResource* MemRes = Image->MemoryResources->Get(EDNA3MemoryCategory::Scratch);
	dna3algo::CollectingIssueSink Sink{MemRes};
	const dna3algo::Result Semantic = dna3algo::validate(GetDNA(), nullptr, nullptr, &Sink, MemRes);
	TMap<uint32, int32> Errors;
	TMap<uint32, int32> Warnings;
	TArray<FDNA3Issue> Kept;
	for (const dna3algo::Issue& Found : Sink.issues())
	{
		const FDNA3Issue Issue = IssueOf(Found);
		UE_LOGF(LogDNA3, Verbose, "the image: %ls", *Issue.Message);
		const bool bError = Issue.Severity == EDNA3IssueSeverity::Error;
		if (bError && Report.FirstError.IsEmpty())
		{
			Report.FirstError = Issue.Message;
		}
		++(bError ? Errors : Warnings).FindOrAdd(static_cast<uint32>(Found.code));
		if (bError && Report.Issues.Num() < MaxNumIssues)
		{
			Report.Issues.Add(Issue);
		}
		else if (!bError && Kept.Num() < MaxNumIssues)
		{
			Kept.Add(Issue);
		}
	}
	for (const TPair<uint32, int32>& Code : Errors)
	{
		Report.IssueStats.Add(StatsOf(Code.Key, EDNA3IssueSeverity::Error, Code.Value));
	}
	for (const TPair<uint32, int32>& Code : Warnings)
	{
		Report.IssueStats.Add(StatsOf(Code.Key, EDNA3IssueSeverity::Warning, Code.Value));
	}
	Report.NumErrors = static_cast<int32>(Sink.numErrors());
	Report.NumWarnings = static_cast<int32>(Sink.numWarnings());
	// Errors first: the warnings fill what the errors leave of MaxNumIssues.
	Report.Issues.Append(Kept.GetData(), FMath::Min(Kept.Num(), FMath::Max(0, MaxNumIssues - Report.Issues.Num())));
	Report.bIssuesTruncated = Report.Issues.Num() < Report.NumErrors + Report.NumWarnings;
	if (!Semantic)
	{
		Report.Refusal = EDNA3ImportRefusal::Semantic;
		Report.Verdict = UTF8_TO_TCHAR(dna3algo::statusName(Semantic.status));
	}
	return Report;
}

FDNA3ImportedImage FDNA3Image::Import(TArray<uint8>&& InBytes, dna3::ValidationTier Tiers, bool bSemantic, int32 MaxNumIssues)
{
	FDNA3ImportedImage Imported;
	TValueOrError<TSharedRef<FDNA3Image>, dna3::Result> Loaded = Load(MoveTemp(InBytes), FDNA3Module::Get().GetMemoryResources());
	if (Loaded.HasError())
	{
		Imported.Report.Refusal = EDNA3ImportRefusal::Load;
		Imported.Report.Verdict = UTF8_TO_TCHAR(dna3::statusName(Loaded.GetError().status));
		return Imported;
	}
	const TSharedRef<FDNA3Image> Image = Loaded.StealValue();
	Imported.Report = Image->TryLock().ValidateForImport(Tiers, bSemantic, MaxNumIssues);
	if (Imported.Report.Refusal == EDNA3ImportRefusal::None)
	{
		Imported.Image = Image;
	}
	return Imported;
}
#endif

TValueOrError<TSharedRef<FDNA3Image>, dna3::Result> FDNA3Image::Load(TConstArrayView<uint8> Manifest, TUniquePtr<FDNA3ByteSource>&& InSource, const TSharedPtr<FDNA3MemoryResources>& InMemoryResources)
{
	if (!InSource.IsValid() || !InMemoryResources.IsValid())
	{
		return MakeError(dna3::Result(dna3::Status::LoadFailed, 0));
	}
	const TSharedRef<FDNA3Image> Image = MakeShareable(new FDNA3Image(InMemoryResources.ToSharedRef()));
	Image->Source = MoveTemp(InSource);
	Image->DNA = pma::makeScoped<dna3::DNA>(InMemoryResources->Get(EDNA3MemoryCategory::Image));
	// The library reads the manifest where it lies, for the call alone, and refuses one that is not aligned as its
	// header is: an array's allocation is, and the copy stands until the load returns.
	static_assert(alignof(n2io::ImageHeader) <= MIN_ALIGNMENT, "an array's allocation aligns the image header");
	const TArray<uint8> Aligned(Manifest);
	// Under the no-op mutex: the library holds no state tied to a thread, so its one reader may change threads across a
	// hand-over that orders the two - a streamed image's one locked image moved to a task and back - and nothing else
	// touches the image meanwhile.
	const dna3::Result Result = Image->DNA->load(reinterpret_cast<const char*>(Aligned.GetData()), static_cast<std::size_t>(Aligned.Num()), Image->Source.Get(), nullptr, n2io::Mutex{});
	if (!Result)
	{
		return MakeError(Result);
	}
	return MakeValue(Image);
}

FDNA3Image::FDNA3Image(const TSharedRef<FDNA3MemoryResources>& InMemoryResources)
	: MemoryResources(InMemoryResources)
{
}

FDNA3Image::~FDNA3Image()
{
	if (!Source.IsValid())
	{
		return;
	}
	// UE_LOGF_REF: ensureMsgf holds a function-local static record.
	if (Landed.IsSet() && !Landed->IsCompleted())
	{
		UE_LOGF_REF(LogDNA3, Error, "a streamed DNA3 image ends with a fetch in flight: its reads are cancelled and waited for");
		Source->Cancel();
		Landed->Wait();
	}
	// No fragment ends with an answer of its fetch outstanding.
	AnswerTheLandedReads();
}

bool FDNA3Image::TryHold() const
{
	if (!IsStreamed())
	{
		return true;
	}
	check(IsInGameThread());
	if (IsLocked())
	{
		return false;
	}
	Held.Emplace(UE_SOURCE_LOCATION);
	return true;
}

FDNA3LockedImage FDNA3Image::TryLock() const
{
	return TryHold() ? FDNA3LockedImage(AsShared()) : FDNA3LockedImage();
}

FDNA3FetchLock FDNA3Image::TryLockToFetch()
{
	if (IsStreamed() && !IsLocked())
	{
		// A fetch whose locked image ended first is answered here, on the game thread, which owns the image while none stands.
		AnswerTheLandedReads();
	}
	return TryHold() ? FDNA3FetchLock(AsShared()) : FDNA3FetchLock();
}

TConstArrayView<uint8> FDNA3Image::GetBytes() const
{
	return Bytes;
}

bool FDNA3Image::IsStreamed() const
{
	return Source.IsValid();
}

bool FDNA3Image::HoldsEveryRigUnit() const
{
	return bHoldsEveryRigUnit;
}

void FDNA3Image::SetResidentSize(uint64 NumBytes)
{
	check(IsInGameThread());
	ResidentSize = NumBytes;
}

uint64 FDNA3Image::GetResidentSize() const
{
	return ResidentSize;
}

FDNA3LockedImage::FDNA3LockedImage() = default;

FDNA3LockedImage::FDNA3LockedImage(TSharedRef<const FDNA3Image>&& InImage)
	: Image(MoveTemp(InImage))
{
}

FDNA3LockedImage::FDNA3LockedImage(FDNA3LockedImage&& Other)
	: Image(MoveTemp(Other.Image))
{
}

FDNA3LockedImage& FDNA3LockedImage::operator=(FDNA3LockedImage&& Other)
{
	if (this != &Other)
	{
		End();
		Image = MoveTemp(Other.Image);
	}
	return *this;
}

FDNA3LockedImage::~FDNA3LockedImage()
{
	End();
}

void FDNA3LockedImage::End()
{
	if (Image.IsValid())
	{
		if (Image->IsStreamed())
		{
			// Triggered through a handle of its own: the next TryLock may replace the image's ahead of the trigger's return.
			UE::Tasks::FTaskEvent Ended = Image->Held.GetValue();
			Ended.Trigger();
		}
		Image.Reset();
	}
}

bool FDNA3LockedImage::IsValid() const
{
	return Image.IsValid();
}

bool FDNA3LockedImage::IsStreamed() const
{
	check(Image.IsValid());
	return Image->IsStreamed();
}

bool FDNA3LockedImage::HoldsEveryRigUnit() const
{
	check(Image.IsValid());
	return Image->HoldsEveryRigUnit();
}

const dna3::DNA& FDNA3LockedImage::GetDNA() const
{
	check(Image.IsValid());
	return *Image->DNA;
}

const FDNA3Image& FDNA3LockedImage::GetImage() const
{
	check(Image.IsValid());
	return *Image;
}

TArray<uint32> FDNA3LockedImage::GetCompositionAssetIds(n2io::PersistentId InComposition) const
{
	check(Image.IsValid());
	TArray<uint32> AssetIds;
	// The null id, no composition, is held by none: the fragment its asset and fragment ids name may exist.
	const dna3::Fragment* Holder = InComposition == n2io::PersistentId() ? nullptr : Image->DNA->find(InComposition.assetId(), InComposition.fragmentId());
	if (Holder == nullptr)
	{
		return AssetIds;
	}
	// A filter over a fragment that does not hold the composition keeps no asset, that fragment's own included. With no
	// inner it reads no context: asked bare.
	const dna3::filters::CompositionFilter Members(*Holder, InComposition, nullptr, Image->MemoryResources->Get(EDNA3MemoryCategory::Scratch));
	const auto IsNamed = [&Members](const dna3::Fragment& Fragment)
	{
		return Members.isUnitRangeNeeded(n2io::UnitRangeQuery(dna3::units::fragmentMetadata, n2io::VersionType(), n2io::UnitId(), n2io::UnitId(), Fragment.assetId(), Fragment.fragmentId()), nullptr);
	};
	if (IsNamed(*Holder))
	{
		AssetIds.Add(Holder->assetId());
		for (const dna3::Fragment* Fragment : Image->DNA->fragments())
		{
			if (IsNamed(*Fragment))
			{
				AssetIds.AddUnique(Fragment->assetId());
			}
		}
	}
	return AssetIds;
}

dna3::Result FDNA3LockedImage::Validate(dna3::ValidationTier Tiers, const n2io::ImageFilter* Filter) const
{
	check(Image.IsValid());
	return Image->DNA->validate(Tiers, Filter);
}

namespace UE::DNA3Module::Private
{
	// Whether every unit visited that is not Ready lies in bytes Source holds.
	class FUnitsHeldBy final : public n2io::Enumerator
	{
	public:
		explicit FUnitsHeldBy(const FDNA3ByteSource& InSource)
			: Source(InSource)
		{
		}

		virtual bool visit(n2io::Unit Unit) override
		{
			bHeld = bHeld && (Unit.status() == n2io::UnitStatus::Ready || Source.HoldsBytes(static_cast<std::uint64_t>(Unit.streamOffset()), static_cast<std::uint64_t>(Unit.size())));
			return true;
		}

		bool IsHeld() const
		{
			return bHeld;
		}

	private:
		const FDNA3ByteSource& Source;
		bool bHeld = true;
	};
}

bool FDNA3LockedImage::HoldsBytesOf(const n2io::ImageFilter* Filter) const
{
	check(Image.IsValid());
	if (!Image->Source.IsValid())
	{
		return true;
	}
	UE::DNA3Module::Private::FUnitsHeldBy Held(*Image->Source);
	for (const dna3::Fragment* Fragment : Image->DNA->fragments())
	{
		if (!Fragment->enumerate(&Held, Filter))
		{
			return false;
		}
	}
	return Held.IsHeld();
}

const TSharedRef<FDNA3MemoryResources>& FDNA3LockedImage::GetMemoryResources() const
{
	check(Image.IsValid());
	return Image->MemoryResources;
}

FDNA3FetchLock::FDNA3FetchLock(TSharedRef<FDNA3Image>&& InImage)
	: FDNA3LockedImage(TSharedRef<const FDNA3Image>(MoveTemp(InImage)))
{
}

FDNA3Image& FDNA3FetchLock::GetFetchedImage()
{
	// Constructed from a changeable image alone, so the cast restores what TryLockToFetch handed over; the base holds the
	// one reference, its reads const.
	return const_cast<FDNA3Image&>(GetImage());
}

FDNA3FetchLock& FDNA3FetchLock::ExpectFetch(UE::Tasks::FTaskEvent OnFetched)
{
	check(IsInGameThread() && IsValid());
	FDNA3Image& Fetched = GetFetchedImage();
	if (Fetched.IsStreamed() && !Fetched.HasFetchInFlight())
	{
		Fetched.Landed.Emplace(MoveTemp(OnFetched));
	}
	return *this;
}

FDNA3IssuedReads FDNA3FetchLock::Fetch(const n2io::ImageFilter* Filter, UE::Tasks::FTaskEvent OnFetched)
{
	check(IsValid());
	FDNA3Image& Fetched = GetFetchedImage();
	if (!Fetched.Source.IsValid())
	{
		OnFetched.Trigger();
		return FDNA3IssuedReads();
	}
	// The one before is answered first: a request's answers find it alone. One not landed refuses this one, in every
	// build: its fragments still answer the request it holds. Landed is read here, written by the game thread ahead of
	// the hand-off that ordered it before this call, and by no thread while the locked image stands.
	Fetched.AnswerTheLandedReads();
	if (!ensure(!Fetched.Request.IsValid() && Fetched.Landed.IsSet() && Fetched.Landed.GetValue() == OnFetched))
	{
		OnFetched.Trigger();
		return FDNA3IssuedReads();
	}
	Fetched.Request = MakeUnique<FDNA3FetchRequest>();
	FDNA3FetchRequest* Request = Fetched.Request.Get();
	if (OnFetched.IsCompleted())
	{
		Request->Status = n2io::ReadResult::Status::Failed;
		return FDNA3IssuedReads();
	}
	const FDNA3IssuedReads Ahead = Fetched.Source->GetIssuedReads();
	const av::ArrayView<dna3::Fragment*> Fragments = Fetched.DNA->fragments();
	// One more than the fragments' answers: none given inside a fetch completes the request ahead of the last fragment's.
	Request->NumPending = static_cast<int32>(Fragments.size()) + 1;
	for (dna3::Fragment* Fragment : Fragments)
	{
		// The callback fires for Issued alone: every other answer is the fragment's here.
		switch (Fragment->fetch(Filter, &FDNA3FetchRequest::OnFragmentFetched, Request, n2io::CancelToken()))
		{
		case n2io::FetchStatus::Issued:
			break;
		case n2io::FetchStatus::Ready:
			Request->OnFragmentCompleted(n2io::ReadResult::Status::Done);
			break;
		case n2io::FetchStatus::Pending:
			// Reads in flight under an earlier fetch: none can stand, as a Fetch behind one not landed is refused above
			// and nothing else fetches the image. Failed: the residency's retry asks again once they have landed.
			ensure(false);
			Request->OnFragmentCompleted(n2io::ReadResult::Status::Failed);
			break;
		case n2io::FetchStatus::Refused:
			Request->OnFragmentCompleted(n2io::ReadResult::Status::Failed);
			break;
		}
	}
	// Ahead of the Flush, which issues the reads held back and asks for none.
	const FDNA3IssuedReads Behind = Fetched.Source->GetIssuedReads();
	Fetched.Source->Flush(MoveTemp(OnFetched));
	Request->OnFragmentCompleted(n2io::ReadResult::Status::Done);
	return FDNA3IssuedReads{Behind.NumUnits - Ahead.NumUnits, Behind.NumBytes - Ahead.NumBytes};
}

n2io::ReadResult::Status FDNA3FetchLock::Commit()
{
	check(IsValid());
	return GetFetchedImage().AnswerTheLandedReads();
}

uint32 FDNA3FetchLock::Unload(const n2io::ImageFilter* Filter)
{
	check(IsValid());
	FDNA3Image& Fetched = GetFetchedImage();
	if (IsInGameThread())
	{
		Fetched.ForTestRecord([](FDNA3ImageTestRecord& Record) { ++Record.NumUnloadsOnTheGameThread; });
	}
	uint32 NumUnloaded = 0;
	if (Fetched.Source.IsValid())
	{
		for (dna3::Fragment* Fragment : Fetched.DNA->fragments())
		{
			NumUnloaded += static_cast<uint32>(Fragment->evict(Filter).data);
		}
	}
	return NumUnloaded;
}

bool FDNA3Image::HasFetchInFlight() const
{
	check(IsInGameThread());
	return Landed.IsSet() && !Landed->IsCompleted();
}

void FDNA3Image::WaitForFetch() const
{
	check(IsInGameThread());
	if (Landed.IsSet())
	{
		Landed->Wait();
	}
}

void FDNA3Image::CancelFetch() const
{
	check(IsInGameThread());
	// With no locked image standing the game thread owns the image, its source among it.
	if (Source.IsValid() && !IsHeld() && HasFetchInFlight())
	{
		Source->Cancel();
	}
}

bool FDNA3Image::IsLocked() const
{
	check(IsInGameThread());
	return IsHeld() || HasFetchInFlight();
}

bool FDNA3Image::IsHeld() const
{
	check(IsInGameThread());
	return Held.IsSet() && !Held->IsCompleted();
}

n2io::ReadResult::Status FDNA3Image::AnswerTheLandedReads()
{
	if (!Request.IsValid())
	{
		return n2io::ReadResult::Status::Done;
	}
	Source->Advance();
	if (Request->NumPending > 0)
	{
		// Its reads have not all landed: no answer stands yet.
		return n2io::ReadResult::Status::Failed;
	}
	const n2io::ReadResult::Status Status = Request->Status;
	Request.Reset();
	return Status;
}

#if WITH_DEV_AUTOMATION_TESTS
const TSharedRef<FDNA3MemoryResources>& FDNA3ImageTestSeam::GetMemoryResources()
{
	return FDNA3Module::Get().GetMemoryResources();
}

const n2io::ImageFilter& FDNA3ImageTestSeam::GetInlineUnits()
{
	return FDNA3Module::Get().GetInlineUnits();
}

FDNA3ImageTestSeam::FImageResult FDNA3ImageTestSeam::ResultOf(TValueOrError<TSharedRef<FDNA3Image>, dna3::Result>&& Loaded)
{
	if (Loaded.HasError())
	{
		return FImageResult{nullptr, Loaded.GetError()};
	}
	return FImageResult{Loaded.StealValue(), dna3::Result(dna3::Status::Ok, 0)};
}

FDNA3ImageTestSeam::FImageResult FDNA3ImageTestSeam::Load(TConstArrayView<uint8> Manifest, TUniquePtr<FDNA3ByteSource>&& Source, const TSharedPtr<FDNA3MemoryResources>& MemoryResources)
{
	return ResultOf(FDNA3Image::Load(Manifest, MoveTemp(Source), MemoryResources.IsValid() ? MemoryResources : TSharedPtr<FDNA3MemoryResources>(GetMemoryResources())));
}

uint32 FDNA3ImageTestSeam::GetNumUnloadsOnTheGameThread(const FDNA3Image& Image)
{
	return Image.TestRecord.NumUnloadsOnTheGameThread;
}

FDNA3ReadCount FDNA3ImageTestSeam::GetReadCount(const FDNA3Image& Image)
{
	return Image.Source.IsValid() ? Image.Source->TestRecord : FDNA3ReadCount();
}

bool FDNA3ImageTestSeam::IsInlineUnit(uint32 UnitType)
{
	return GetInlineUnits().isUnitRangeNeeded(n2io::UnitRangeQuery(UnitType, n2io::VersionType(), n2io::UnitId(), n2io::UnitId(), n2io::AssetId(), n2io::FragmentId()), nullptr);
}

FDNA3ImageTestSeam::FImageResult FDNA3ImageTestSeam::LoadWithNoResources(TConstArrayView<uint8> Manifest, TUniquePtr<FDNA3ByteSource>&& Source)
{
	return ResultOf(FDNA3Image::Load(Manifest, MoveTemp(Source), nullptr));
}

FDNA3ImageTestSeam::FImageResult FDNA3ImageTestSeam::LoadWithNoResources(TArray<uint8>&& Bytes)
{
	return ResultOf(FDNA3Image::Load(MoveTemp(Bytes), nullptr));
}

FDNA3ImageTestSeam::FImageResult FDNA3ImageTestSeam::Load(TArray<uint8>&& Bytes, const TSharedPtr<FDNA3MemoryResources>& MemoryResources)
{
	return ResultOf(FDNA3Image::Load(MoveTemp(Bytes), MemoryResources.IsValid() ? MemoryResources : TSharedPtr<FDNA3MemoryResources>(GetMemoryResources())));
}

bool FDNA3ImageTestSeam::TriggerTheLastFetch(FDNA3Image& Image)
{
	if (!Image.Landed.IsSet())
	{
		return false;
	}
	Image.Landed->Trigger();
	return true;
}
#endif
