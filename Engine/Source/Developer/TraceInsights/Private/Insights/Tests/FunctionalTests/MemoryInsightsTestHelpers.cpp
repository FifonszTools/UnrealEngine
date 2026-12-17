// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MemoryInsightsTestHelpers.h"

#if WITH_AUTOMATION_TESTS

#include "Framework/Docking/TabManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/SToolTip.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STreeView.h"

#include "Common/ProviderLock.h"
#include "TraceServices/Model/Memory.h"

#include "InsightsCore/Filter/ViewModels/FilterConfiguratorNode.h"
#include "InsightsCore/Filter/ViewModels/Filters.h"
#include "InsightsCore/Table/ViewModels/Table.h"
#include "InsightsCore/Table/ViewModels/TableColumn.h"

#include "Insights/InsightsManager.h"
#include "Insights/IUnrealInsightsModule.h"
#include "Insights/MemoryProfiler/MemoryProfilerManager.h"
#include "Insights/MemoryProfiler/ViewModels/MemAllocGroupingByTag.h"
#include "Insights/MemoryProfiler/ViewModels/MemAllocNode.h"
#include "Insights/MemoryProfiler/ViewModels/MemAllocTable.h"
#include "Insights/MemoryProfiler/ViewModels/MemAllocTableViewPresets.h"
#include "Insights/MemoryProfiler/Widgets/SMemoryProfilerWindow.h"
#include "Insights/Widgets/SModulesView.h"

namespace UE::Insights::Automation::MemoryTests
{

using namespace UE::Insights::MemoryProfiler;

namespace
{

const TCHAR* const ReopenFolderSuffix = TEXT("_Reopen");
const TCHAR* const SmallTraceFolderSuffix = TEXT("_Small");
constexpr int32 MaxCheckedLeaves = 10000;

int32 GetErrorCount(const FAutomationTestBase& Test)
{
	FAutomationTestExecutionInfo Info;
	Test.GetExecutionInfo(Info);
	return Info.GetErrorTotal();
}

} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////

void RunSteps(FAutomationTestBase& Test, TArray<FStep> InSteps)
{
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([TestPtr = &Test, Steps = MoveTemp(InSteps), Index = 0, StepStart = FPlatformTime::Seconds(),
		ErrorsBeforeStep = GetErrorCount(Test), bFailed = false]() mutable
		{
			while (Index < Steps.Num())
			{
				FStep& Step = Steps[Index];
				if (bFailed && Step.Kind != EStepKind::Cleanup)
				{
					++Index;
					continue;
				}
				if (!Step.TryComplete())
				{
					if (FPlatformTime::Seconds() - StepStart <= Step.TimeoutSeconds)
					{
						return false;
					}
					TestPtr->AddError(FString::Printf(TEXT("Timed out after %.0f s waiting for: %s"), Step.TimeoutSeconds, *Step.Description));
					bFailed = true;
				}
				const int32 Errors = GetErrorCount(*TestPtr);
				bFailed = bFailed || (Step.Kind == EStepKind::Setup && Errors > ErrorsBeforeStep);
				ErrorsBeforeStep = Errors;
				++Index;
				StepStart = FPlatformTime::Seconds();
				return false;
			}
			return true;
		}));
}

FLogCapture::~FLogCapture()
{
	if (GLog)
	{
		GLog->RemoveOutputDevice(this);
	}
}

void FLogCapture::Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category)
{
	FScopeLock Lock(&CriticalSection);
	Lines.Add(FString::Printf(TEXT("%s: %s"), *Category.ToString(), Message));
}

TArray<FString> FLogCapture::GetLines() const
{
	FScopeLock Lock(&CriticalSection);
	return Lines;
}

void FLogCapture::Reset()
{
	FScopeLock Lock(&CriticalSection);
	Lines.Reset();
}

TArray<int64> FindLoggedCounts(const FLogCapture& Log, const TCHAR* Prefix, const TCHAR* Suffix)
{
	TArray<int64> Counts;
	for (const FString& Line : Log.GetLines())
	{
		const int32 Start = Line.Find(Prefix);
		const int32 End = Start == INDEX_NONE ? INDEX_NONE : Line.Find(Suffix, ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
		if (End != INDEX_NONE)
		{
			const int32 NumberStart = Start + FCString::Strlen(Prefix);
			Counts.Add(FCString::Atoi64(*Line.Mid(NumberStart, End - NumberStart)));
		}
	}
	return Counts;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<const TraceServices::IAnalysisSession> GetSession()
{
	return FInsightsManager::Get()->GetSession();
}

bool IsSessionOf(const FString& TracePath)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
	return Session.IsValid() && FPaths::IsSamePath(Session->GetName(), TracePath);
}

bool IsAnalyzed(const FString& TracePath)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
	return IsSessionOf(TracePath) && Session->IsAnalysisComplete() && FInsightsManager::Get()->IsAnalysisComplete();
}

void StartAnalysis(const FString& TracePath)
{
	FModuleManager::LoadModuleChecked<IUnrealInsightsModule>("TraceInsights").StartAnalysisForTraceFile(*TracePath);
}

FMemorySharedState* GetMemorySharedState()
{
	TSharedPtr<FMemoryProfilerManager> Manager = FMemoryProfilerManager::Get();
	return Manager.IsValid() && Manager->GetProfilerWindow().IsValid() ? Manager->GetSharedState() : nullptr;
}

bool IsMemoryInsightsReady(const FString& TracePath)
{
	if (!IsAnalyzed(TracePath) || !GetMemorySharedState())
	{
		return false;
	}
	const TraceServices::IModuleProvider* ModuleProvider = TraceServices::ReadModuleProvider(*GetSession());
	return !ModuleProvider || ModuleProvider->HasFinishedResolving();
}

TraceServices::IModuleProvider::FStats GetSymbolStats()
{
	TraceServices::IModuleProvider::FStats Stats = {};
	TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
	if (const TraceServices::IModuleProvider* ModuleProvider = Session.IsValid() ? TraceServices::ReadModuleProvider(*Session) : nullptr)
	{
		ModuleProvider->GetStats(&Stats);
	}
	return Stats;
}

FString GetViewerModeTracePath()
{
	return FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / TEXT("Source/Programs/AutomationTool/Insights/Resources/ViewerMode.utrace"));
}

bool CopyFixture(FAutomationTestBase& Test, FFixture& Fixture, const FString& SourceTrace, const FString& Folder, ECacheCopy CacheCopy)
{
	IFileManager& FileManager = IFileManager::Get();
	Fixture.Folder = Folder;
	FileManager.DeleteDirectory(*Fixture.Folder, false, true);
	FileManager.MakeDirectory(*Fixture.Folder, true);
	Fixture.TracePath = Fixture.Folder / FPaths::GetCleanFilename(SourceTrace);
	Fixture.CachePath = FPaths::ChangeExtension(Fixture.TracePath, TEXT("ucache"));

	const FString SourceCache = FPaths::ChangeExtension(SourceTrace, TEXT("ucache"));
	if (!Test.TestEqual(TEXT("The trace is copied"), (int32)FileManager.Copy(*Fixture.TracePath, *SourceTrace), (int32)COPY_OK))
	{
		return false;
	}

	if (CacheCopy == ECacheCopy::None)
	{
		return true;
	}
	if (CacheCopy == ECacheCopy::Original)
	{
		return Test.TestEqual(TEXT("Its symbol cache is copied"), (int32)FileManager.Copy(*Fixture.CachePath, *SourceCache), (int32)COPY_OK);
	}

	TArray<uint8> Cache;
	if (!Test.TestTrue(TEXT("Its symbol cache is read"), FFileHelper::LoadFileToArray(Cache, *SourceCache)))
	{
		return false;
	}
	const FTCHARToUTF8 Text(TEXT("This text was added to the start of the cache file by an automation test.\n"));
	Cache.Insert(reinterpret_cast<const uint8*>(Text.Get()), Text.Length(), 0);
	return Test.TestTrue(TEXT("A corrupted copy of its symbol cache is written"), FFileHelper::SaveArrayToFile(Cache, *Fixture.CachePath));
}

void AddOpenCopySteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FFixture>& Fixture, const FString& SourceTrace,
	const FString& Folder, ECacheCopy CacheCopy, TFunction<void()> BeforeOpen)
{
	FAutomationTestBase* TestPtr = &Test;
	Steps.Add({ TEXT("copy the trace and open the copy"), 60.0, [TestPtr, Fixture, SourceTrace, Folder, CacheCopy, BeforeOpen]()
		{
			TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
			Fixture->PreviousTrace = Session.IsValid() ? FString(Session->GetName()) : FString();
			if (CopyFixture(*TestPtr, *Fixture, SourceTrace, Folder, CacheCopy))
			{
				if (BeforeOpen)
				{
					BeforeOpen();
				}
				StartAnalysis(Fixture->TracePath);
			}
			return true;
		} });
	Steps.Add({ TEXT("analysis, symbol resolution and the Memory Insights window for the copy"), OpenTimeoutSeconds, [Fixture]()
		{
			return IsMemoryInsightsReady(Fixture->TracePath);
		} });
}

void AddCloseCopySteps(TArray<FStep>& Steps, const TSharedRef<FFixture>& Fixture, EAfterClose AfterClose)
{
	Steps.Add({ TEXT("close the copy"), 1.0, [Fixture, AfterClose]()
		{
			if (TSharedPtr<FMemoryProfilerManager> Manager = FMemoryProfilerManager::Get())
			{
				Manager->ShowHideModulesView(false);
			}
			Fixture->ClosingSession = GetSession();
			const FString Reopen = AfterClose == EAfterClose::ReopenCopyOfPrevious ? Fixture->PreviousTrace : GetViewerModeTracePath();
			if (!Reopen.IsEmpty() && !FPaths::IsSamePath(Reopen, Fixture->TracePath) && FPaths::FileExists(Reopen))
			{
				const FString CopyFolder = Fixture->Folder + ReopenFolderSuffix;
				Fixture->PreviousTrace = Reopen;
				// When this test runs again in the same session, the open trace is already its copy and is reopened in place.
				if (!FPaths::IsUnderDirectory(Reopen, CopyFolder))
				{
					// A copy, because a session that is still open keeps the original's cache file locked.
					const FString Copy = CopyFolder / FPaths::GetCleanFilename(Reopen);
					IFileManager::Get().DeleteDirectory(*CopyFolder, false, true);
					if (IFileManager::Get().Copy(*Copy, *Reopen) == COPY_OK)
					{
						Fixture->ReopenedFrom = Reopen;
						Fixture->PreviousTrace = Copy;
					}
				}
				StartAnalysis(Fixture->PreviousTrace);
			}
			else
			{
				Fixture->PreviousTrace.Reset();
				FInsightsManager::Get()->ResetSession();
			}
			return true;
		}, EStepKind::Cleanup });
	Steps.Add({ TEXT("the copy's session to be released and the next trace to be analyzed"), OpenTimeoutSeconds, [Fixture]()
		{
			return !Fixture->ClosingSession.IsValid() && (Fixture->PreviousTrace.IsEmpty() || IsAnalyzed(Fixture->PreviousTrace));
		}, EStepKind::Cleanup });
	Steps.Add({ TEXT("delete the copy"), 1.0, [Fixture]()
		{
			FGlobalTabmanager::Get()->TryInvokeTab(FTabId(FInsightsManagerTabs::TimingProfilerTabId));
			if (!Fixture->Folder.IsEmpty())
			{
				IFileManager::Get().DeleteDirectory(*Fixture->Folder, false, true);
			}
			if (!Fixture->SmallTrace.IsEmpty())
			{
				IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Fixture->SmallTrace), false, true);
			}
			const FString ReopenedFromFolder = FPaths::GetPath(Fixture->ReopenedFrom);
			if (ReopenedFromFolder.EndsWith(ReopenFolderSuffix) && FPaths::IsUnderDirectory(ReopenedFromFolder, FPaths::AutomationTransientDir()))
			{
				IFileManager::Get().DeleteDirectory(*ReopenedFromFolder, false, true);
			}
			return true;
		}, EStepKind::Cleanup });
}

void AddSwitchToSmallTraceSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FFixture>& Fixture)
{
	FAutomationTestBase* TestPtr = &Test;
	Steps.Add({ TEXT("open a copy of a small trace"), 1.0, [TestPtr, Fixture]()
		{
			Fixture->ClosingSession = GetSession();
			Fixture->SmallTrace = (Fixture->Folder + SmallTraceFolderSuffix) / FPaths::GetCleanFilename(GetViewerModeTracePath());
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Fixture->SmallTrace), false, true);
			if (TestPtr->TestEqual(TEXT("A small trace is copied to switch to"),
				(int32)IFileManager::Get().Copy(*Fixture->SmallTrace, *GetViewerModeTracePath()), (int32)COPY_OK))
			{
				StartAnalysis(Fixture->SmallTrace);
			}
			return true;
		} });
	Steps.Add({ TEXT("the copy's session to be released and the small trace to be analyzed"), OpenTimeoutSeconds, [Fixture]()
		{
			return !Fixture->ClosingSession.IsValid() && IsAnalyzed(Fixture->SmallTrace);
		} });
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FMemoryRuleSpec> FindRule(ERule Rule)
{
	FMemorySharedState* SharedState = GetMemorySharedState();
	if (!SharedState)
	{
		return nullptr;
	}
	const TSharedPtr<FMemoryRuleSpec>* Found = SharedState->GetMemoryRules().FindByPredicate(
		[Rule](const TSharedPtr<FMemoryRuleSpec>& Spec) { return Spec->GetValue() == Rule; });
	return Found ? *Found : nullptr;
}

bool FAllocsTable::IsSettled()
{
	++FramesSinceChange;
	IdleFrames = View.IsValid() && !View->IsRunning() ? IdleFrames + 1 : 0;
	return FramesSinceChange >= 3 && IdleFrames >= 3;
}

void FAllocsTable::RunQuery(ERule Rule, const double (&TimeMarkers)[4])
{
	SMemAllocTableTreeView::FQueryParams Params;
	Params.Rule = FindRule(Rule);
	FMemory::Memcpy(Params.TimeMarkers, TimeMarkers, sizeof(TimeMarkers));
	View->SetQueryParams(Params);
	Changed();
}

FTableTreeNodePtr FAllocsTable::GetAllNode() const
{
	TArrayView<const FTableTreeNodePtr> RootItems = View->GetInnerTreeView()->GetRootItems();
	return RootItems.Num() > 0 ? RootItems[0] : nullptr;
}

double GetAggregatedSize(const FBaseTreeNodePtr& Node)
{
	if (!Node.IsValid() || !Node->Is<FTableTreeNode>())
	{
		return 0.0;
	}
	const FTableCellValue* Value = Node->As<FTableTreeNode>().FindAggregatedValue(FMemAllocTableColumns::SizeColumnId);
	return Value ? Value->AsDouble() : 0.0;
}

double GetAggregatedCount(const FBaseTreeNodePtr& Node)
{
	if (!Node.IsValid() || !Node->Is<FTableTreeNode>())
	{
		return 0.0;
	}
	const FTableCellValue* Value = Node->As<FTableTreeNode>().FindAggregatedValue(FMemAllocTableColumns::CountColumnId);
	return Value ? Value->AsDouble() : 0.0;
}

void CollectLeaves(const FBaseTreeNodePtr& Node, TArray<FBaseTreeNodePtr>& OutLeaves, int32 MaxLeaves)
{
	if (!Node.IsValid() || OutLeaves.Num() >= MaxLeaves)
	{
		return;
	}
	if (Node->Is<FMemAllocNode>())
	{
		OutLeaves.Add(Node);
		return;
	}
	for (const FBaseTreeNodePtr& Child : Node->GetChildren())
	{
		CollectLeaves(Child, OutLeaves, MaxLeaves);
	}
}

