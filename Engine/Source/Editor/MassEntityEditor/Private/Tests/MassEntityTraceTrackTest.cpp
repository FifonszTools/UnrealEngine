// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && UE_MASS_TRACE_ANALYSIS_ENABLED

#include "Common/ProviderLock.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Mass/Debugger.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityHandle.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityTrace.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "Trace/DataStream.h"
#include "Trace/MassArchetypeTrack.h"
#include "Trace/MassEntitiesContainerTrack.h"
#include "Trace/MassEntityEventCache.h"
#include "Trace/MassEntityTrack.h"
#include "Trace/MassTraceTypes.h"
#include "Trace/Trace.h"
#include "TraceServices/AnalysisService.h"
#include "TraceServices/AnalyzerFactories.h"
#include "TraceServices/ITraceServicesModule.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Frames.h"

namespace UE::Mass::Trace::Tests
{

/** Minimal game-frame provider so FEntityEventCache::Update indexes events in synthetic unit-test sessions. */
class FTestFrameProvider final : public TraceServices::IFrameProvider
{
public:
	FTestFrameProvider()
	{
		Frames.Add({ 0, 0.0, 1.0, TraceFrameType_Game });
		Frames.Add({ 1, 100.0, 101.0, TraceFrameType_Game });
		FrameStartTimes.Add(0.0);
		FrameStartTimes.Add(100.0);
	}

	virtual uint64 GetFrameCount(const ETraceFrameType FrameType) const override
	{
		return FrameType == TraceFrameType_Game ? static_cast<uint64>(Frames.Num()) : 0;
	}

	virtual void EnumerateFrames(
		const ETraceFrameType FrameType
		, const uint64 Start
		, const uint64 End
		, TFunctionRef<void(const TraceServices::FFrame&)> Callback) const override
	{
		if (FrameType != TraceFrameType_Game)
		{
			return;
		}
		const uint64 ClampedEnd = FMath::Min(End, static_cast<uint64>(Frames.Num()));
		for (uint64 Idx = Start; Idx < ClampedEnd; ++Idx)
		{
			Callback(Frames[static_cast<int32>(Idx)]);
		}
	}

	virtual void EnumerateFrames(
		const ETraceFrameType FrameType
		, const double StartTime
		, const double EndTime
		, TFunctionRef<void(const TraceServices::FFrame&)> Callback) const override
	{
		if (FrameType != TraceFrameType_Game)
		{
			return;
		}
		for (const TraceServices::FFrame& Frame : Frames)
		{
			if (Frame.EndTime >= StartTime && Frame.StartTime <= EndTime)
			{
				Callback(Frame);
			}
		}
	}

	virtual const TArray64<double>& GetFrameStartTimes(const ETraceFrameType FrameType) const override
	{
		static const TArray64<double> Empty;
		return FrameType == TraceFrameType_Game ? FrameStartTimes : Empty;
	}

	virtual bool GetFrameFromTime(const ETraceFrameType FrameType, const double Time, TraceServices::FFrame& OutFrame) const override
	{
		if (FrameType != TraceFrameType_Game || Frames.IsEmpty())
		{
			return false;
		}
		OutFrame = Time >= 100.0 ? Frames[1] : Frames[0];
		return true;
	}

	virtual const TraceServices::FFrame* GetFrame(const ETraceFrameType FrameType, const uint64 Index) const override
	{
		if (FrameType != TraceFrameType_Game || Index >= static_cast<uint64>(Frames.Num()))
		{
			return nullptr;
		}
		return &Frames[static_cast<int32>(Index)];
	}

