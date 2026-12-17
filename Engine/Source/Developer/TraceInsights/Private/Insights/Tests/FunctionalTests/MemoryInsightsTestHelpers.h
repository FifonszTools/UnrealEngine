// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/CriticalSection.h"
#include "Misc/OutputDevice.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "Widgets/Views/SHeaderRow.h"
#include "Widgets/Views/STableViewBase.h"

#include "TraceServices/Model/AllocationsProvider.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Modules.h"

#include "InsightsCore/Table/ViewModels/TableTreeNode.h"
#include "InsightsCore/Table/ViewModels/TreeNodeGrouping.h"
#include "InsightsCore/Table/Widgets/STableTreeView.h"

#include "Insights/MemoryProfiler/ViewModels/MemorySharedState.h"
#include "Insights/MemoryProfiler/Widgets/SMemAllocTableTreeView.h"

namespace UE::Insights::Automation::MemoryTests
{

using ERule = TraceServices::IAllocationsProvider::EQueryRule;

constexpr double OpenTimeoutSeconds = 300.0;
constexpr double QueryTimeoutSeconds = 600.0;
constexpr double OneMiB = 1024.0 * 1024.0;
constexpr int64 FilterMinSize = 1024;

////////////////////////////////////////////////////////////////////////////////////////////////////

enum class EStepKind
{
	/** A failure or a timeout skips the later steps, except Cleanup steps. */
	Setup,
	/** A failure doesn't skip later steps; a timeout does. */
	Check,
	Cleanup,
};

struct FStep
{
	FString Description;
	double TimeoutSeconds = 1.0;
	TFunction<bool()> TryComplete;
	EStepKind Kind = EStepKind::Setup;
};

/** One step per frame, so Slate ticks between steps. */
void RunSteps(FAutomationTestBase& Test, TArray<FStep> InSteps);

/** Removes itself from GLog when destroyed, in case the step that removes it never runs. */
class FLogCapture final : public FOutputDevice
{
public:
	FLogCapture() = default;
	FLogCapture(const FLogCapture&) = delete;
	FLogCapture(FLogCapture&&) = delete;
	FLogCapture& operator=(const FLogCapture&) = delete;
	FLogCapture& operator=(FLogCapture&&) = delete;
	virtual ~FLogCapture() override;

	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override;
	virtual bool CanBeUsedOnAnyThread() const override { return true; }
	virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

	TArray<FString> GetLines() const;
	void Reset();

private:
	mutable FCriticalSection CriticalSection;
	TArray<FString> Lines;
};

TArray<int64> FindLoggedCounts(const FLogCapture& Log, const TCHAR* Prefix, const TCHAR* Suffix);

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<const TraceServices::IAnalysisSession> GetSession();
bool IsSessionOf(const FString& TracePath);
bool IsAnalyzed(const FString& TracePath);
void StartAnalysis(const FString& TracePath);
MemoryProfiler::FMemorySharedState* GetMemorySharedState();
bool IsMemoryInsightsReady(const FString& TracePath);
TraceServices::IModuleProvider::FStats GetSymbolStats();
FString GetViewerModeTracePath();

enum class ECacheCopy
{
	Original,
	Corrupted,
	None,
};

/** A copy of a trace in its own folder, so the source trace and its cache are never written to. */
struct FFixture
{
	FString Folder;
	FString TracePath;
	FString CachePath;
	FString PreviousTrace;
	/** The trace copied to reopen after this one, deleted with this copy if it is an earlier test's reopened copy. */
	FString ReopenedFrom;
	FString SmallTrace;
	TWeakPtr<const TraceServices::IAnalysisSession> ClosingSession;
};

bool CopyFixture(FAutomationTestBase& Test, FFixture& Fixture, const FString& SourceTrace, const FString& Folder, ECacheCopy CacheCopy);

void AddOpenCopySteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FFixture>& Fixture, const FString& SourceTrace,
	const FString& Folder, ECacheCopy CacheCopy, TFunction<void()> BeforeOpen = TFunction<void()>());

enum class EAfterClose
{
	ReopenCopyOfPrevious,
	OpenSmallTrace,
};

void AddCloseCopySteps(TArray<FStep>& Steps, const TSharedRef<FFixture>& Fixture, EAfterClose AfterClose);

/** Opens a copy of a small trace, so the copy's session is released and its symbol cache written. */
void AddSwitchToSmallTraceSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FFixture>& Fixture);

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<MemoryProfiler::FMemoryRuleSpec> FindRule(ERule Rule);

struct FAllocsTable
{
	TSharedPtr<MemoryProfiler::SMemAllocTableTreeView> View;
	/** Limit for each query step. A stuck query must time out inside the test run's own limit, so the cleanup steps still run. */
	double QueryStepTimeoutSeconds = QueryTimeoutSeconds;
	int32 FramesSinceChange = 0;
	int32 IdleFrames = 0;

	void Changed()
	{
		FramesSinceChange = 0;
		IdleFrames = 0;
	}

