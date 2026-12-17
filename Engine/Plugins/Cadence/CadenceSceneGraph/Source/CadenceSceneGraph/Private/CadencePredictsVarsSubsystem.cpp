// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadencePredictsVarsSubsystem.h"

#include "Cadence/CadenceSubsystem.h"
#include "CadencePredictsVarStateSource.h"
#include "CadenceSceneGraphMemory.h"
#include "CadenceSceneGraphSubsystem.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UObject/Package.h"
#include "VerseVM/VVMVerseClass.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadencePredictsVarsSubsystem)

#if CSV_PROFILER_STATS
/** Off by default: how many frames old the received <predicts> state is. */
CSV_DEFINE_CATEGORY(CadencePredictsFields, false);
#endif

DEFINE_LOG_CATEGORY_STATIC(LogCadencePredictsFields, Log, All);

namespace UE::CadenceSceneGraph::Private
{
	static bool GLogPredictsFieldsReceived = false;
	static FAutoConsoleVariableRef CVarLogPredictsFieldsReceived(
		TEXT("cadence.SceneGraph.LogPredictsFieldsReceived"),
		GLogPredictsFieldsReceived,
		TEXT("Log the server frame of every object's <predicts> fields a client receives, once per object per payload."));
}

bool UCadencePredictsVarsSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UCadencePredictsVarsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	LLM_SCOPE_BYTAG(Cadence_SceneGraph);
	Super::Initialize(Collection);

	/** Registered as a tracking provider after the scene graph subsystem, so its gather, which syncs the driver-only sources, runs before this one offers them. */
	Collection.InitializeDependency<UCadenceSceneGraphSubsystem>();
	if (UCadenceStateCacheSubsystem* StateCache = Collection.InitializeDependency<UCadenceStateCacheSubsystem>())
	{
		StateCache->AddTrackingProvider(this);
		RegisteredWith = StateCache;
	}
	if (UCadenceSubsystem* CadenceSubsystem = Collection.InitializeDependency<UCadenceSubsystem>())
	{
		Cadence = CadenceSubsystem;
		FrameSettledHandle = CadenceSubsystem->OnFrameSettled().AddUObject(this, &UCadencePredictsVarsSubsystem::HandleFrameSettled);
	}
	if (const UWorld* World = GetWorld())
	{
		UE::SceneGraphPlayback::SetPrediction(*World, this);
	}

	FieldsReceivedHandle = IVersePredictsModule::ClientOnFieldsReceived.AddUObject(this, &UCadencePredictsVarsSubsystem::OnPredictsFieldsReceived);
	PayloadReceivedHandle = IVersePredictsModule::ClientOnPayloadReceived.AddUObject(this, &UCadencePredictsVarsSubsystem::OnPredictsPayloadReceived);
	WorldPostActorTickHandle = FWorldDelegates::OnWorldPostActorTick.AddUObject(this, &UCadencePredictsVarsSubsystem::HandleWorldPostActorTick);
}

void UCadencePredictsVarsSubsystem::Deinitialize()
{
	FWorldDelegates::OnWorldPostActorTick.Remove(WorldPostActorTickHandle);
	WorldPostActorTickHandle.Reset();
	IVersePredictsModule::ClientOnPayloadReceived.Remove(PayloadReceivedHandle);
	PayloadReceivedHandle.Reset();
	IVersePredictsModule::ClientOnFieldsReceived.Remove(FieldsReceivedHandle);
	FieldsReceivedHandle.Reset();

	if (const UWorld* World = GetWorld())
	{
		UE::SceneGraphPlayback::SetPrediction(*World, nullptr);
	}
	if (UCadenceSubsystem* CadenceSubsystem = Cadence.Get())
	{
		CadenceSubsystem->OnFrameSettled().Remove(FrameSettledHandle);
	}
	Cadence.Reset();
	FrameSettledHandle.Reset();

	if (UCadenceStateCacheSubsystem* StateCache = RegisteredWith.Get())
	{
		StateCache->RemoveTrackingProvider(this);
	}
	RegisteredWith.Reset();
	SourcesByObject.Reset();
	DriverOnlyObjects.Reset();

	Super::Deinitialize();
}

