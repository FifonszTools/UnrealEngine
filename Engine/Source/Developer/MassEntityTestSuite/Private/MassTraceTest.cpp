// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityTestTypes.h"
#include "Mass/EntityTrace.h"

#if UE_MASS_TRACE_ENABLED

#include "HAL/IConsoleManager.h"
#include "MassEntitySubsystem.h"
#include "Misc/ScopeExit.h"
#include "ObjectTrace.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "Trace/Trace.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#include <atomic>

UE_DISABLE_OPTIMIZATION_SHIP

namespace FMassTraceTest
{

struct FTraceTestBase : FEntityTestBase
{
	bool bSavedTraceEditorWorlds = false;
	EConsoleVariableFlags SavedTraceEditorWorldsPriority = ECVF_SetByCode;
	bool bSavedMassChannelEnabled = false;
	UE::Mass::Trace::FGetOwnerTraceIdFn SavedOwnerHook = nullptr;

	virtual bool SetUp() override
	{
		if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.TraceEditorWorlds")))
		{
			bSavedTraceEditorWorlds = CVar->GetBool();
			const EConsoleVariableFlags Priority = static_cast<EConsoleVariableFlags>(CVar->GetFlags() & ECVF_SetByMask);
			SavedTraceEditorWorldsPriority = Priority == ECVF_SetByConstructor ? ECVF_SetByCode : Priority;
		}
		bSavedMassChannelEnabled = UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel);
		SavedOwnerHook = UE::Mass::Trace::GetOwnerTraceIdHook.load(std::memory_order_acquire);
		return FEntityTestBase::SetUp();
	}

	virtual void TearDown() override
	{
		UE::Mass::Trace::GetOwnerTraceIdHook.store(SavedOwnerHook, std::memory_order_release);
		if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.TraceEditorWorlds")))
		{
			CVar->Set(bSavedTraceEditorWorlds, SavedTraceEditorWorldsPriority);
		}
		UE::Trace::ToggleChannel(TEXT("MassChannel"), bSavedMassChannelEnabled);
		FMassTrace::ResetRecordingTime();
		FEntityTestBase::TearDown();
	}
};

struct FTrace_EditorWorldGating : FTraceTestBase
{
	virtual bool InstantTest() override
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.TraceEditorWorlds"));
		AITEST_NOT_NULL("mass.TraceEditorWorlds CVar must be registered", CVar);

		CVar->Set(false, ECVF_SetByCode);
		UE::Trace::ToggleChannel(TEXT("MassChannel"), true);

		const TSharedRef<FMassEntityManager> GameManager = MakeShareable(new FMassEntityManager(nullptr));
		GameManager->Initialize(FMassEntityManagerStorageInitParams{ TInPlaceType<FMassEntityManager_InitParams_Concurrent>() });

		const TSharedRef<FMassEntityManager> EditorManager = MakeShareable(new FMassEntityManager(nullptr));
		EditorManager->SetTraceIsEditorWorld(true);
		EditorManager->Initialize(FMassEntityManagerStorageInitParams{ TInPlaceType<FMassEntityManager_InitParams_Concurrent>() });

		AITEST_FALSE("Game manager is not marked as editor world", GameManager->IsEditorWorldForTrace());
		AITEST_TRUE("Editor manager is marked as editor world", EditorManager->IsEditorWorldForTrace());
		AITEST_TRUE("Game manager is allowed to trace by default", FMassTrace::IsManagerAllowedToTrace(*GameManager));
		AITEST_FALSE("Editor manager is gated off by default", FMassTrace::IsManagerAllowedToTrace(*EditorManager));
		AITEST_TRUE("Game manager should trace when MassChannel is enabled", FMassTrace::ShouldTraceManager(*GameManager));
		AITEST_FALSE("Editor manager should not trace when mass.TraceEditorWorlds is false", FMassTrace::ShouldTraceManager(*EditorManager));

		FMassTrace::SetRecordingTime(*GameManager, 3.5);
		FMassTrace::SetRecordingTime(*EditorManager, 99.0);
		AITEST_EQUAL("Game manager keeps its recording time"
			, GameManager->GetTraceOwnerInfo()->GetRecordingTime(), 3.5);
		AITEST_EQUAL("Gated editor manager does not record time"
			, EditorManager->GetTraceOwnerInfo()->GetRecordingTime(), UE::Mass::Trace::FTraceOwnerInfo::UnsetRecordingTime);

		CVar->Set(true, ECVF_SetByCode);
		AITEST_TRUE("Editor manager is allowed when mass.TraceEditorWorlds is true"
			, FMassTrace::IsManagerAllowedToTrace(*EditorManager));
		AITEST_TRUE("Editor manager should trace when mass.TraceEditorWorlds is true"
			, FMassTrace::ShouldTraceManager(*EditorManager));