FBaseTreeNodePtr FindTagNode(const FBaseTreeNodePtr& Node, const FString& TagFullName)
{
	if (!Node.IsValid())
	{
		return nullptr;
	}
	if (Node->Is<FMemTagTableTreeNode>() && Node->GetTooltipText().ToString().Equals(TagFullName, ESearchCase::IgnoreCase))
	{
		return Node;
	}
	for (const FBaseTreeNodePtr& Child : Node->GetChildren())
	{
		if (!Child->Is<FMemAllocNode>())
		{
			if (FBaseTreeNodePtr Found = FindTagNode(Child, TagFullName))
			{
				return Found;
			}
		}
	}
	return nullptr;
}

void SetGroupings(SMemAllocTableTreeView& View, TFunctionRef<bool(const FTreeNodeGrouping&)> IsSecondGrouping)
{
	TArray<TSharedPtr<FTreeNodeGrouping>> Groupings;
	for (const TSharedPtr<FTreeNodeGrouping>& Grouping : View.GetAvailableGroupings())
	{
		if (Grouping->Is<FTreeNodeGroupingFlat>() && Groupings.IsEmpty())
		{
			Groupings.Add(Grouping);
		}
	}
	for (const TSharedPtr<FTreeNodeGrouping>& Grouping : View.GetAvailableGroupings())
	{
		if (IsSecondGrouping(*Grouping))
		{
			Groupings.Add(Grouping);
			break;
		}
	}
	View.SetCurrentGroupings(Groupings);
}

void FindWidgetsOfType(const TSharedRef<SWidget>& Widget, const FName& Type, TArray<TSharedRef<SWidget>>& OutWidgets)
{
	if (Widget->GetType() == Type)
	{
		OutWidgets.Add(Widget);
	}
	FChildren* Children = Widget->GetChildren();
	for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
	{
		FindWidgetsOfType(Children->GetChildAt(Index), Type, OutWidgets);
	}
}

bool SelectPreset(FAutomationTestBase& Test, SMemAllocTableTreeView& View, const TSharedRef<ITableTreeViewPreset>& Preset)
{
	using FPresetComboBox = SComboBox<TSharedRef<ITableTreeViewPreset>>;
	TArray<TSharedRef<SWidget>> ComboBoxes;
	FindWidgetsOfType(View.AsShared(), FName(TEXT("SComboBox<TSharedRef<ITableTreeViewPreset>>")), ComboBoxes);
	if (!Test.TestEqual(TEXT("The Allocs Table has one preset dropdown"), ComboBoxes.Num(), 1))
	{
		return false;
	}
	StaticCastSharedRef<FPresetComboBox>(ComboBoxes[0])->SetSelectedItem(Preset);
	return true;
}

TSharedPtr<SWidget> FindButtonWithToolTip(const TSharedRef<SWidget>& Root, const FString& ToolTip)
{
	TArray<TSharedRef<SWidget>> Buttons;
	FindWidgetsOfType(Root, FName(TEXT("SButton")), Buttons);
	for (const TSharedRef<SWidget>& Button : Buttons)
	{
		TSharedPtr<IToolTip> ButtonToolTip = Button->GetToolTip();
		if (!ButtonToolTip.IsValid())
		{
			continue;
		}
		const TSharedRef<SWidget> ToolTipWidget = ButtonToolTip->AsWidget();
		if (ToolTipWidget->GetType() == FName(TEXT("SToolTip"))
			&& StaticCastSharedRef<SToolTip>(ToolTipWidget)->GetTextTooltip().ToString().Equals(ToolTip))
		{
			return Button;
		}
	}
	return nullptr;
}

TArray<FString> GetTextBlockTexts(const TSharedRef<SWidget>& Root)
{
	TArray<TSharedRef<SWidget>> TextBlocks;
	FindWidgetsOfType(Root, FName(TEXT("STextBlock")), TextBlocks);
	TArray<FString> Texts;
	for (const TSharedRef<SWidget>& TextBlock : TextBlocks)
	{
		Texts.Add(StaticCastSharedRef<STextBlock>(TextBlock)->GetText().ToString());
	}
	return Texts;
}

bool IsResolvedFunction(const FString& Function)
{
	return !Function.IsEmpty() && !Function.Contains(TEXT("!0x")) && !Function.StartsWith(TEXT("0x")) && !Function.Contains(TEXT("Callstack"))
		&& !Function.Contains(TEXT("Pending")) && !Function.Contains(TEXT("Not found")) && !Function.Contains(TEXT("Not loaded"));
}

bool IsTraceOrInsightsFunction(const FString& Function)
{
	// Module loading, and automation test code in Tests namespaces.
	if (Function.Contains(TEXT("InitializeModule")) || Function.Contains(TEXT("dynamic initializer")) || Function.Contains(TEXT("::Tests::")))
	{
		return false;
	}
	return Function.Contains(TEXT("UE::Trace::")) || Function.Contains(TEXT("-TraceLog.dll!")) || Function.Contains(TEXT("-TraceServices.dll!"))
		|| Function.Contains(TEXT("-TraceAnalysis.dll!")) || Function.Contains(TEXT("Insights"));
}