void UCadencePredictsVarsSubsystem::GatherTracked_GameThread(UWorld& World, TArray<FCadenceTrackedCandidate>& OutCandidates)
{
	if (World.GetNetMode() != NM_Client)
	{
		return;
	}

	for (FSourcesByObject::TIterator It = SourcesByObject.CreateIterator(); It; ++It)
	{
		UObject* Object = It.Key().ResolveObjectPtr();
		if (Object == nullptr)
		{
			It.RemoveCurrent();
			continue;
		}

		/** The object is its own correlation key: what Predicts writes received values into. */
		FCadenceTrackedCandidate& Candidate = OutCandidates.AddDefaulted_GetRef();
		Candidate.CorrelationObject = Object;
		Candidate.MakeSource = [Source = It.Value()]() -> TSharedRef<ICadenceStateSource> { return Source; };
	}
}

bool UCadencePredictsVarsSubsystem::IsServerRunning() const
{
	return UCadenceSubsystem::IsServerRunning(GetWorld());
}

bool UCadencePredictsVarsSubsystem::IsRunning() const
{
	return UCadenceSubsystem::IsRunning(GetWorld());
}

bool UCadencePredictsVarsSubsystem::IsAligningServerState() const
{
	const UCadenceSubsystem* CadenceSubsystem = Cadence.Get();
	return CadenceSubsystem != nullptr && CadenceSubsystem->IsAlignmentStepActive();
}

uint64 UCadencePredictsVarsSubsystem::GetFrame() const
{
	return UCadenceSubsystem::GetCadenceFrameNumber(GetWorld());
}

uint64 UCadencePredictsVarsSubsystem::GetOldestHistoryFrame() const
{
	const UCadenceStateCacheSubsystem* StateCache = RegisteredWith.Get();
	const uint64 Frame = GetFrame();
	return StateCache != nullptr ? StateCache->GetOldestRestorableFrame(Frame) : Frame;
}

bool UCadencePredictsVarsSubsystem::MapServerFrameToLocal(const uint64 ServerFrame, uint64& OutLocalFrame) const
{
	const UCadenceStateCacheSubsystem* StateCache = RegisteredWith.Get();
	return StateCache != nullptr && StateCache->MapServerFrameToLocal(static_cast<int64>(ServerFrame), OutLocalFrame);
}

TOptional<double> UCadencePredictsVarsSubsystem::GetServerSimulationTimeSeconds() const
{
	return UCadenceSubsystem::GetServerSimulationTimeSeconds(GetWorld());
}

TOptional<double> UCadencePredictsVarsSubsystem::DecodeServerFrameTimeSeconds(const uint64 ServerFrame) const
{
	return UCadenceSubsystem::DecodeServerFrameTimeSeconds(GetWorld(), ServerFrame);
}

void UCadencePredictsVarsSubsystem::ReviseCapturedPlaybackState(const UObject& Component, uint64 CallFrame)
{
	UCadenceStateCacheSubsystem* StateCache = RegisteredWith.Get();
	const TSharedRef<FCadencePredictsVarStateSource>* Source = SourcesByObject.Find(TObjectKey<UObject>(&Component));
	if (StateCache != nullptr && Source != nullptr)
	{
		(*Source)->ReviseCapturedPlaybackState(*StateCache, CallFrame);
	}
}

void UCadencePredictsVarsSubsystem::HandleFrameSettled() const
{
	if (const UWorld* World = GetWorld())
	{
		UE::SceneGraphPlayback::NotifyFrameSettled(*World);
	}
}

void UCadencePredictsVarsSubsystem::HandleWorldPostActorTick(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (World != nullptr && World == GetWorld() && !UCadenceSubsystem::IsRunning(World) && UCadenceSubsystem::IsServerRunning(World))
	{
		UE::SceneGraphPlayback::NotifyFrameSettled(*World);
	}
}