		FMassTrace::SetRecordingTime(*EditorManager, 12.25);
		AITEST_EQUAL("Enabled editor manager records its own time"
			, EditorManager->GetTraceOwnerInfo()->GetRecordingTime(), 12.25);
		AITEST_EQUAL("Game manager recording time is isolated per manager"
			, GameManager->GetTraceOwnerInfo()->GetRecordingTime(), 3.5);

		GameManager->Deinitialize();
		EditorManager->Deinitialize();
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTrace_EditorWorldGating, "System.Mass.Trace.EditorWorldGating");

static std::atomic<uint64> GTestHookReturnId{ 0 };
static std::atomic<bool> GTestHookShouldEmit{ true };
static std::atomic<bool> GTestHookIsFilteredOut{ false };
static std::atomic<int32> GTestHookCallCount{ 0 };
static std::atomic<int32> GTestHookEmitObjectCount{ 0 };

static uint64 TestOwnerTraceIdHook(const UObject* /*Owner*/, const bool bEmitTraceObject, bool& bOutDidEmitTraceObject, bool& bOutIsFilteredOut)
{
	GTestHookCallCount.fetch_add(1, std::memory_order_relaxed);
	bOutDidEmitTraceObject = false;
	bOutIsFilteredOut = GTestHookIsFilteredOut.load(std::memory_order_relaxed);
	if (bEmitTraceObject && !bOutIsFilteredOut && GTestHookShouldEmit.load(std::memory_order_relaxed))
	{
		GTestHookEmitObjectCount.fetch_add(1, std::memory_order_relaxed);
		bOutDidEmitTraceObject = true;
	}
	return GTestHookReturnId.load(std::memory_order_relaxed);
}

struct FTrace_OwnerIdResolutionAndGeneration : FTraceTestBase
{
	virtual bool InstantTest() override
	{
		GTestHookReturnId.store(0x1111, std::memory_order_relaxed);
		GTestHookShouldEmit.store(true, std::memory_order_relaxed);
		GTestHookIsFilteredOut.store(false, std::memory_order_relaxed);
		GTestHookCallCount.store(0, std::memory_order_relaxed);
		GTestHookEmitObjectCount.store(0, std::memory_order_relaxed);
		UE::Mass::Trace::GetOwnerTraceIdHook.store(&TestOwnerTraceIdHook, std::memory_order_release);

		const TSharedRef<FMassEntityManager> Manager = MakeShareable(new FMassEntityManager(nullptr));
		Manager->Initialize(FMassEntityManagerStorageInitParams{ TInPlaceType<FMassEntityManager_InitParams_Concurrent>() });

		UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = &Manager->GetTraceOwnerInfo().Get();

		const int32 CallsAfterInit = GTestHookCallCount.load(std::memory_order_relaxed);
		AITEST_EQUAL("Prewarmed OwnerId matches hook value"
			, OwnerInfo->GetCachedOwnerId(), static_cast<uint64>(0x1111));
		AITEST_EQUAL("Initialize prewarm does not emit TRACE_OBJECT"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), 0);