bool IsPlaceholder(const FString& Value)
{
	return Value.IsEmpty() || Value.Equals(TEXT("N/A")) || Value.Contains(TEXT("Not Found"),
		ESearchCase::IgnoreCase) || Value.Contains(TEXT("Pending"));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool PollProviderQuery(FProviderQuery& Query, ERule Rule, const double (&TimeMarkers)[4])
{
	const TraceServices::IAllocationsProvider* Provider = TraceServices::ReadAllocationsProvider(*GetSession());
	if (!Provider)
	{
		Query.bDone = true;
		return true;
	}
	if (!Query.bStarted)
	{
		TraceServices::FProviderReadScopeLock _(*Provider);
		const TraceServices::IAllocationsProvider::FQueryParams Params = { Rule, TimeMarkers[0], TimeMarkers[1], TimeMarkers[2], TimeMarkers[3] };
		Query.Handle = Provider->StartQuery(Params);
		Query.bStarted = true;
		Query.bDone = Query.Handle == 0;
	}
	while (!Query.bDone)
	{
		TraceServices::IAllocationsProvider::FQueryStatus Status = Provider->PollQuery(Query.Handle);
		if (Status.Status <= TraceServices::IAllocationsProvider::EQueryStatus::Done)
		{
			Query.bDone = true;
			break;
		}
		if (Status.Status == TraceServices::IAllocationsProvider::EQueryStatus::Working)
		{
			return false;
		}
		TraceServices::FProviderReadScopeLock _(*Provider);
		for (TraceServices::IAllocationsProvider::FQueryResult Result = Status.NextResult(); Result.IsValid(); Result = Status.NextResult())
		{
			for (uint32 Index = 0; Index < Result->Num(); ++Index)
			{
				const TraceServices::IAllocationsProvider::FAllocation* Allocation = Result->Get(Index);
				if (!Allocation->IsHeap() && !Allocation->IsSwap())
				{
					++Query.Count;
				}
			}
		}
	}
	return true;
}

void ReleaseProviderQuery(FProviderQuery& Query)
{
	if (Query.Handle == 0)
	{
		return;
	}
	TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
	if (const TraceServices::IAllocationsProvider* Provider = Session.IsValid() ? TraceServices::ReadAllocationsProvider(*Session) : nullptr)
	{
		Provider->CancelQuery(Query.Handle);
	}
	Query.Handle = 0;
	Query.bDone = true;
}

namespace
{

TraceServices::FMemoryTrackerId FindTracker(const TraceServices::IMemoryProvider& Provider, const TCHAR* Name)
{
	TraceServices::FMemoryTrackerId TrackerId = TraceServices::FMemoryTrackerInfo::InvalidTrackerId;
	Provider.EnumerateTrackers([&TrackerId, Name](const TraceServices::FMemoryTrackerInfo& Tracker)
		{
			if (Tracker.Name.Equals(Name, ESearchCase::IgnoreCase))
			{
				TrackerId = Tracker.Id;
			}
		});
	return TrackerId;
}

TraceServices::FMemoryTagId FindTag(const TraceServices::IMemoryProvider& Provider, TraceServices::FMemoryTrackerId TrackerId, const FString& TagName)
{
	TraceServices::FMemoryTagId TagId = TraceServices::FMemoryTagInfo::InvalidTagId;
	if (TrackerId == TraceServices::FMemoryTrackerInfo::InvalidTrackerId)
	{
		return TagId;
	}
	Provider.EnumerateTags([&TagId, &TagName, TrackerId](const TraceServices::FMemoryTagInfo& Tag)
		{
			if ((Tag.Trackers & (1ull << TrackerId)) != 0 && Tag.Name.Equals(TagName, ESearchCase::IgnoreCase))
			{
				TagId = Tag.Id;
			}
		});
	return TagId;
}

} // namespace

FLlmTagValue GetLlmTagValue(const TCHAR* TrackerName, const FString& TagName, double Time)
{
	FLlmTagValue Result;
	const TraceServices::IMemoryProvider* Provider = TraceServices::ReadMemoryProvider(*GetSession());
	if (!Provider)
	{
		return Result;
	}
	TraceServices::FProviderReadScopeLock _(*Provider);
	const TraceServices::FMemoryTrackerId TrackerId = FindTracker(*Provider, TrackerName);
	if (TrackerId == TraceServices::FMemoryTrackerInfo::InvalidTrackerId)
	{
		return Result;
	}
	const TraceServices::FMemoryTagId TagId = FindTag(*Provider, TrackerId, TagName);
	if (TagId == TraceServices::FMemoryTagInfo::InvalidTagId)
	{
		return Result;
	}
	Result.bFound = true;
	// With neighbours included, the first sample can be the one before Time; the graph shows the last one at or before Time.
	Provider->EnumerateTagSamples(TrackerId, TagId, Time, Time, true, [&Result, Time](double SampleTime, double Duration,
		const TraceServices::FMemoryTagSample& Sample)
		{
			if (!Result.bHasValue || SampleTime <= Time)
			{
				Result.Value = Sample.Value;
				Result.bHasValue = true;
			}
		});
	return Result;
}

TArray<FString> GetLlmChildTags(const TCHAR* TrackerName, const FString& TagName)
{
	TArray<FString> Children;
	const TraceServices::IMemoryProvider* Provider = TraceServices::ReadMemoryProvider(*GetSession());
	if (!Provider)
	{
		return Children;
	}
	TraceServices::FProviderReadScopeLock _(*Provider);
	const TraceServices::FMemoryTrackerId TrackerId = FindTracker(*Provider, TrackerName);
	const TraceServices::FMemoryTagId ParentId = FindTag(*Provider, TrackerId, TagName);
	Provider->EnumerateTags([&Children, ParentId, TrackerId](const TraceServices::FMemoryTagInfo& Tag)
		{
			if (ParentId != TraceServices::FMemoryTagInfo::InvalidTagId && Tag.ParentId == ParentId && (Tag.Trackers & (1ull << TrackerId)) != 0)
			{
				Children.Add(Tag.Name);
			}
		});
	return Children;
}

double GetLlmSampleTimeNear(double Time)
{
	double Best = Time;
	const TraceServices::IMemoryProvider* Provider = TraceServices::ReadMemoryProvider(*GetSession());
	if (!Provider)
	{
		return Best;
	}
	TraceServices::FProviderReadScopeLock _(*Provider);
	const TraceServices::FMemoryTrackerId TrackerId = FindTracker(*Provider, TEXT("Default"));
	if (TrackerId == TraceServices::FMemoryTrackerInfo::InvalidTrackerId)
	{
		return Best;
	}
	const TraceServices::FMemoryTagId TagId = FindTag(*Provider, TrackerId, TEXT("TrackedTotal"));
	if (TagId == TraceServices::FMemoryTagInfo::InvalidTagId)
	{
		return Best;
	}
	double BestDistance = TNumericLimits<double>::Max();
	Provider->EnumerateTagSamples(TrackerId, TagId, Time - 5.0, Time + 5.0, false, [&](double SampleTime, double Duration,
		const TraceServices::FMemoryTagSample& Sample)
		{
			if (FMath::Abs(SampleTime - Time) < BestDistance)
			{
				BestDistance = FMath::Abs(SampleTime - Time);
				Best = SampleTime;
			}
		});
	return Best;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{

int64 ParseDigits(const FString& Text)
{
	FString Digits;
	for (TCHAR Char : Text)
	{
		if (FChar::IsDigit(Char))
		{
			Digits.AppendChar(Char);
		}
		else if (!Digits.IsEmpty() && Char != TEXT(',') && Char != TEXT('.'))
		{
			break;
		}
	}
	return FCString::Atoi64(*Digits);
}

uint64 ParseFirstHex(const FString& Text)
{
	const int32 Start = Text.Find(TEXT("0x"));
	return Start == INDEX_NONE ? 0 : FCString::Strtoui64(*Text.Mid(Start + 2), nullptr, 16);
}

int32 GetModuleStatusRank(const FString& Status)
{
	for (uint8 Index = 0; Index < (uint8)TraceServices::EModuleStatus::StatusNum; ++Index)
	{
		if (Status.Equals(TraceServices::ModuleStatusToString((TraceServices::EModuleStatus)Index)))
		{
			return Index;
		}
	}
	return MAX_int32;
}

} // namespace

TArray<FModulesColumn> GetModulesColumns()
{
	auto CompareNumbers = [](const FString& A, const FString& B) { return (int32)FMath::Sign(ParseDigits(A) - ParseDigits(B)); };
	auto CompareText = [](const FString& A, const FString& B) { return (int32)FMath::Sign(FCString::Stricmp(*A, *B)); };
	return {
		{ ModulesViewColumns::AddressRangeColumnName, TEXT("Address Range"), EColumnSortMode::Ascending,
			[](const FString& A,
				const FString& B) { const uint64 X = ParseFirstHex(A); const uint64 Y = ParseFirstHex(B); return X < Y ? -1 : (X > Y ? 1 : 0); } },
		{ ModulesViewColumns::SizeColumnName, TEXT("Size"), EColumnSortMode::Descending, CompareNumbers },
		{ ModulesViewColumns::ModuleNameColumnName, TEXT("Name"), EColumnSortMode::Ascending, CompareText },
		{ ModulesViewColumns::DiscoveredColumnName, TEXT("Discovered"), EColumnSortMode::Descending, CompareNumbers },
		{ ModulesViewColumns::CachedColumnName, TEXT("Cached"), EColumnSortMode::Descending, CompareNumbers },
		{ ModulesViewColumns::ResolvedColumnName, TEXT("Resolved"), EColumnSortMode::Descending, CompareNumbers },
		{ ModulesViewColumns::FailedColumnName, TEXT("Failed"), EColumnSortMode::Descending, CompareNumbers },
		{ ModulesViewColumns::AvailableColumnName, TEXT("Available"), EColumnSortMode::Descending, CompareNumbers },
		{ ModulesViewColumns::StatusColumnName, TEXT("Status"), EColumnSortMode::Ascending,
			[](const FString& A, const FString& B) { return (int32)FMath::Sign(GetModuleStatusRank(A) - GetModuleStatusRank(B)); } },
		{ ModulesViewColumns::SymbolsFileColumnName, TEXT("Symbols File"), EColumnSortMode::Ascending, CompareText },
	};
}

bool FModulesList::Refresh()
{
	List.Reset();
	Rows.Reset();
	TSharedPtr<SMemoryProfilerWindow> Window = FMemoryProfilerManager::Get()->GetProfilerWindow();
	TSharedPtr<SDockTab> Tab = Window.IsValid()
		? Window->GetTabManager()->FindExistingLiveTab(FTabId(FMemoryProfilerTabs::ModulesViewID))
		: nullptr;
	if (!Tab.IsValid())
	{
		return false;
	}
	TArray<TSharedRef<SWidget>> Lists;
	FindWidgetsOfType(Tab->GetContent(), FName(TEXT("SListView<TSharedPtr<FModule>>")), Lists);
	if (Lists.Num() != 1)
	{
		return false;
	}
	List = StaticCastSharedRef<STableViewBase>(Lists[0]);
	TArray<TSharedRef<SWidget>> RowWidgets;
	FindWidgetsOfType(Lists[0], FName(TEXT("SModuleRow")), RowWidgets);
	for (const TSharedRef<SWidget>& Row : RowWidgets)
	{
		Rows.Add(GetTextBlockTexts(Row));
	}
	return true;
}

int32 FModulesList::GetVisibleColumnIndex(const FName& ColumnId) const
{
	int32 Index = 0;
	for (const SHeaderRow::FColumn& Column : List->GetHeaderRow()->GetColumns())
	{
		if (Column.ColumnId == ColumnId)
		{
			return List->GetHeaderRow()->IsColumnVisible(ColumnId) ? Index : INDEX_NONE;
		}
		Index += List->GetHeaderRow()->IsColumnVisible(Column.ColumnId) ? 1 : 0;
	}
	return INDEX_NONE;
}

const SHeaderRow::FColumn* FModulesList::FindColumn(const FName& ColumnId) const
{
	for (const SHeaderRow::FColumn& Column : List->GetHeaderRow()->GetColumns())
	{
		if (Column.ColumnId == ColumnId)
		{
			return &Column;
		}
	}
	return nullptr;
}

EColumnSortMode::Type FModulesList::ClickHeader(const FName& ColumnId) const
{
	const SHeaderRow::FColumn* Column = FindColumn(ColumnId);
	if (!Column)
	{
		return EColumnSortMode::None;
	}
	const EColumnSortMode::Type Current = Column->SortMode.Get();
	const EColumnSortMode::Type Next = Current == EColumnSortMode::None ? Column->InitialSortMode.Get()
		: (Current == EColumnSortMode::Ascending ? EColumnSortMode::Descending : EColumnSortMode::Ascending);
	Column->OnSortModeChanged.ExecuteIfBound(EColumnSortPriority::Primary, ColumnId, Next);
	return Next;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void AddOpenAllocsTableStep(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table)
{
	FAutomationTestBase* TestPtr = &Test;
	Steps.Add({ TEXT("open an Allocs Table"), 1.0, [TestPtr, Table]()
		{
			TSharedPtr<FMemoryProfilerManager> Manager = FMemoryProfilerManager::Get();
			TSharedPtr<SMemoryProfilerWindow> Window = Manager.IsValid() ? Manager->GetProfilerWindow() : nullptr;
			if (!TestPtr->TestTrue(TEXT("The Memory Insights window is open"), Window.IsValid()))
			{
				return true;
			}
			Table->View = Window->OpenNewMemAllocTableTreeViewTab(FText::FromString(TEXT("Automation")));
			TestPtr->TestTrue(TEXT("An Allocs Table opens"), Table->View.IsValid());
			return true;
		} });
}

void AddCloseAllocsTableStep(TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table)
{
	Steps.Add({ TEXT("close the Allocs Table"), 1.0, [Table]()
		{
			TSharedPtr<FMemoryProfilerManager> Manager = FMemoryProfilerManager::Get();
			TSharedPtr<SMemoryProfilerWindow> Window = Manager.IsValid() ? Manager->GetProfilerWindow() : nullptr;
			if (Table->View.IsValid() && Window.IsValid())
			{
				if (Table->View->IsRunning())
				{
					// Closing the tab doesn't cancel the query.
					Table->View->SetQueryParams(SMemAllocTableTreeView::FQueryParams());
				}
				FName TabId = FMemoryProfilerTabs::MemAllocTableTreeViewID;
				TabId.SetNumber(Table->View->GetTabIndex());
				if (TSharedPtr<SDockTab> Tab = Window->GetTabManager()->FindExistingLiveTab(FTabId(TabId)))
				{
					Tab->RequestCloseTab();
				}
			}
			Table->View.Reset();
			return true;
		}, EStepKind::Cleanup });
}

void AddQuerySteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table, const TArray<FRuleQuery>& Queries)
{
	FAutomationTestBase* TestPtr = &Test;
	TArray<TSharedRef<FProviderQuery>> ProviderQueries;
	for (const FRuleQuery& Query : Queries)
	{
		TSharedRef<FProviderQuery> ProviderQuery = MakeShared<FProviderQuery>();
		ProviderQueries.Add(ProviderQuery);
		TSharedRef<bool> bQueryStarted = MakeShared<bool>(false);
		const FString RuleName = FString::Printf(TEXT("%s at %g/%g/%g/%g s"), LexToString(Query.Rule), Query.Markers[0], Query.Markers[1],
			Query.Markers[2], Query.Markers[3]);
		Steps.Add({ FString::Printf(TEXT("run the %s query"), *RuleName), 1.0, [TestPtr, Table, Query, RuleName, bQueryStarted]()
			{
				*bQueryStarted = TestPtr->TestTrue(FString::Printf(TEXT("%s: the rule is listed"), *RuleName), FindRule(Query.Rule).IsValid());
				if (*bQueryStarted)
				{
					Table->RunQuery(Query.Rule, Query.Markers);
				}
				return true;
			}, EStepKind::Check });
		Steps.Add({ FString::Printf(TEXT("the %s query in the Allocs Table and in the allocations provider"), *RuleName),
			Table->QueryStepTimeoutSeconds,
			[TestPtr, Table, Query, RuleName, ProviderQuery, bQueryStarted]()
			{
				if (!*bQueryStarted)
				{
					return true;
				}
				const bool bProviderDone = PollProviderQuery(*ProviderQuery, Query.Rule, Query.Markers);
				if (!Table->IsSettled() || !bProviderDone)
				{
					return false;
				}
				ReleaseProviderQuery(*ProviderQuery);
				const int32 Rows = Table->View->GetTableRowNodes().Num();
				TArray<FBaseTreeNodePtr> Leaves;
				CollectLeaves(Table->GetAllNode(), Leaves, MaxCheckedLeaves);
				int32 Resolved = 0;
				int32 NoCallstack = 0;
				int32 Unresolved = 0;
				for (const FBaseTreeNodePtr& Leaf : Leaves)
				{
					const FString Function = Leaf->As<FMemAllocNode>().GetTopFunction(FMemAllocNode::AllocCallstack).ToString();
					if (IsResolvedFunction(Function))
					{
						++Resolved;
					}
					else if (Function.Contains(TEXT("No Callstack Recorded")))
					{
						++NoCallstack;
					}
					else
					{
						++Unresolved;
					}
				}
				TestPtr->AddInfo(FString::Printf(TEXT("%s: %d rows, provider %lld; functions in the first %d rows: %d resolved, %d without a callstack, %d other"),
					*RuleName, Rows, ProviderQuery->Count, Leaves.Num(), Resolved, NoCallstack, Unresolved));
				TestPtr->TestEqual(FString::Printf(TEXT("%s: the Allocs Table lists the allocations the query returns"), *RuleName), (int64)Rows,
					ProviderQuery->Count);
				if (Query.bMayBeEmpty && Rows == 0 && ProviderQuery->Count == 0)
				{
					TestPtr->AddWarning(FString::Printf(TEXT("%s: neither the Allocs Table nor the provider has allocations at these markers"), *RuleName));
					return true;
				}
				TestPtr->TestTrue(FString::Printf(TEXT("%s: the query lists allocations"), *RuleName), Rows > 0);
				TestPtr->TestTrue(FString::Printf(TEXT("%s: allocations show resolved function names"), *RuleName), Resolved > 0);
				return true;
			}, EStepKind::Check });
	}
	Steps.Add({ TEXT("release the provider queries"), 1.0, [ProviderQueries]()
		{
			for (const TSharedRef<FProviderQuery>& ProviderQuery : ProviderQueries)
			{
				ReleaseProviderQuery(*ProviderQuery);
			}
			return true;
		}, EStepKind::Cleanup });
}

void AddPresetSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table)
{
	struct FPresetCheck
	{
		FString Name;
		TFunction<TSharedRef<ITableTreeViewPreset>(SMemAllocTableTreeView&)> Create;
		TArray<FName> Columns;
		/** Shown by the preset without a value for every allocation. */
		TArray<FName> OtherShownColumns;
	};
	const FName Hierarchy = FTable::GetHierarchyColumnId();
	TArray<FPresetCheck> Presets;
	Presets.Add({ TEXT("Detailed"), [](SMemAllocTableTreeView& View) { return FMemAllocTableViewPresets::CreateDetailedViewPreset(View); },
		{ Hierarchy, FMemAllocTableColumns::StartEventIndexColumnId, FMemAllocTableColumns::EndEventIndexColumnId,
			FMemAllocTableColumns::EventDistanceColumnId,
		  FMemAllocTableColumns::StartTimeColumnId, FMemAllocTableColumns::EndTimeColumnId, FMemAllocTableColumns::DurationColumnId,
		  FMemAllocTableColumns::AddressColumnId, FMemAllocTableColumns::MemoryPageColumnId, FMemAllocTableColumns::CountColumnId,
		  FMemAllocTableColumns::SizeColumnId, FMemAllocTableColumns::TagColumnId,
		  FMemAllocTableColumns::AllocFunctionColumnId },
		{ FMemAllocTableColumns::AllocSourceFileColumnId, FMemAllocTableColumns::AllocCallstackSizeColumnId } });
	Presets.Add({ TEXT("Size"), [](SMemAllocTableTreeView& View) { return FMemAllocTableViewPresets::CreateSizeViewPreset(View); },
		{ Hierarchy, FMemAllocTableColumns::AddressColumnId, FMemAllocTableColumns::CountColumnId, FMemAllocTableColumns::SizeColumnId,
			FMemAllocTableColumns::TagColumnId,
		  FMemAllocTableColumns::AllocFunctionColumnId } });
	Presets.Add({ TEXT("Tags"), [](SMemAllocTableTreeView& View) { return FMemAllocTableViewPresets::CreateTagViewPreset(View); },
		{ Hierarchy, FMemAllocTableColumns::CountColumnId, FMemAllocTableColumns::SizeColumnId, FMemAllocTableColumns::AllocFunctionColumnId } });
	Presets.Add({ TEXT("Inverted Alloc Callstack"),
		[](SMemAllocTableTreeView& View) { return FMemAllocTableViewPresets::CreateCallstackViewPreset(View, true, true); },
		{ Hierarchy, FMemAllocTableColumns::CountColumnId, FMemAllocTableColumns::SizeColumnId, FMemAllocTableColumns::TagColumnId,
			FMemAllocTableColumns::AllocFunctionColumnId } });

	static const double PresetMarkers[4] = { 5.0, 0.0, 0.0, 0.0 };
	Steps.Add({ TEXT("run the Active Allocs query at 5 s"), 1.0, [Table]()
		{
			Table->RunQuery(ERule::aAf, PresetMarkers);
			return true;
		} });
	Steps.Add({ TEXT("the Active Allocs query at 5 s"), Table->QueryStepTimeoutSeconds, [Table]() { return Table->IsSettled(); } });

	FAutomationTestBase* TestPtr = &Test;
	for (const FPresetCheck& Preset : Presets)
	{
		TSharedRef<bool> bSelected = MakeShared<bool>(false);
		Steps.Add({ FString::Printf(TEXT("select the %s preset"), *Preset.Name), 1.0, [TestPtr, Table, Preset, bSelected]()
			{
				*bSelected = SelectPreset(*TestPtr, *Table->View, Preset.Create(*Table->View));
				Table->Changed();
				return true;
			}, EStepKind::Check });
		Steps.Add({ FString::Printf(TEXT("the %s preset's columns and values"), *Preset.Name), Table->QueryStepTimeoutSeconds,
			[TestPtr, Table, Preset, bSelected]()
			{
				if (!*bSelected)
				{
					return true;
				}
				if (!Table->IsSettled())
				{
					return false;
				}
				const TSharedPtr<FTable>& TableModel = Table->View->GetTable();
				TArray<FName> ShownIds;
				TArray<FString> Shown;
				for (const TSharedRef<FTableColumn>& Column : TableModel->GetColumns())
				{
					if (Column->IsVisible())
					{
						ShownIds.Add(Column->GetId());
						Shown.Add(Column->GetId().ToString());
					}
				}
				TestPtr->AddInfo(FString::Printf(TEXT("%s preset columns: %s"), *Preset.Name, *FString::Join(Shown, TEXT(", "))));
				for (const FName& ColumnId : Preset.Columns)
				{
					TestPtr->TestTrue(FString::Printf(TEXT("%s preset: column %s is shown"), *Preset.Name, *ColumnId.ToString()),
						ShownIds.Contains(ColumnId));
				}
				for (const FName& ColumnId : ShownIds)
				{
					TestPtr->TestTrue(FString::Printf(TEXT("%s preset: shown column %s is one of the preset's columns"), *Preset.Name,
						*ColumnId.ToString()), Preset.Columns.Contains(ColumnId) || Preset.OtherShownColumns.Contains(ColumnId));
				}
				TArray<FBaseTreeNodePtr> Leaves;
				CollectLeaves(Table->GetAllNode(), Leaves, 200);
				TestPtr->TestTrue(FString::Printf(TEXT("%s preset: the tree lists allocations"), *Preset.Name), Leaves.Num() > 0);
				TMap<FName, TPair<int32, FString>> Placeholders;
				for (const FBaseTreeNodePtr& Leaf : Leaves)
				{
					for (const FName& ColumnId : Preset.Columns)
					{
						const TSharedPtr<FTableColumn> Column = TableModel->FindColumn(ColumnId);
						const FString Value = Column.IsValid() ? Column->GetValueAsText(*Leaf).ToString() : FString();
						if (ColumnId != FTable::GetHierarchyColumnId() && Column.IsValid() && IsPlaceholder(Value))
						{
							TPair<int32, FString>& Found = Placeholders.FindOrAdd(ColumnId);
							Found.Key++;
							Found.Value = Value;
						}
					}
				}
				for (const TPair<FName, TPair<int32, FString>>& Pair : Placeholders)
				{
					TestPtr->AddError(FString::Printf(TEXT("%s preset: %d of %d allocations have no value or a placeholder in column %s (e.g. '%s')"),
						*Preset.Name, Pair.Value.Key, Leaves.Num(), *Pair.Key.ToString(), *Pair.Value.Value));
				}
				return true;
			}, EStepKind::Check });
	}
}

void AddFilterSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table)
{
	FAutomationTestBase* TestPtr = &Test;
	TSharedRef<TPair<double, int64>> CountsBeforeFilter = MakeShared<TPair<double, int64>>(0.0, 0);
	Steps.Add({ TEXT("open the Filter Configurator from the Allocs Table"), 1.0, [TestPtr, Table, CountsBeforeFilter]()
		{
			CountsBeforeFilter->Key = GetAggregatedCount(Table->GetAllNode());
			CountsBeforeFilter->Value = 0;
			for (const FTableTreeNodePtr& Row : Table->View->GetTableRowNodes())
			{
				CountsBeforeFilter->Value += Row->As<FMemAllocNode>().GetMemAllocChecked().GetSize() > FilterMinSize ? 1 : 0;
			}
			TSharedPtr<SWidget> Button = FindButtonWithToolTip(Table->View.ToSharedRef(), TEXT("Opens the filter configurator window."));
			if (TestPtr->TestTrue(TEXT("The Allocs Table has a Filter Configurator button"), Button.IsValid()))
			{
				StaticCastSharedPtr<SButton>(Button)->SimulateClick();
			}
			return true;
		} });
	Steps.Add({ TEXT("add a Size filter in the Filter Configurator and click OK"), 10.0, [TestPtr, Table]()
		{
			TSharedPtr<SDockTab> Tab = FGlobalTabmanager::Get()->FindExistingLiveTab(FTabId(FName(TEXT("InsightsFilterConfigurator"))));
			if (!Tab.IsValid())
			{
				return false;
			}
			TArray<TSharedRef<SWidget>> Trees;
			FindWidgetsOfType(Tab->GetContent(), FName(TEXT("STreeView<FFilterConfiguratorNodePtr>")), Trees);
			TSharedPtr<SWidget> OkButton = FindButtonWithToolTip(Tab->GetContent(), TEXT("Apply the changes to the filters."));
			if (!TestPtr->TestEqual(TEXT("The Filter Configurator has a filter tree"), Trees.Num(), 1)
				|| !TestPtr->TestTrue(TEXT("The Filter Configurator has an OK button"), OkButton.IsValid()))
			{
				return true;
			}
			TArrayView<const FFilterConfiguratorNodePtr> RootItems =
				StaticCastSharedRef<STreeView<FFilterConfiguratorNodePtr>>(Trees[0])->GetRootItems();
			if (!TestPtr->TestTrue(TEXT("The Filter Configurator has a root group"), RootItems.Num() > 0 && RootItems[0].IsValid()))
			{
				return true;
			}
			const FFilterConfiguratorNodePtr Root = RootItems[0];
			const int32 SizeKey = Table->View->GetTable()->FindColumnChecked(FMemAllocTableColumns::SizeColumnId)->GetIndex();
			FFilterConfiguratorNodePtr Node = MakeShared<FFilterConfiguratorNode>(false);
			Node->SetAvailableFilters(Root->GetAvailableFilters());
			for (const TSharedPtr<FFilter>& Filter : *Root->GetAvailableFilters())
			{
				if (Filter.IsValid() && Filter->GetKey() == SizeKey)
				{
					Node->SetSelectedFilter(Filter);
				}
			}
			for (const TSharedPtr<IFilterOperator>& Operator : *Node->GetAvailableFilterOperators())
			{
				if (Operator->GetKey() == EFilterOperator::Gt)
				{
					Node->SetSelectedFilterOperator(Operator);
				}
			}
			Node->SetTextBoxValue(LexToString(FilterMinSize));
			Root->AddChildAndSetParent(Node);
			StaticCastSharedPtr<SButton>(OkButton)->SimulateClick();
			Table->Changed();
			return true;
		} });
	Steps.Add({ TEXT("the filtered Allocs Table"), Table->QueryStepTimeoutSeconds, [TestPtr, Table, CountsBeforeFilter]()
		{
			if (!Table->IsSettled())
			{
				return false;
			}
			const double CountAfter = GetAggregatedCount(Table->GetAllNode());
			TestPtr->AddInfo(FString::Printf(TEXT("All Count: %.0f before the Size > %lld filter, %.0f after; %lld allocations are larger"),
				CountsBeforeFilter->Key, FilterMinSize, CountAfter, CountsBeforeFilter->Value));
			TestPtr->TestTrue(TEXT("Applying a filter lowers the Count of the All row"), CountAfter < CountsBeforeFilter->Key);
			TestPtr->TestEqual(TEXT("The All row counts the allocations that match the filter"), (int64)CountAfter, CountsBeforeFilter->Value);
			return true;
		}, EStepKind::Check });
}

void AddLlmTagSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table, const FLlmChecks& Checks)
{
	FAutomationTestBase* TestPtr = &Test;
	TSharedRef<double> TimeA = MakeShared<double>(Checks.TimeNear);
	Steps.Add({ TEXT("query the allocations active at an LLM sample time"), 1.0, [TestPtr, Table, TimeA]()
		{
			*TimeA = GetLlmSampleTimeNear(*TimeA);
			TestPtr->AddInfo(FString::Printf(TEXT("Time marker A: %.6f s"), *TimeA));
			const double Markers[4] = { *TimeA, 0.0, 0.0, 0.0 };
			Table->RunQuery(ERule::aAf, Markers);
			return true;
		} });
	Steps.Add({ TEXT("the query"), Table->QueryStepTimeoutSeconds, [Table]() { return Table->IsSettled(); } });
	Steps.Add({ TEXT("group the allocations by LLM tag"), 1.0, [Table]()
		{
			SetGroupings(*Table->View, [](const FTreeNodeGrouping& Grouping) { return Grouping.Is<FMemAllocGroupingByTag>(); });
			Table->Changed();
			return true;
		} });
	Steps.Add({ TEXT("LLM tag values against the allocations grouped by tag"), Table->QueryStepTimeoutSeconds, [TestPtr, Table, TimeA, Checks]()
		{
			if (!Table->IsSettled())
			{
				return false;
			}
			const FTableTreeNodePtr All = Table->GetAllNode();
			if (!TestPtr->TestTrue(TEXT("The Allocs Table lists allocations"), All.IsValid()))
			{
				return true;
			}

			enum class ETagCheck { Match, Presence, LogOnly };
			auto CheckTag = [TestPtr, &All, TimeA](const FString& Tag, ETagCheck Check)
			{
				const FLlmTagValue Llm = GetLlmTagValue(TEXT("Default"), Tag, *TimeA);
				const FBaseTreeNodePtr Node = FindTagNode(All, Tag);
				const double TableSize = GetAggregatedSize(Node);
				TestPtr->AddInfo(FString::Printf(TEXT("%s: LLM %.3f MiB, Allocs Table %.3f MiB"), *Tag, (double)Llm.Value / OneMiB, TableSize / OneMiB));
				if (Check != ETagCheck::Match)
				{
					for (const FString& Child : GetLlmChildTags(TEXT("Default"), Tag))
					{
						const FLlmTagValue ChildLlm = GetLlmTagValue(TEXT("Default"), Child, *TimeA);
						const FBaseTreeNodePtr ChildNode = FindTagNode(All, Child);
						TestPtr->AddInfo(FString::Printf(TEXT("  LLM child %s: LLM %.3f MiB, Allocs Table %s"), *Child, (double)ChildLlm.Value / OneMiB,
							ChildNode.IsValid() ? *FString::Printf(TEXT("%.3f MiB"), GetAggregatedSize(ChildNode) / OneMiB) : TEXT("no node")));
					}
				}
				if (Check == ETagCheck::LogOnly)
				{
					return;
				}
				if (TestPtr->TestTrue(FString::Printf(TEXT("%s: the LLM graph has a value at marker A"), *Tag), Llm.bHasValue)
					&& TestPtr->TestTrue(FString::Printf(TEXT("%s: the Allocs Table has the tag's allocations"), *Tag), Node.IsValid()))
				{
					if (Check == ETagCheck::Match)
					{
						TestPtr->TestTrue(FString::Printf(
							TEXT("%s: the LLM graph and the Allocs Table differ by no more than 1 MiB (LLM %.3f MiB, table %.3f MiB)"),
							*Tag, (double)Llm.Value / OneMiB, TableSize / OneMiB),
							FMath::Abs((double)Llm.Value - TableSize) <= OneMiB);
					}
					// The 1 MiB bound alone passes for a small tag even when its group is empty.
					TestPtr->TestTrue(FString::Printf(TEXT("%s: the Allocs Table group has allocations when LLM reports memory"), *Tag),
						Llm.Value <= 0 || TableSize > 0.0);
				}
			};
			for (const FString& Tag : Checks.MatchingTags)
			{
				CheckTag(Tag, ETagCheck::Match);
			}
			for (const FString& Tag : Checks.PresenceTags)
			{
				CheckTag(Tag, ETagCheck::Presence);
			}
			for (const FString& Tag : Checks.DiagnosticTags)
			{
				CheckTag(Tag, ETagCheck::LogOnly);
			}

			const FLlmTagValue TrackedTotal = GetLlmTagValue(TEXT("Default"), TEXT("TrackedTotal"), *TimeA);
			const double AllSize = GetAggregatedSize(All);
			TestPtr->AddInfo(FString::Printf(TEXT("All: %.3f MiB; LLM TrackedTotal %.3f MiB"), AllSize / OneMiB, (double)TrackedTotal.Value / OneMiB));
			TestPtr->TestTrue(TEXT("TrackedTotal: the LLM graph has a value at marker A"), TrackedTotal.bHasValue);
			TestPtr->TestTrue(TEXT("The total allocated in the Allocs Table is higher than LLM TrackedTotal"), AllSize > (double)TrackedTotal.Value);

			for (const FString& Tag : Checks.TableTags)
			{
				TestPtr->TestTrue(FString::Printf(TEXT("The Allocs Table has a %s group"), *Tag), FindTagNode(All, Tag).IsValid());
			}
			for (const FString& Tag : Checks.NoLlmTags)
			{
				TestPtr->TestFalse(FString::Printf(TEXT("The LLM Tags list has no %s tag"), *Tag),
					GetLlmTagValue(TEXT("Default"), Tag, *TimeA).bFound);
			}

			const FLlmTagValue Unused = GetLlmTagValue(TEXT("Default"), TEXT("FMallocUnused"), *TimeA);
			TestPtr->TestTrue(TEXT("FMallocUnused has an LLM graph"), Unused.bFound && Unused.bHasValue);
			TestPtr->TestFalse(TEXT("The Allocs Table has no FMallocUnused group"), FindTagNode(All, TEXT("FMallocUnused")).IsValid());

			const FBaseTreeNodePtr Untagged = FindTagNode(All, TEXT("Untagged"));
			if (Untagged.IsValid())
			{
				CheckTag(TEXT("Untagged"), ETagCheck::Match);
				TArray<FBaseTreeNodePtr> Leaves;
				CollectLeaves(Untagged, Leaves);
				TMap<FString, int32> TraceAndInsights;
				for (const FBaseTreeNodePtr& Leaf : Leaves)
				{
					const FString Function = Leaf->As<FMemAllocNode>().GetTopFunction(FMemAllocNode::AllocCallstack).ToString();
					if (IsTraceOrInsightsFunction(Function))
					{
						TraceAndInsights.FindOrAdd(Function)++;
					}
				}
				for (const TPair<FString, int32>& Pair : TraceAndInsights)
				{
					const FString Message = FString::Printf(TEXT("Untagged has %d allocations whose top function names Trace or Insights: %s"),
						Pair.Value, *Pair.Key);
					if (Checks.bUntaggedTraceFunctionsFail)
					{
						TestPtr->AddError(Message);
					}
					else
					{
						TestPtr->AddInfo(Message);
					}
				}
			}
			return true;
		}, EStepKind::Check });
}