void UCadencePredictsVarsSubsystem::SyncDriverSources(TConstArrayView<UObject*> Objects)
{
	TSet<TObjectKey<UObject>> Wanted;
	for (UObject* Object : Objects)
	{
		const TSharedPtr<FCadencePredictsVarStateSource> Source = Object ? FindOrAddSource(*Object, ESourceWithoutVars::Add) : nullptr;
		if (Source.IsValid() && !Source->CachesVars())
		{
			Wanted.Add(TObjectKey<UObject>(Object));
		}
	}
	/** An object whose handler is gone is no longer captured: the next gather stops offering it. */
	for (const TObjectKey<UObject>& Key : DriverOnlyObjects)
	{
		if (!Wanted.Contains(Key))
		{
			SourcesByObject.Remove(Key);
		}
	}
	DriverOnlyObjects = MoveTemp(Wanted);
}

TSharedPtr<FCadencePredictsVarStateSource> UCadencePredictsVarsSubsystem::FindOrAddSource(UObject& Object, ESourceWithoutVars SourceWithoutVars)
{
	const TObjectKey<UObject> Key(&Object);
	if (const TSharedRef<FCadencePredictsVarStateSource>* Existing = SourcesByObject.Find(Key))
	{
		return *Existing;
	}

	LLM_SCOPE_BYTAG(Cadence_SceneGraph);
	const UVerseClass* VerseClass = Cast<UVerseClass>(Object.GetClass());
	TArray<FProperty*> Vars = VerseClass ? UE::CadenceSceneGraph::GetCachedPredictsVars(*VerseClass) : TArray<FProperty*>();
	if (Vars.IsEmpty() && (SourceWithoutVars == ESourceWithoutVars::Skip || (VerseClass != nullptr && UE::CadenceSceneGraph::HasUncachedPredictsVars(*VerseClass))))
	{
		return nullptr;
	}

	// No gather removes dead objects while Cadence is inactive. Prune on doubling rather than on every arrival.
	if (SourcesByObject.Num() >= NextPruneSize)
	{
		for (FSourcesByObject::TIterator It = SourcesByObject.CreateIterator(); It; ++It)
		{
			if (It.Key().ResolveObjectPtr() == nullptr)
			{
				It.RemoveCurrent();
			}
		}
		NextPruneSize = FMath::Max(64, 2 * SourcesByObject.Num());
	}
	/** Tracked before this frame's capture, not from the next frame's gather on. */
	if (UCadenceStateCacheSubsystem* StateCache = RegisteredWith.Get())
	{
		StateCache->RequestTrackingSync();
	}
	return SourcesByObject.Add(Key, MakeShared<FCadencePredictsVarStateSource>(Object, Vars));
}