	virtual uint32 GetFrameNumberForTimestamp(const ETraceFrameType FrameType, const double Time) const override
	{
		if (FrameType != TraceFrameType_Game)
		{
			return 0;
		}
		return Time >= 100.0 ? 1u : 0u;
	}

private:
	TArray<TraceServices::FFrame> Frames;
	TArray64<double> FrameStartTimes;
};

static TSharedPtr<TraceServices::IAnalysisSession> CreateTestSession()
{
	TSharedPtr<TraceServices::IAnalysisSession> Session = TraceServices::CreateAnalysisSession(0, TEXT("MassTraceUnitTest"), nullptr);
	if (Session.IsValid())
	{
		Session->AddProvider(TraceServices::GetFrameProviderName(), MakeShared<FTestFrameProvider>());
		SetupMassTraceAnalysis(*Session);
	}
	return Session;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMassEntityEventCacheOwnerFilterTest
	, "System.Mass.Editor.Trace.OwnerIdFiltering"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassEntityEventCacheOwnerFilterTest::RunTest(const FString& /*Parameters*/)
{
	const TSharedPtr<TraceServices::IAnalysisSession> Session = CreateTestSession();
	TestNotNull(TEXT("Analysis session created"), Session.Get());
	if (!Session.IsValid())
	{
		return false;
	}

	constexpr uint64 OwnerA = 0x1001;
	constexpr uint64 OwnerB = 0x2002;
	constexpr uint64 EmptyOwner = 0x3003;
	constexpr uint64 ArchA = 0xA001;
	constexpr uint64 ArchB = 0xB002;
	// Intentionally reuse the exact same entity handle number in both owners to verify per-owner isolation.
	const uint64 SharedEntityId = FMassEntityHandle(1, 1).AsNumber();

	{
		IEditableMassTraceProvider& EditableProvider = EditMassTraceProvider(*Session);
		TraceServices::FProviderEditScopeLock EditLock(EditableProvider);
		EditableProvider.BulkAddEntity(1.0, 1.0, MakeConstArrayView(&SharedEntityId, 1), MakeConstArrayView(&ArchA, 1), OwnerA);
		EditableProvider.BulkAddEntity(2.0, 2.0, MakeConstArrayView(&SharedEntityId, 1), MakeConstArrayView(&ArchB, 1), OwnerB);
		EditableProvider.BulkDestroyEntity(3.0, 3.0, MakeConstArrayView(&SharedEntityId, 1), OwnerB);
	}

	FEntityEventCache Cache;
	const IMassTraceProvider& Provider = ReadMassTraceProvider(*Session);
	Cache.Update(Provider, Session.ToSharedRef());

	TestTrue(TEXT("OwnerA sees ArchA"), Cache.GetActiveArchetypeIds(OwnerA).Contains(ArchA));
	TestFalse(TEXT("OwnerA does not see ArchB"), Cache.GetActiveArchetypeIds(OwnerA).Contains(ArchB));
	TestTrue(TEXT("OwnerB sees ArchB"), Cache.GetActiveArchetypeIds(OwnerB).Contains(ArchB));
	TestFalse(TEXT("OwnerB does not see ArchA"), Cache.GetActiveArchetypeIds(OwnerB).Contains(ArchA));
	TestFalse(TEXT("Destroyed sentinel ArchetypeID 0 is excluded from active archetypes")
		, Cache.GetActiveArchetypeIds(OwnerB).Contains(0));
	TestNull(TEXT("Destroyed sentinel ArchetypeID 0 is excluded from ArchetypeEntities")
		, Cache.GetEntitiesForArchetype(0, OwnerB));
	TestEqual(TEXT("EmptyOwner has zero active archetypes"), Cache.GetActiveArchetypeIds(EmptyOwner).Num(), 0);
	TestEqual(TEXT("EmptyOwner sees no events in a tagged trace"), Cache.GetEntityEvents(SharedEntityId, EmptyOwner).Num(), 0);
	TestEqual(TEXT("CountOwnersForEntity reports both owners for shared handle"), Cache.CountOwnersForEntity(SharedEntityId), 2);
	TestEqual(TEXT("CountOwnersForEntity reports 0 for absent handle"), Cache.CountOwnersForEntity(FMassEntityHandle(99, 1).AsNumber()), 0);

	const TConstArrayView<FEntityEventCache::FCachedEntityEventRecord> EventsA = Cache.GetEntityEvents(SharedEntityId, OwnerA);
	const TConstArrayView<FEntityEventCache::FCachedEntityEventRecord> EventsB = Cache.GetEntityEvents(SharedEntityId, OwnerB);
	TestEqual(TEXT("OwnerA sees only its 1 event for shared handle"), EventsA.Num(), 1);
	TestEqual(TEXT("OwnerB sees only its 2 events for shared handle"), EventsB.Num(), 2);
	if (EventsA.Num() == 1)
	{
		TestEqual(TEXT("OwnerA event has ArchA"), EventsA[0].ArchetypeID, ArchA);
	}
	if (EventsB.Num() == 2)
	{
		TestEqual(TEXT("OwnerB first event has ArchB"), EventsB[0].ArchetypeID, ArchB);
		TestEqual(TEXT("OwnerB second event is Destroyed"), EventsB[1].Operation, EEntityEventType::Destroyed);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMassEntityEventCacheLegacyFallbackTest
	, "System.Mass.Editor.Trace.LegacyOwnerIdFallback"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassEntityEventCacheLegacyFallbackTest::RunTest(const FString& /*Parameters*/)
{
	const TSharedPtr<TraceServices::IAnalysisSession> Session = CreateTestSession();
	TestNotNull(TEXT("Analysis session created"), Session.Get());
	if (!Session.IsValid())
	{
		return false;
	}

	constexpr uint64 ArchLegacy = 0xC001;
	const uint64 EntityId = FMassEntityHandle(5, 2).AsNumber();

	{
		IEditableMassTraceProvider& EditableProvider = EditMassTraceProvider(*Session);
		TraceServices::FProviderEditScopeLock EditLock(EditableProvider);
		// Legacy trace: OwnerId defaults to 0.
		EditableProvider.BulkAddEntity(1.0, 1.0, MakeConstArrayView(&EntityId, 1), MakeConstArrayView(&ArchLegacy, 1));
	}

	FEntityEventCache Cache;
	const IMassTraceProvider& Provider = ReadMassTraceProvider(*Session);
	Cache.Update(Provider, Session.ToSharedRef());

	constexpr uint64 QueriedSubsystemId = 0x9999;
	TestTrue(TEXT("Legacy trace returns active archetypes for queried subsystem")
		, Cache.GetActiveArchetypeIds(QueriedSubsystemId).Contains(ArchLegacy));
	TestNotNull(TEXT("Legacy trace returns archetype entities for queried subsystem")
		, Cache.GetEntitiesForArchetype(ArchLegacy, QueriedSubsystemId));
	TestEqual(TEXT("Legacy trace returns entity events for queried subsystem"), Cache.GetEntityEvents(EntityId, QueriedSubsystemId).Num(), 1);
	TestEqual(TEXT("Legacy trace reports single owner for entity"), Cache.CountOwnersForEntity(EntityId), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMassEntityTrackDisplayNameTest
	, "System.Mass.Editor.Trace.EntityTrackDisplayName"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassEntityTrackDisplayNameTest::RunTest(const FString& /*Parameters*/)
{
	const TSharedRef<FEntityEventCache> Cache = MakeShared<FEntityEventCache>();
	const FMassEntityHandle Handle(42, 7);
	const uint64 EntityId = Handle.AsNumber();

	const TSharedRef<FEntityTrack> StandaloneTrack = MakeShared<FEntityTrack>(EntityId, Cache);
	TestEqual(TEXT("Standalone FEntityTrack keeps Composition default label")
		, StandaloneTrack->GetDisplayName().ToString(), FString(TEXT("Composition")));

	const FText CustomLabel = FText::FromString(FString::Printf(TEXT("Entity [%d:%d]"), Handle.Index, Handle.SerialNumber));
	const TSharedRef<FEntityTrack> ChildTrack = MakeShared<FEntityTrack>(EntityId, Cache, CustomLabel, 0x1001);
	TestEqual(TEXT("Child FEntityTrack uses provided entity handle label"), ChildTrack->GetDisplayName().ToString(), FString(TEXT("Entity [42:7]")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMassEntitiesContainerTrackCreatorsTest
	, "System.Mass.Editor.Trace.EntitiesContainerTrackCreators"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassEntitiesContainerTrackCreatorsTest::RunTest(const FString& /*Parameters*/)
{
	const TSharedRef<FEntityEventCache> SharedCache = MakeShared<FEntityEventCache>();
	const FEntitiesContainerTrackCreator WorldCreator(
		FName("MassEntitySubsystem"), FName("MassEntities"), SharedCache);
	const FEntitiesContainerTrackCreator EditorCreator(
		FName("MassEntityEditorSubsystem"), FName("MassEditorEntities"), SharedCache);

	TestEqual(TEXT("World creator targets MassEntitySubsystem")
		, WorldCreator.GetTargetTypeName(), FName("MassEntitySubsystem"));
	TestEqual(TEXT("World creator uses MassEntities name")
		, WorldCreator.GetName(), FName("MassEntities"));

	TestEqual(TEXT("Editor creator targets MassEntityEditorSubsystem")
		, EditorCreator.GetTargetTypeName(), FName("MassEntityEditorSubsystem"));
	TestEqual(TEXT("Editor creator uses unique MassEditorEntities name")
		, EditorCreator.GetName(), FName("MassEditorEntities"));

	TArray<RewindDebugger::FRewindDebuggerTrackType> WorldTypes;
	WorldCreator.GetTrackTypes(WorldTypes);
	TArray<RewindDebugger::FRewindDebuggerTrackType> EditorTypes;
	EditorCreator.GetTrackTypes(EditorTypes);
	TestEqual(TEXT("World creator registers 1 track type"), WorldTypes.Num(), 1);
	TestEqual(TEXT("Editor creator registers 1 track type"), EditorTypes.Num(), 1);
	if (WorldTypes.Num() == 1 && EditorTypes.Num() == 1)
	{
		TestEqual(TEXT("Both creators share the MassEntities filter type")
			, WorldTypes[0].Name, EditorTypes[0].Name);
	}

	const TSharedRef<FEntitiesContainerTrack> EditorTrack =
		MakeShared<FEntitiesContainerTrack>(0x1001, SharedCache, EditorCreator.GetName());
	TestEqual(TEXT("Created container track name matches creator name")
		, EditorTrack->GetName(), EditorCreator.GetName());
	TestFalse(TEXT("Empty container track reports no debug data"), EditorTrack->HasDebugData());

	const TSharedRef<FArchetypeTrack> ArchetypeTrack = MakeShared<FArchetypeTrack>(0xA001, 0x1001, SharedCache);
	TestEqual(TEXT("Archetype track uses static MassArchetype name")
		, ArchetypeTrack->GetName(), FName("MassArchetype"));
	TestEqual(TEXT("Archetype track ObjectId reports owning subsystem ID")
		, ArchetypeTrack->GetUObjectId(), static_cast<uint64>(0x1001));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMassArchetypeTrackWindowsTest
	, "System.Mass.Editor.Trace.ArchetypeTrackWindows"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassArchetypeTrackWindowsTest::RunTest(const FString& /*Parameters*/)
{
	const TSharedPtr<TraceServices::IAnalysisSession> Session = CreateTestSession();
	TestNotNull(TEXT("Analysis session created"), Session.Get());
	if (!Session.IsValid())
	{
		return false;
	}

	constexpr uint64 OwnerA = 0x1001;
	constexpr uint64 OwnerEmpty = 0x2002;
	constexpr uint64 ArchA = 0xA001;
	constexpr uint64 ArchB = 0xB002;
	const uint64 Entity1 = FMassEntityHandle(1, 1).AsNumber();
	const uint64 Entity2 = FMassEntityHandle(2, 1).AsNumber();
	const uint64 Entity3 = FMassEntityHandle(3, 1).AsNumber();

	{
		IEditableMassTraceProvider& EditableProvider = EditMassTraceProvider(*Session);
		TraceServices::FProviderEditScopeLock EditLock(EditableProvider);
		// Entity 1: enter ArchA at 1.0, move to ArchB at 4.0, return to ArchA at 10.0, destroyed at 12.0.
		EditableProvider.BulkAddEntity(1.0, 1.0, MakeConstArrayView(&Entity1, 1), MakeConstArrayView(&ArchA, 1), OwnerA);
		EditableProvider.BulkMoveEntity(4.0, 4.0, MakeConstArrayView(&Entity1, 1), MakeConstArrayView(&ArchB, 1), OwnerA);
		EditableProvider.BulkMoveEntity(10.0, 10.0, MakeConstArrayView(&Entity1, 1), MakeConstArrayView(&ArchA, 1), OwnerA);
		EditableProvider.BulkDestroyEntity(12.0, 12.0, MakeConstArrayView(&Entity1, 1), OwnerA);

		// Entity 2: enter ArchA at 3.0, destroyed at 6.0 (overlaps Entity 1's [1.0, 4.0] -> merged [1.0, 6.0]).
		EditableProvider.BulkAddEntity(3.0, 3.0, MakeConstArrayView(&Entity2, 1), MakeConstArrayView(&ArchA, 1), OwnerA);
		EditableProvider.BulkDestroyEntity(6.0, 6.0, MakeConstArrayView(&Entity2, 1), OwnerA);

		// Entity 3: enter ArchA at 15.0 and remain alive until RecordingEnd (20.0).
		EditableProvider.BulkAddEntity(15.0, 15.0, MakeConstArrayView(&Entity3, 1), MakeConstArrayView(&ArchA, 1), OwnerA);
	}

	FEntityEventCache Cache;
	const IMassTraceProvider& Provider = ReadMassTraceProvider(*Session);
	Cache.Update(Provider, Session.ToSharedRef());

	constexpr double RecordingEnd = 20.0;
	TArray<TPair<double, double>> ArchAWindows;
	FArchetypeTrack::BuildMergedActivityWindows(Cache, ArchA, OwnerA, RecordingEnd, ArchAWindows);
	TestEqual(TEXT("ArchA produces 3 merged non-overlapping windows"), ArchAWindows.Num(), 3);
	if (ArchAWindows.Num() == 3)
	{
		TestEqual(TEXT("Merged window 0 start"), ArchAWindows[0].Key, 1.0);
		TestEqual(TEXT("Merged window 0 end"), ArchAWindows[0].Value, 6.0);
		TestEqual(TEXT("Re-entry window 1 start"), ArchAWindows[1].Key, 10.0);
		TestEqual(TEXT("Re-entry window 1 end"), ArchAWindows[1].Value, 12.0);
		TestEqual(TEXT("Open-ended window 2 start"), ArchAWindows[2].Key, 15.0);
		TestEqual(TEXT("Open-ended window 2 end"), ArchAWindows[2].Value, RecordingEnd);
	}

	TArray<TPair<double, double>> ArchBWindows;
	FArchetypeTrack::BuildMergedActivityWindows(Cache, ArchB, OwnerA, RecordingEnd, ArchBWindows);
	TestEqual(TEXT("ArchB produces 1 move-entered/move-left window"), ArchBWindows.Num(), 1);
	if (ArchBWindows.Num() == 1)
	{
		TestEqual(TEXT("ArchB window start"), ArchBWindows[0].Key, 4.0);
		TestEqual(TEXT("ArchB window end"), ArchBWindows[0].Value, 10.0);
	}

	TArray<TPair<double, double>> EmptyWindows;
	FArchetypeTrack::BuildMergedActivityWindows(Cache, ArchA, OwnerEmpty, RecordingEnd, EmptyWindows);
	TestEqual(TEXT("Unrelated owner produces 0 windows"), EmptyWindows.Num(), 0);

	return true;
}

#if UE_MASS_TRACE_ENABLED
namespace Private
{
static constexpr int32 MaxTraceWaitAttempts = 200;
static constexpr float TraceWaitStepSeconds = 0.01f;

static bool StartAndWaitForTrace(const FString& FilePath, FTraceAuxiliary::FOptions& TraceOptions)
{
	if (!FTraceAuxiliary::Start(FTraceAuxiliary::EConnectionType::File, *FilePath, TEXT("frame,mass"), &TraceOptions))
	{
		return false;
	}
	for (int32 Attempt = 0; Attempt < MaxTraceWaitAttempts && !UE::Trace::IsTracing(); ++Attempt)
	{
		UE::Trace::Update();
		FPlatformProcess::Sleep(TraceWaitStepSeconds);
	}
	return UE::Trace::IsTracing();
}

static bool StopAndWaitForTrace()
{
	UE::Trace::Update();
	bool bStopped = false;
	for (int32 Attempt = 0; Attempt < MaxTraceWaitAttempts && !bStopped; ++Attempt)
	{
		bStopped = FTraceAuxiliary::Stop();
		if (!bStopped)
		{
			UE::Trace::Update();
			FPlatformProcess::Sleep(TraceWaitStepSeconds);
		}
	}
	for (int32 Attempt = 0; Attempt < MaxTraceWaitAttempts && (UE::Trace::IsTracing() || FTraceAuxiliary::IsConnected()); ++Attempt)
	{
		UE::Trace::Update();
		FPlatformProcess::Sleep(TraceWaitStepSeconds);
	}
	return bStopped && !UE::Trace::IsTracing() && !FTraceAuxiliary::IsConnected();
}
} // namespace Private

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMassMultiRecordingEditorToggleTest
	, "System.Mass.Editor.Trace.MultiRecordingEditorToggle"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassMultiRecordingEditorToggleTest::RunTest(const FString& /*Parameters*/)
{
	if (FTraceAuxiliary::IsConnected())
	{
		AddInfo(TEXT("Skipping MultiRecordingEditorToggle because a trace session is already active."));
		return true;
	}

	IConsoleVariable* TraceEditorCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.TraceEditorWorlds"));
	TestNotNull(TEXT("mass.TraceEditorWorlds CVar exists"), TraceEditorCVar);
	if (TraceEditorCVar == nullptr)
	{
		return false;
	}

	const bool bSavedTraceEditor = TraceEditorCVar->GetBool();
	const EConsoleVariableFlags SavedPriority = static_cast<EConsoleVariableFlags>(TraceEditorCVar->GetFlags() & ECVF_SetByMask);
	const bool bSavedMassChannel = UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel);

	FTraceAuxiliary::FOptions TraceOptions;
	TraceOptions.bTruncateFile = true;
	TraceOptions.bExcludeTail = true;

	const TSharedRef<FMassEntityManager> EditorManager = MakeShareable(new FMassEntityManager(nullptr));
	EditorManager->SetTraceIsEditorWorld(true);
	constexpr uint64 TestOwnerId = 0xE001;
	EditorManager->SetTraceOwnerIdOverride(TestOwnerId);
	EditorManager->Initialize(FMassEntityManagerStorageInitParams{ TInPlaceType<FMassEntityManager_InitParams_Concurrent>() });

	const UScriptStruct* FragmentStruct = FTransformFragment::StaticStruct();
	const FMassArchetypeHandle ArchetypeHandle = EditorManager->CreateArchetype(MakeConstArrayView(&FragmentStruct, 1));
	const uint64 ArchetypeTraceId = FMassDebugger::GetArchetypeTraceID(ArchetypeHandle);
	TestTrue(TEXT("Archetype trace ID is non-zero"), ArchetypeTraceId != 0);

	const FString TempDir = FPaths::ProjectSavedDir() / TEXT("AutomationMassTraceTests");
	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);
	const FString GuidStr = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString TraceFile1 = TempDir / FString::Printf(TEXT("MassToggle_Rec1_%s.utrace"), *GuidStr);
	const FString TraceFile2 = TempDir / FString::Printf(TEXT("MassToggle_Rec2_%s.utrace"), *GuidStr);

	ON_SCOPE_EXIT
	{
		if (FTraceAuxiliary::IsConnected())
		{
			Private::StopAndWaitForTrace();
		}
		EditorManager->Deinitialize();
		TraceEditorCVar->Set(bSavedTraceEditor, SavedPriority == ECVF_SetByConstructor ? ECVF_SetByCode : SavedPriority);
		UE::Trace::ToggleChannel(TEXT("MassChannel"), bSavedMassChannel);
		IFileManager::Get().Delete(*TraceFile1, /*RequireExists=*/false);
		IFileManager::Get().Delete(*TraceFile2, /*RequireExists=*/false);
	};

	// Recording 1: start with mass.TraceEditorWorlds = 1 so the archetype is registered and stamped.
	TraceEditorCVar->Set(true, ECVF_SetByCode);
	TestTrue(TEXT("Recording 1 started"), Private::StartAndWaitForTrace(TraceFile1, TraceOptions));
	TRACE_BEGIN_FRAME(TraceFrameType_Game);
	FMassTrace::SetRecordingTime(*EditorManager, 1.0);
	const FMassEntityHandle EntityRec1 = EditorManager->CreateEntity(ArchetypeHandle);
	TRACE_END_FRAME(TraceFrameType_Game);
	TestTrue(TEXT("Recording 1 stopped"), Private::StopAndWaitForTrace());

	// Recording 2: start with mass.TraceEditorWorlds = 0, spawn one gated entity, then flip to 1 mid-recording.
	TraceEditorCVar->Set(false, ECVF_SetByCode);
	TestTrue(TEXT("Recording 2 started"), Private::StartAndWaitForTrace(TraceFile2, TraceOptions));
	TRACE_BEGIN_FRAME(TraceFrameType_Game);
	FMassTrace::SetRecordingTime(*EditorManager, 2.0);
	const FMassEntityHandle EntityWhileGated = EditorManager->CreateEntity(ArchetypeHandle);

	TraceEditorCVar->Set(true, ECVF_SetByCode);
	FMassTrace::SetRecordingTime(*EditorManager, 3.0);
	const FMassEntityHandle EntityAfterToggle = EditorManager->CreateEntity(ArchetypeHandle);
	TRACE_END_FRAME(TraceFrameType_Game);
	TestTrue(TEXT("Recording 2 stopped"), Private::StopAndWaitForTrace());

	ITraceServicesModule& TraceServicesModule = FModuleManager::LoadModuleChecked<ITraceServicesModule>("TraceServices");
	const TSharedPtr<TraceServices::IAnalysisService> AnalysisService = TraceServicesModule.GetAnalysisService();
	TestTrue(TEXT("TraceServices AnalysisService available"), AnalysisService.IsValid());
	if (!AnalysisService.IsValid())
	{
		return false;
	}

	// The automation runner holds an open trace region for this running test while IAnalysisService analyzes the captured files.
	AddExpectedMessage(TEXT("[Regions]"), EAutomationExpectedMessageFlags::Contains, 0);

	// Verify Recording 1 decoded archetype + entity.
	{
		const TSharedPtr<const TraceServices::IAnalysisSession> Session1 = AnalysisService->Analyze(*TraceFile1);
		TestTrue(TEXT("Session 1 analyzed"), Session1.IsValid());
		if (Session1.IsValid())
		{
			const IMassTraceProvider* Provider1 = Session1->ReadProvider<IMassTraceProvider>(GetProviderName());
			TestNotNull(TEXT("Session 1 has MassTraceProvider"), Provider1);
			if (Provider1 != nullptr)
			{
				{
					TraceServices::FProviderReadScopeLock ReadLock(*Provider1);
					const FArchetypeInfo* ArchInfo = Provider1->FindArchetypeById(ArchetypeTraceId);
					TestNotNull(TEXT("Recording 1 registered archetype info"), ArchInfo);
					if (ArchInfo != nullptr)
					{
						TestTrue(TEXT("Recording 1 archetype includes fragment metadata"), ArchInfo->Fragments.Num() > 0);
					}
				}
				FEntityEventCache Cache1;
				Cache1.Update(*Provider1, Session1.ToSharedRef());
				TestEqual(TEXT("Recording 1 captured EntityRec1 under TestOwnerId")
					, Cache1.GetEntityEvents(EntityRec1.AsNumber(), TestOwnerId).Num(), 1);
			}
		}
	}

	// Verify Recording 2 re-registered the archetype after mid-session toggle and excluded EntityWhileGated.
	{
		const TSharedPtr<const TraceServices::IAnalysisSession> Session2 = AnalysisService->Analyze(*TraceFile2);
		TestTrue(TEXT("Session 2 analyzed"), Session2.IsValid());
		if (Session2.IsValid())
		{
			const IMassTraceProvider* Provider2 = Session2->ReadProvider<IMassTraceProvider>(GetProviderName());
			TestNotNull(TEXT("Session 2 has MassTraceProvider"), Provider2);
			if (Provider2 != nullptr)
			{
				{
					TraceServices::FProviderReadScopeLock ReadLock(*Provider2);
					const FArchetypeInfo* ArchInfo = Provider2->FindArchetypeById(ArchetypeTraceId);
					TestNotNull(TEXT("Recording 2 re-registered archetype after mid-session toggle"), ArchInfo);
					if (ArchInfo != nullptr)
					{
						TestTrue(TEXT("Recording 2 archetype includes fragment metadata"), ArchInfo->Fragments.Num() > 0);
					}
				}
				FEntityEventCache Cache2;
				Cache2.Update(*Provider2, Session2.ToSharedRef());
				TestEqual(TEXT("Recording 2 excluded EntityWhileGated")
					, Cache2.GetEntityEvents(EntityWhileGated.AsNumber(), TestOwnerId).Num(), 0);
				TestEqual(TEXT("Recording 2 captured EntityAfterToggle under TestOwnerId")
					, Cache2.GetEntityEvents(EntityAfterToggle.AsNumber(), TestOwnerId).Num(), 1);
				TestTrue(TEXT("Recording 2 active archetypes contain ArchetypeTraceId")
					, Cache2.GetActiveArchetypeIds(TestOwnerId).Contains(ArchetypeTraceId));
			}
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMassBulkCreateAndDestroyChunksTest
	, "System.Mass.Editor.Trace.BulkCreateAndDestroyChunks"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassBulkCreateAndDestroyChunksTest::RunTest(const FString& /*Parameters*/)
{
	if (FTraceAuxiliary::IsConnected())
	{
		AddInfo(TEXT("Skipping BulkCreateAndDestroyChunks because a trace session is already active."));
		return true;
	}

	const bool bSavedMassChannel = UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel);

	FTraceAuxiliary::FOptions TraceOptions;
	TraceOptions.bTruncateFile = true;
	TraceOptions.bExcludeTail = true;

	constexpr uint64 TestOwnerId = 0xB001;
	constexpr uint64 OtherOwnerId = 0xB002;
	constexpr int32 EntityCount = 600; // Exceeds MaxEntitiesPerTraceEvent (512) to verify multi-chunk create and destroy.

	const TSharedRef<FMassEntityManager> Manager = MakeShareable(new FMassEntityManager(nullptr));
	Manager->SetTraceOwnerIdOverride(TestOwnerId);
	Manager->Initialize(FMassEntityManagerStorageInitParams{ TInPlaceType<FMassEntityManager_InitParams_Concurrent>() });

	const UScriptStruct* FragmentStruct = FTransformFragment::StaticStruct();
	const FMassArchetypeHandle ArchetypeHandle = Manager->CreateArchetype(MakeConstArrayView(&FragmentStruct, 1));
	const uint64 ArchetypeTraceId = FMassDebugger::GetArchetypeTraceID(ArchetypeHandle);
	TestTrue(TEXT("Archetype trace ID is non-zero"), ArchetypeTraceId != 0);

	const FString TempDir = FPaths::ProjectSavedDir() / TEXT("AutomationMassTraceTests");
	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);
	const FString GuidStr = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString TraceFile = TempDir / FString::Printf(TEXT("MassBulkChunks_%s.utrace"), *GuidStr);

	ON_SCOPE_EXIT
	{
		if (FTraceAuxiliary::IsConnected())
		{
			Private::StopAndWaitForTrace();
		}
		Manager->Deinitialize();
		UE::Trace::ToggleChannel(TEXT("MassChannel"), bSavedMassChannel);
		IFileManager::Get().Delete(*TraceFile, /*RequireExists=*/false);
	};

	TestTrue(TEXT("Bulk chunk trace started"), Private::StartAndWaitForTrace(TraceFile, TraceOptions));
	TRACE_BEGIN_FRAME(TraceFrameType_Game);
	FMassTrace::SetRecordingTime(*Manager, 1.0);
	TArray<FMassEntityHandle> Entities;
	Manager->BatchCreateEntities(ArchetypeHandle, EntityCount, Entities);
	TestEqual(TEXT("Created expected entity count"), Entities.Num(), EntityCount);

	FMassTrace::SetRecordingTime(*Manager, 2.0);
	Manager->BatchDestroyEntities(Entities);
	TRACE_END_FRAME(TraceFrameType_Game);
	TestTrue(TEXT("Bulk chunk trace stopped"), Private::StopAndWaitForTrace());

	ITraceServicesModule& TraceServicesModule = FModuleManager::LoadModuleChecked<ITraceServicesModule>("TraceServices");
	const TSharedPtr<TraceServices::IAnalysisService> AnalysisService = TraceServicesModule.GetAnalysisService();
	TestTrue(TEXT("TraceServices AnalysisService available"), AnalysisService.IsValid());
	if (!AnalysisService.IsValid())
	{
		return false;
	}

	AddExpectedMessage(TEXT("[Regions]"), EAutomationExpectedMessageFlags::Contains, 0);

	const TSharedPtr<const TraceServices::IAnalysisSession> Session = AnalysisService->Analyze(*TraceFile);
	TestTrue(TEXT("Bulk chunk trace session analyzed"), Session.IsValid());
	if (!Session.IsValid())
	{
		return false;
	}

	const IMassTraceProvider* Provider = Session->ReadProvider<IMassTraceProvider>(GetProviderName());
	TestNotNull(TEXT("Bulk chunk session has MassTraceProvider"), Provider);
	if (Provider == nullptr)
	{
		return false;
	}

	FEntityEventCache Cache;
	Cache.Update(*Provider, Session.ToSharedRef());

	TestTrue(TEXT("TestOwnerId contains ArchetypeTraceId"), Cache.GetActiveArchetypeIds(TestOwnerId).Contains(ArchetypeTraceId));
	TestEqual(TEXT("Unrelated owner has zero active archetypes"), Cache.GetActiveArchetypeIds(OtherOwnerId).Num(), 0);

	const TSet<uint64>* ArchetypeEntities = Cache.GetEntitiesForArchetype(ArchetypeTraceId, TestOwnerId);
	TestNotNull(TEXT("Archetype entity set exists under TestOwnerId"), ArchetypeEntities);
	if (ArchetypeEntities != nullptr)
	{
		TestEqual(TEXT("All 600 entities reached the analyzed trace across both chunks"), ArchetypeEntities->Num(), EntityCount);
	}

	int32 EntitiesWithCreateAndDestroy = 0;
	for (const FMassEntityHandle& Entity : Entities)
	{
		const TConstArrayView<FEntityEventCache::FCachedEntityEventRecord> Events = Cache.GetEntityEvents(Entity.AsNumber(), TestOwnerId);
		if (Events.Num() == 2
			&& Events[0].Operation == EEntityEventType::Created
			&& Events[0].ArchetypeID == ArchetypeTraceId
			&& Events[0].OwnerId == TestOwnerId
			&& Events[1].Operation == EEntityEventType::Destroyed
			&& Events[1].OwnerId == TestOwnerId)
		{
			++EntitiesWithCreateAndDestroy;
		}
	}
	TestEqual(TEXT("Every entity has Created and Destroyed events tagged with TestOwnerId"), EntitiesWithCreateAndDestroy, EntityCount);

	return true;
}
#endif // UE_MASS_TRACE_ENABLED

} // namespace UE::Mass::Trace::Tests

#endif // WITH_DEV_AUTOMATION_TESTS && UE_MASS_TRACE_ANALYSIS_ENABLED