	bool IsSettled();
	void RunQuery(ERule Rule, const double (&TimeMarkers)[4]);
	FTableTreeNodePtr GetAllNode() const;
};

double GetAggregatedSize(const FBaseTreeNodePtr& Node);
double GetAggregatedCount(const FBaseTreeNodePtr& Node);
void CollectLeaves(const FBaseTreeNodePtr& Node, TArray<FBaseTreeNodePtr>& OutLeaves, int32 MaxLeaves = MAX_int32);
FBaseTreeNodePtr FindTagNode(const FBaseTreeNodePtr& Node, const FString& TagFullName);
void SetGroupings(MemoryProfiler::SMemAllocTableTreeView& View, TFunctionRef<bool(const FTreeNodeGrouping&)> IsSecondGrouping);
void FindWidgetsOfType(const TSharedRef<SWidget>& Widget, const FName& Type, TArray<TSharedRef<SWidget>>& OutWidgets);
bool SelectPreset(FAutomationTestBase& Test, MemoryProfiler::SMemAllocTableTreeView& View, const TSharedRef<ITableTreeViewPreset>& Preset);
TSharedPtr<SWidget> FindButtonWithToolTip(const TSharedRef<SWidget>& Root, const FString& ToolTip);
TArray<FString> GetTextBlockTexts(const TSharedRef<SWidget>& Root);
bool IsResolvedFunction(const FString& Function);
bool IsPlaceholder(const FString& Value);

/** Code of the trace system or Insights, not counting static initializers and module start-up, which run before LLM. */
bool IsTraceOrInsightsFunction(const FString& Function);

struct FProviderQuery
{
	TraceServices::IAllocationsProvider::FQueryHandle Handle = 0;
	bool bStarted = false;
	bool bDone = false;
	int64 Count = 0;
};

/** Skips heaps and swap entries, as the Allocs Table does. */
bool PollProviderQuery(FProviderQuery& Query, ERule Rule, const double (&TimeMarkers)[4]);
/** The provider keeps a query, finished or not, until it is cancelled. */
void ReleaseProviderQuery(FProviderQuery& Query);

struct FLlmTagValue
{
	bool bFound = false;
	bool bHasValue = false;
	int64 Value = 0;
};

/** The sample covering Time, as the graph shows it. */
FLlmTagValue GetLlmTagValue(const TCHAR* TrackerName, const FString& TagName, double Time);
TArray<FString> GetLlmChildTags(const TCHAR* TrackerName, const FString& TagName);

/** An LLM snapshot time, so the LLM and allocation values describe the same instant. */
double GetLlmSampleTimeNear(double Time);

struct FModulesColumn
{
	FName Id;
	FString Label;
	EColumnSortMode::Type FirstClick = EColumnSortMode::Ascending;
	TFunction<int32(const FString&, const FString&)> Compare;
};

TArray<FModulesColumn> GetModulesColumns();

struct FModulesList
{
	TSharedPtr<STableViewBase> List;
	TArray<TArray<FString>> Rows;

	bool Refresh();
	int32 GetVisibleColumnIndex(const FName& ColumnId) const;
	const SHeaderRow::FColumn* FindColumn(const FName& ColumnId) const;

	/** Same rule as SHeaderRow: the column's initial sort mode first, then the opposite one. */
	EColumnSortMode::Type ClickHeader(const FName& ColumnId) const;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

struct FRuleQuery
{
	ERule Rule = ERule::aAf;
	double Markers[4] = { 0.0, 0.0, 0.0, 0.0 };
	/** No allocations, in the Allocs Table and in the provider alike, is a warning instead of a failure. */
	bool bMayBeEmpty = false;
};

struct FLlmChecks
{
	double TimeNear = 60.0;
	/** The LLM value must be within 1 MiB of the tag's Allocs Table group. */
	TArray<FString> MatchingTags;
	/** Like MatchingTags without the 1 MiB check: the LLM graph has a value and the Allocs Table has the tag's allocations. */
	TArray<FString> PresenceTags;
	/** Values are logged only. */
	TArray<FString> DiagnosticTags;
	/** The Allocs Table must have a group for these tags. */
	TArray<FString> TableTags;
	/** The LLM Tags list must not have these tags. */
	TArray<FString> NoLlmTags;
	/** Untagged allocations whose top function names Trace or Insights fail the test instead of being logged. */
	bool bUntaggedTraceFunctionsFail = false;
};

void AddOpenAllocsTableStep(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table);
void AddCloseAllocsTableStep(TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table);
void AddQuerySteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table, const TArray<FRuleQuery>& Queries);
void AddPresetSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table);
void AddFilterSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table);
void AddLlmTagSteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FAllocsTable>& Table, const FLlmChecks& Checks);
void AddModulesSortingSteps(FAutomationTestBase& Test, TArray<FStep>& Steps);

} // namespace UE::Insights::Automation::MemoryTests

#endif // WITH_AUTOMATION_TESTS
