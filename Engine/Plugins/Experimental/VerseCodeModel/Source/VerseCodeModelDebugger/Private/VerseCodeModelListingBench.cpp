// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelListingBench.h"

#include "Api/VerseCodeModelListing.h"
#include "Api/VerseCodeModelQuery.h"
#include "Containers/Ticker.h"
#include "Containers/VersePath.h"
#include "CoreGlobals.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Types/VerseCodeModelListingRequest.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseProjectPaths.h"

namespace UE::VerseCodeModelDebugger
{

namespace ListingBenchPrivate
{

/** Choice: the editor is left this long once the model has a program, for its start-up work to end. */
static constexpr double SettleSeconds = 20.0;

/** Choice: the frames between two cases, timed as what a frame costs with no listing reading. */
static constexpr double PauseSeconds = 1.0;

struct FCase
{
	const TCHAR* Name = TEXT("");
	FVerseCodeModelListingRequest Request;
};

struct FBench
{
	TArray<FCase> Cases;

	int32 CaseIndex = 0;

	TUniquePtr<FVerseCodeModelListing> Listing;

	FTSTicker::FDelegateHandle TickerHandle;

	bool bQuit = false;

	bool bReading = false;

	/** When the phase under way started: the wait for a program, the settling, a case's read or the pause after it. */
	double PhaseStartSeconds = 0.0;

	uint64 PhaseStartFrame = 0;

	bool bHasProgram = false;

	bool bSettled = false;

	bool Tick();
};

static TSharedPtr<FBench> Bench;

static void AddCases(FBench& InBench)
{
	const EVerseCodeModelListingKinds AllKinds = EVerseCodeModelListingKinds::Module | EVerseCodeModelListingKinds::Class
		| EVerseCodeModelListingKinds::Struct | EVerseCodeModelListingKinds::Interface;

	// As the type picker asks while the user types: every path, by name.
	for (const TCHAR* Text : { TEXT("chair"), TEXT("dog"), TEXT("col"), TEXT("collision"), TEXT("alpha"), TEXT("chair") })
	{
		FCase& Case = InBench.Cases.AddDefaulted_GetRef();
		Case.Name = TEXT("as the type picker");
		Case.Request.Kinds = EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Interface;
		Case.Request.Sort = EVerseCodeModelListingSort::Name;
		Case.Request.TextFilter = Text;
		Case.Request.TextMatch = EVerseCodeModelListingTextMatch::Name;
		Case.Request.FirstRowNum = 1;
	}

	// As the path picker asks: the project's paths, by path.
	for (const TCHAR* Text : { TEXT(""), TEXT("bird"), TEXT("chair"), TEXT(""), TEXT("sofa") })
	{
		FCase& Case = InBench.Cases.AddDefaulted_GetRef();
		Case.Name = TEXT("as the path picker");
		Case.Request.Kinds = AllKinds;
		Case.Request.RootVersePaths = ::VerseCodeModelDebugger::GetProjectRootVersePaths();
		Case.Request.Sort = EVerseCodeModelListingSort::VersePath;
		Case.Request.TextFilter = Text;
		Case.Request.FirstRowNum = 1;
	}
}

bool FBench::Tick()
{
	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return true;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();
	const double NowSeconds = FPlatformTime::Seconds();

	if (!bHasProgram)
	{
		if (CodeModel.GetState() != EVerseCodeModelState::Available || CodeModel.Query().GetClassVersePathsSlotNum() == 0)
		{
			return true;
		}

		bHasProgram = true;
		PhaseStartSeconds = NowSeconds;
		UE_LOGF(LogVerseCodeModelDebugger, Log, "Listing bench: the model has a program of %d class slot(s); settling for %.0f s.",
			CodeModel.Query().GetClassVersePathsSlotNum(), SettleSeconds);
		return true;
	}

	if (!bSettled)
	{
		if (NowSeconds - PhaseStartSeconds < SettleSeconds)
		{
			return true;
		}

		bSettled = true;
		PhaseStartSeconds = NowSeconds;
		PhaseStartFrame = GFrameCounter;
		AddCases(*this);
		return true;
	}

	if (bReading)
	{
		if (Listing->GetState() != EVerseCodeModelListingState::Ready)
		{
			return true;
		}

		const double Seconds = NowSeconds - PhaseStartSeconds;
		const uint64 FrameNum = GFrameCounter - PhaseStartFrame;
		UE_LOGF(LogVerseCodeModelDebugger, Log, "Listing bench: case %d (%ls, text '%ls') has %d row(s) after %.3f s and %llu frame(s), %.1f ms a frame.",
			CaseIndex, Cases[CaseIndex].Name, *Cases[CaseIndex].Request.TextFilter, Listing->Num(), Seconds, FrameNum,
			FrameNum > 0 ? 1000.0 * Seconds / static_cast<double>(FrameNum) : 0.0);

		bReading = false;
		++CaseIndex;
		PhaseStartSeconds = NowSeconds;
		PhaseStartFrame = GFrameCounter;
		return true;
	}

	// The pause: frames with no listing reading.
	if (NowSeconds - PhaseStartSeconds < PauseSeconds)
	{
		return true;
	}

	const uint64 IdleFrameNum = GFrameCounter - PhaseStartFrame;
	UE_LOGF(LogVerseCodeModelDebugger, Log, "Listing bench: %llu idle frame(s) in %.3f s, %.1f ms a frame.",
		IdleFrameNum, NowSeconds - PhaseStartSeconds,
		IdleFrameNum > 0 ? 1000.0 * (NowSeconds - PhaseStartSeconds) / static_cast<double>(IdleFrameNum) : 0.0);

	if (CaseIndex == Cases.Num())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "Listing bench: done, %d case(s).", Cases.Num());

		const bool bQuitNow = bQuit;
		Listing.Reset();

		Bench.Reset();
		if (bQuitNow)
		{
			FPlatformMisc::RequestExit(/*Force*/ false);
		}
		return false;
	}

	// One listing for every case, as a picker keeps its own: the index stays for as long as it is open.
	if (Listing.IsValid())
	{
		Listing->SetRequest(Cases[CaseIndex].Request);
	}
	else
	{
		Listing = CodeModel.Listings().Open(Cases[CaseIndex].Request);
	}

	bReading = true;
	PhaseStartSeconds = NowSeconds;
	PhaseStartFrame = GFrameCounter;
	return true;
}

} // namespace ListingBenchPrivate

void BenchListingsCommand(const TArray<FString>& Args)
{
	using namespace ListingBenchPrivate;

	if (Bench.IsValid())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Warning, "Listing bench: already running.");
		return;
	}

	Bench = MakeShared<FBench>();
	Bench->bQuit = Args.ContainsByPredicate([](const FString& Arg)
		{
			return Arg.Equals(TEXT("Quit"), ESearchCase::IgnoreCase);
		});

	UE_LOGF(LogVerseCodeModelDebugger, Log, "Listing bench: started%ls; waiting for the model to have a program.", Bench->bQuit ? TEXT(", quits at the end") : TEXT(""));

	// A copy of the pointer: the bench outlives a tick that drops the static one.
	Bench->TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Running = Bench](float DeltaSeconds)
		{
			return Running->Tick();
		}));
}

} // namespace UE::VerseCodeModelDebugger