		AITEST_EQUAL("PrewarmOwnerId returns ID"
			, FMassTrace::PrewarmOwnerId(OwnerInfo), static_cast<uint64>(0x1111));
		AITEST_EQUAL("PrewarmOwnerId does not emit TRACE_OBJECT"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), 0);

		AITEST_EQUAL("First ResolveAndEmitOwnerId resolves via hook"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x1111));
		AITEST_EQUAL("First ResolveAndEmitOwnerId emits TRACE_OBJECT once"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), 1);
		AITEST_EQUAL("Hook called for prewarm and emit resolves"
			, GTestHookCallCount.load(std::memory_order_relaxed), CallsAfterInit + 2);

		AITEST_EQUAL("Second ResolveAndEmitOwnerId uses cached value"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x1111));
		AITEST_EQUAL("Second ResolveAndEmitOwnerId does not re-invoke hook"
			, GTestHookCallCount.load(std::memory_order_relaxed), CallsAfterInit + 2);

		GTestHookReturnId.store(0x2222, std::memory_order_relaxed);
		FMassTrace::AdvanceOwnerIdGeneration();
		Manager->RefreshTraceOwnerId(/*bStampGeneration=*/false);
		AITEST_EQUAL("Prewarmed Recording-2 OwnerId is immediately visible"
			, OwnerInfo->GetCachedOwnerId(), static_cast<uint64>(0x2222));
		AITEST_EQUAL("Clear prewarm does not emit TRACE_OBJECT"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), 1);

		const int32 CallsAfterPrewarm = GTestHookCallCount.load(std::memory_order_relaxed);
		AITEST_EQUAL("ResolveAndEmitOwnerId returns Recording-2 ID"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x2222));
		AITEST_EQUAL("ResolveAndEmitOwnerId emits TRACE_OBJECT once for Recording 2"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), 2);
		AITEST_EQUAL("ResolveAndEmitOwnerId invokes hook once after unstamped prewarm"
			, GTestHookCallCount.load(std::memory_order_relaxed), CallsAfterPrewarm + 1);
		AITEST_EQUAL("Cached Recording-2 ID skips hook"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x2222));
		AITEST_EQUAL("Hook call count stays steady after stamp"
			, GTestHookCallCount.load(std::memory_order_relaxed), CallsAfterPrewarm + 1);

		Manager->SetTraceOwnerIdOverride(0xABCD);
		FMassTrace::AdvanceOwnerIdGeneration();
		Manager->ResetTraceSessionState(/*bClearOwnerId=*/true);
		AITEST_EQUAL("Explicit override survives generation bump and reset"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0xABCD));

		Manager->SetTraceOwnerIdOverride(0);
		AITEST_EQUAL("Cleared override resumes hook resolution"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x2222));

		// Suppressed emission (e.g. ObjectChannel disabled) must not stamp OwnerIdGeneration, so enabling later retries emit.
		FMassTrace::AdvanceOwnerIdGeneration();
		GTestHookReturnId.store(0x3333, std::memory_order_relaxed);
		GTestHookShouldEmit.store(false, std::memory_order_relaxed);
		const int32 EmitCountBeforeSuppressed = GTestHookEmitObjectCount.load(std::memory_order_relaxed);
		AITEST_EQUAL("Suppressed emit still returns resolved ID"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x3333));
		AITEST_EQUAL("Suppressed emit does not increment emit count"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), EmitCountBeforeSuppressed);

		GTestHookShouldEmit.store(true, std::memory_order_relaxed);
		AITEST_EQUAL("Subsequent emit retries after ObjectChannel enables"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x3333));
		AITEST_EQUAL("Retry increments emit count once"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), EmitCountBeforeSuppressed + 1);

		// Pending worker-thread emit flag promotes the next game-thread PrewarmOwnerId call to emit TRACE_OBJECT.
		FMassTrace::AdvanceOwnerIdGeneration();
		GTestHookReturnId.store(0x4444, std::memory_order_relaxed);
		OwnerInfo->MarkPendingTraceObjectEmit();
		const int32 EmitCountBeforeFlush = GTestHookEmitObjectCount.load(std::memory_order_relaxed);
		AITEST_EQUAL("Game-thread tick flushes pending worker emit"
			, FMassTrace::PrewarmOwnerId(OwnerInfo), static_cast<uint64>(0x4444));
		AITEST_EQUAL("Pending worker emit fired TRACE_OBJECT once"
			, GTestHookEmitObjectCount.load(std::memory_order_relaxed), EmitCountBeforeFlush + 1);
		AITEST_FALSE("Pending worker emit flag cleared after flush"
			, OwnerInfo->IsPendingTraceObjectEmit());

		// Filtered worlds (CANNOT_TRACE_OBJECT) are gated in ShouldTraceManager without latching off refresh/prewarm recovery.
		UE::Trace::ToggleChannel(TEXT("MassChannel"), true);
		FMassTrace::AdvanceOwnerIdGeneration();
		GTestHookIsFilteredOut.store(true, std::memory_order_relaxed);
		FMassTrace::PrewarmOwnerId(OwnerInfo);
		AITEST_TRUE("Filtered world stays allowed at editor-world gate so prewarm keeps refreshing"
			, FMassTrace::IsManagerAllowedToTrace(*Manager));
		AITEST_FALSE("Filtered world is suppressed by ShouldTraceManager"
			, FMassTrace::ShouldTraceManager(*Manager));

		GTestHookIsFilteredOut.store(false, std::memory_order_relaxed);
		FMassTrace::PrewarmOwnerId(OwnerInfo);
		AITEST_TRUE("Unfiltered world recovers in ShouldTraceManager on prewarm"
			, FMassTrace::ShouldTraceManager(*Manager));
		AITEST_EQUAL("Recovered world emits and stamps generation"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), static_cast<uint64>(0x4444));
		AITEST_EQUAL("Generation stamped after recovery"
			, OwnerInfo->GetOwnerIdGeneration(), FMassTrace::GetOwnerIdGeneration());

		// Mid-session filtering after generation is already stamped still propagates on prewarm.
		GTestHookIsFilteredOut.store(true, std::memory_order_relaxed);
		FMassTrace::PrewarmOwnerId(OwnerInfo);
		AITEST_FALSE("Stamped world suppressed when filtered mid-session"
			, FMassTrace::ShouldTraceManager(*Manager));
		GTestHookIsFilteredOut.store(false, std::memory_order_relaxed);
		FMassTrace::PrewarmOwnerId(OwnerInfo);
		AITEST_TRUE("Stamped world recovers when unfiltered mid-session"
			, FMassTrace::ShouldTraceManager(*Manager));

		Manager->Deinitialize();
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTrace_OwnerIdResolutionAndGeneration, "System.Mass.Trace.OwnerIdResolutionAndGeneration");