void UCadencePredictsVarsSubsystem::OnPredictsFieldsReceived(const UObject* WorldContext, UObject& Object, TArrayView<FPredictsReceivedField> Fields, uint64 ServerFrame)
{
	/** The delegate is shared by every world, and single-process PIE has a client connection per client world. */
	UWorld* World = GetWorld();
	if (WorldContext == nullptr || WorldContext->GetWorld() != World)
	{
		return;
	}

	const TSharedPtr<FCadencePredictsVarStateSource> Source = FindOrAddSource(Object);

	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	/** Every stamped payload moves the payload stream on, for a replicated transform waiting on the payload's copy of its write. */
	if (StateCache != nullptr)
	{
		StateCache->NotePayloadServerFrame(static_cast<int64>(ServerFrame));
	}
	/** On the data streams a payload with fields reports no frame of its own, so theirs is how the server's progress is heard. */
	NoteServerProgress(*World, ServerFrame);
	if (!Source.IsValid())
	{
		return;
	}
	const bool bTracked = StateCache != nullptr && StateCache->IsTrackedBy(&Object, *Source);

	/** The payload holds the state server frame ServerFrame starts from; the cache names the slot that is on this client. */
	uint64 LocalFrame = 0;
	const bool bMapped = StateCache != nullptr && StateCache->MapServerFrameToLocal(static_cast<int64>(ServerFrame), LocalFrame);
	UE_CLOGF(UE::CadenceSceneGraph::Private::GLogPredictsFieldsReceived, LogCadencePredictsFields, Log,
		"[%ls PIE%d] %ls: %d fields received, ServerFrame=%llu LocalFrame=%lld CurrentLocalFrame=%llu Tracked=%d",
		*World->GetName(), World->GetOutermost()->GetPIEInstanceID(), *Object.GetName(), Fields.Num(), ServerFrame, bMapped ? static_cast<int64>(LocalFrame) : static_cast<int64>(INDEX_NONE),
		UCadenceSubsystem::GetCadenceFrameNumber(World), bTracked ? 1 : 0);

#if CSV_PROFILER_STATS
	if (bMapped && FCsvProfiler::IsCapturing() && FCsvProfiler::Get()->IsCategoryEnabled(CSV_CATEGORY_INDEX(CadencePredictsFields)))
	{
		/** State mapped to a frame this client has not simulated yet counts as on time, not as a negative age. */
		const int32 AgeFrames = static_cast<int32>(FMath::Max<int64>(0, static_cast<int64>(UCadenceSubsystem::GetCadenceFrameNumber(World)) - static_cast<int64>(LocalFrame)));
		CSV_CUSTOM_STAT(CadencePredictsFields, StateAgeFramesMax, AgeFrames, ECsvCustomStatOp::Max);
		CSV_CUSTOM_STAT(CadencePredictsFields, StateAgeFramesSum, AgeFrames, ECsvCustomStatOp::Accumulate);
		CSV_CUSTOM_STAT(CadencePredictsFields, StatesReceived, 1, ECsvCustomStatOp::Accumulate);
	}
#endif

	if (bTracked && bMapped && Source->ConsumeReceivedFields(*StateCache, LocalFrame, Fields, static_cast<int64>(ServerFrame)))
	{
		// A declined packet must not change the stamp of the state already in the slot.
		StateCache->NoteAuthoritativeStamp(&Object, LocalFrame, static_cast<int64>(ServerFrame));
		return;
	}

	// Fields applied by the stock writer remain known to the source even without a matching capture.
	const bool bCarriedRecordedVar = Source->NoteReceivedFieldsUntracked(Fields);
	/** The values the stock write applies are still the server's newest: the cache's last real state follows them, only while this source is the one it tracks the object with, and only when the payload held one of its vars: one that held none says nothing of them. */
	if (bTracked && bCarriedRecordedVar)
	{
		StateCache->NoteUnlandedServerState(&Object, nullptr, Source->GetServerVars());
	}
}

void UCadencePredictsVarsSubsystem::OnPredictsPayloadReceived(const UObject* WorldContext, uint64 ServerFrame)
{
	/** The delegate is shared by every world, and single-process PIE has a client connection per client world. */
	UWorld* World = GetWorld();
	if (WorldContext == nullptr || WorldContext->GetWorld() != World)
	{
		return;
	}

	if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
	{
		StateCache->NotePayloadServerFrame(static_cast<int64>(ServerFrame));
	}
	NoteServerProgress(*World, ServerFrame);
}

void UCadencePredictsVarsSubsystem::NoteServerProgress(const UWorld& World, uint64 ServerFrame) const
{
	/** Fields that come without a world tick driver's frame say nothing of the frames the server ran. */
	if (ServerFrame == 0)
	{
		return;
	}

	/** Reading the frame takes the frame model Cadence engaged with, so one that arrives while Cadence doesn't run here is not heard. */
	if (UCadenceSubsystem* CadenceSubsystem = UCadenceSubsystem::GetActiveFor(&World))
	{
		/** ServerFrame is the frame after the last one the server ran: under the fixed tick that one is the frame before it. */
		uint64 FrameRun = ServerFrame - 1;
		/** Under the variable frame ServerFrame is the stamp its state sits at, and the whole step of it is the newest one known to exist. */
		if (UCadenceSubsystem::IsVariableFrame(&World))
		{
			int64 Step = 0;
			double Fraction = 0.0;
			UCadenceSubsystem::DecodeStamp(static_cast<int64>(ServerFrame), Step, Fraction);
			FrameRun = static_cast<uint64>(FMath::Max<int64>(Step, 0));
		}
		CadenceSubsystem->NoteServerFrameHeard(FrameRun);
	}
}