void AddModulesSortingSteps(FAutomationTestBase& Test, TArray<FStep>& Steps)
{
	FAutomationTestBase* TestPtr = &Test;
	TSharedRef<FModulesList> Modules = MakeShared<FModulesList>();
	struct FOrderChecks
	{
		int32 Clicks = 0;
		int32 ClicksWithDifferentValues = 0;
	};
	TSharedRef<FOrderChecks> OrderChecks = MakeShared<FOrderChecks>();
	Steps.Add({ TEXT("show the Modules view"), 1.0, []()
		{
			FMemoryProfilerManager::Get()->ShowHideModulesView(true);
			return true;
		} });
	Steps.Add({ TEXT("the Modules view to list modules"), 30.0, [Modules]() { return Modules->Refresh() && Modules->Rows.Num() >= 2; } });

	for (const FModulesColumn& Column : GetModulesColumns())
	{
		for (int32 Click = 1; Click <= 2; ++Click)
		{
			TSharedRef<TPair<EColumnSortMode::Type, int32>> Clicked = MakeShared<TPair<EColumnSortMode::Type, int32>>(EColumnSortMode::None, 0);
			const EColumnSortMode::Type Expected = Click == 1 ? Column.FirstClick
				: (Column.FirstClick == EColumnSortMode::Ascending ? EColumnSortMode::Descending : EColumnSortMode::Ascending);
			const FString Direction = Expected == EColumnSortMode::Ascending ? TEXT("ascending") : TEXT("descending");
			Steps.Add({ FString::Printf(TEXT("click the %s header (click %d)"), *Column.Label, Click), 1.0, [TestPtr, Modules, Column, Clicked]()
				{
					if (TestPtr->TestTrue(FString::Printf(TEXT("%s: the Modules view shows the column"), *Column.Label),
						Modules->Refresh() && Modules->GetVisibleColumnIndex(Column.Id) != INDEX_NONE))
					{
						Clicked->Key = Modules->ClickHeader(Column.Id);
					}
					return true;
				}, EStepKind::Check });
			Steps.Add({ FString::Printf(TEXT("the Modules view sorted by %s, %s"), *Column.Label, *Direction), 10.0, [TestPtr, Modules, Column,
				Clicked, Expected, Direction, Click, OrderChecks]()
				{
					if (Clicked->Key == EColumnSortMode::None)
					{
						return true;
					}
					if (++Clicked->Value < 5 || !Modules->Refresh())
					{
						return false;
					}
					const SHeaderRow::FColumn* HeaderColumn = Modules->FindColumn(Column.Id);
					TestPtr->TestTrue(FString::Printf(TEXT("%s, click %d: the column is sorted %s"), *Column.Label, Click, *Direction),
						Clicked->Key == Expected && HeaderColumn && HeaderColumn->SortMode.Get() == Expected);
					const int32 CellIndex = Modules->GetVisibleColumnIndex(Column.Id);
					int32 OutOfOrder = 0;
					int32 Compared = 0;
					bool bValuesDiffer = false;
					for (int32 Row = 1; Row < Modules->Rows.Num(); ++Row)
					{
						const TArray<FString>& Previous = Modules->Rows[Row - 1];
						const TArray<FString>& Current = Modules->Rows[Row];
						if (!Previous.IsValidIndex(CellIndex) || !Current.IsValidIndex(CellIndex))
						{
							continue;
						}
						const int32 Order = Column.Compare(Previous[CellIndex], Current[CellIndex]);
						++Compared;
						bValuesDiffer = bValuesDiffer || Order != 0;
						OutOfOrder += (Expected == EColumnSortMode::Ascending ? Order > 0 : Order < 0) ? 1 : 0;
					}
					TestPtr->TestTrue(FString::Printf(TEXT("%s, click %d: adjacent rows are compared"), *Column.Label, Click), Compared > 0);
					++OrderChecks->Clicks;
					OrderChecks->ClicksWithDifferentValues += bValuesDiffer ? 1 : 0;
					if (!bValuesDiffer)
					{
						TestPtr->AddInfo(FString::Printf(TEXT("%s, click %d: every row shows the same value, so the order can't be checked"),
							*Column.Label, Click));
					}
					if (Column.Id == ModulesViewColumns::SymbolsFileColumnName)
					{
						// Symbols File cells hold the recording machine's paths.
						TestPtr->AddInfo(FString::Printf(TEXT("%s, click %d: %d rows shown"), *Column.Label, Click, Modules->Rows.Num()));
					}
					else
					{
						TestPtr->AddInfo(FString::Printf(TEXT("%s, click %d: %d rows shown, first '%s', last '%s'"), *Column.Label, Click,
							Modules->Rows.Num(),
							Modules->Rows.Num() > 0 && Modules->Rows[0].IsValidIndex(CellIndex) ? *Modules->Rows[0][CellIndex] : TEXT(""),
							Modules->Rows.Num() > 0 && Modules->Rows.Last().IsValidIndex(CellIndex) ? *Modules->Rows.Last()[CellIndex] : TEXT("")));
					}
					TestPtr->TestEqual(FString::Printf(TEXT("%s, click %d: rows shown out of %s order"), *Column.Label, Click, *Direction),
						OutOfOrder, 0);
					return true;
				}, EStepKind::Check });
		}
	}
	Steps.Add({ TEXT("the number of header clicks whose row order was checked"), 1.0, [TestPtr, OrderChecks]()
		{
			TestPtr->TestTrue(FString::Printf(TEXT("At least half of the header clicks show rows with different values (%d of %d)"),
				OrderChecks->ClicksWithDifferentValues, OrderChecks->Clicks), OrderChecks->ClicksWithDifferentValues * 2 >= OrderChecks->Clicks);
			return true;
		}, EStepKind::Check });
}

} // namespace UE::Insights::Automation::MemoryTests

#endif // WITH_AUTOMATION_TESTS