#if OBJECT_TRACE_ENABLED
struct FTrace_RealOwnerHook : FTraceTestBase
{
	virtual bool InstantTest() override
	{
		AITEST_TRUE("MassEntity binds the real GetOwnerTraceIdHook"
			, UE::Mass::Trace::GetOwnerTraceIdHook.load(std::memory_order_acquire) != nullptr);

		if (FTraceAuxiliary::IsConnected())
		{
			GetTestRunner().AddInfo(TEXT("Skipping RealOwnerHook because a trace session is already active."));
			return true;
		}

		bool bSavedObjectChannelEnabled = false;
		UE::Trace::EnumerateChannels(
			[](const UE::Trace::FChannelInfo& Info, void* User) -> bool
			{
				if (Info.Name != nullptr
					&& (FCStringAnsi::Stricmp(Info.Name, "Object") == 0
						|| FCStringAnsi::Stricmp(Info.Name, "ObjectChannel") == 0))
				{
					*static_cast<bool*>(User) = Info.bIsEnabled;
					return false;
				}
				return true;
			}
			, &bSavedObjectChannelEnabled);

		const TStrongObjectPtr<UMassEntitySubsystem> RealOwner(NewObject<UMassEntitySubsystem>(GetTransientPackage()));
		const TSharedRef<FMassEntityManager> Manager = MakeShareable(new FMassEntityManager(RealOwner.Get()));
		Manager->Initialize(FMassEntityManagerStorageInitParams{ TInPlaceType<FMassEntityManager_InitParams_Concurrent>() });

		ON_SCOPE_EXIT
		{
			Manager->Deinitialize();
			UE::Trace::ToggleChannel(TEXT("Object"), bSavedObjectChannelEnabled);
		};

		UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = &Manager->GetTraceOwnerInfo().Get();
		const uint64 ExpectedId = FObjectTrace::GetObjectId(RealOwner.Get());
		AITEST_TRUE("Real UObject owner has non-zero ObjectTrace ID", ExpectedId != 0);

		// With ObjectChannel disabled, the real hook returns the ID without stamping OwnerIdGeneration.
		UE::Trace::ToggleChannel(TEXT("Object"), false);
		FMassTrace::AdvanceOwnerIdGeneration();
		AITEST_EQUAL("Real hook returns ObjectTrace ID while ObjectChannel is disabled"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), ExpectedId);
		AITEST_NOT_EQUAL("Real hook leaves generation unstamped while ObjectChannel is disabled"
			, OwnerInfo->GetOwnerIdGeneration(), FMassTrace::GetOwnerIdGeneration());

		// Enabling ObjectChannel allows OutputObject to emit and stamp OwnerIdGeneration.
		UE::Trace::ToggleChannel(TEXT("Object"), true);
		AITEST_EQUAL("Real hook returns ObjectTrace ID when ObjectChannel is enabled"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), ExpectedId);
		AITEST_EQUAL("Real hook stamps OwnerIdGeneration on first emit"
			, OwnerInfo->GetOwnerIdGeneration(), FMassTrace::GetOwnerIdGeneration());

		// A generation bump without FObjectTrace::Reset() exercises the already-traced OutputObject==false path.
		FMassTrace::AdvanceOwnerIdGeneration();
		AITEST_EQUAL("Real hook returns ObjectTrace ID for already-traced owner"
			, FMassTrace::ResolveAndEmitOwnerId(OwnerInfo), ExpectedId);
		AITEST_EQUAL("Real hook still stamps OwnerIdGeneration when owner was already traced"
			, OwnerInfo->GetOwnerIdGeneration(), FMassTrace::GetOwnerIdGeneration());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTrace_RealOwnerHook, "System.Mass.Trace.RealOwnerHook");
#endif // OBJECT_TRACE_ENABLED

struct FTrace_BulkCreateAndDestroySmoke : FTraceTestBase
{
	virtual bool InstantTest() override
	{
		UE::Trace::ToggleChannel(TEXT("MassChannel"), true);

		// Exceeds MaxEntitiesPerTraceEvent (512) to exercise multi-chunk trace emission.
		constexpr int32 EntityCount = 600;
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(IntsArchetype, EntityCount, Entities);
		AITEST_EQUAL("Created expected entity count", Entities.Num(), EntityCount);

		EntityManager->BatchDestroyEntities(Entities);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTrace_BulkCreateAndDestroySmoke, "System.Mass.Trace.BulkCreateAndDestroySmoke");

} // namespace FMassTraceTest

UE_ENABLE_OPTIMIZATION_SHIP

#endif // UE_MASS_TRACE_ENABLED
