// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterInputsSubsystem.h"

#include "RenderingThread.h"
#include "SceneView.h"
#include "SceneInterface.h"
#include "WaterBodyManager.h"
#include "WaterProfiling.h"
#include "WaterSubsystem.h"
#include "WaterViewDataDefinitions.h"
#include "WaterModule.h"
#include "WaterZoneActor.h"
#include "Components/ActorComponent.h"
#include "Debug/DebugDrawService.h"
#include "Engine/Canvas.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "WaterSceneExtension.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Inputs/IWaterInput.h"
#include "Inputs/Components/WaterInputComponent.h"
#include "Inputs/Components/WaterInputWavesComponent.h"
#include "Inputs/WaterInputProxy.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "Sim/WaterFoamSimulation.h"
#include "Sim/WaterHeightfieldSimulation.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace WaterInputsSubsystem
{
	/** Distinguish sibling inputs on the same actor in the timing report. */
	static FString GetOwnerLabel(const UObject* InputObject)
	{
		if (const UActorComponent* AsComponent = Cast<UActorComponent>(InputObject))
		{
			if (const AActor* Owner = AsComponent->GetOwner())
			{
				return Owner->GetActorNameOrLabel() + TEXT(".") + AsComponent->GetName();
			}
		}
		else if (const AActor* AsActor = Cast<AActor>(InputObject))
		{
			return AsActor->GetActorNameOrLabel();
		}

		return InputObject ? InputObject->GetName() : FString(TEXT("<null>"));
	}

	static FAutoConsoleCommandWithWorld DumpInputs(
		TEXT("r.Water.Inputs.DumpAll"),
		TEXT("Log registered inputs and read back visible displacement input page counts for the next water view family."),
		FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
		{
			if (UWaterInputsSubsystem* Inputs = World ? World->GetSubsystem<UWaterInputsSubsystem>() : nullptr)
			{
				Inputs->DumpToLog();
			}
		}));
}

#if WITH_EDITOR
bool UWaterInputsSubsystem::IsWaterAtlasEnabled()
{
	static const IConsoleVariable* AtlasEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Water.Atlas.Enable"));
	return AtlasEnabled && AtlasEnabled->GetBool();
}

void UWaterInputsSubsystem::NotifyWaveSourceChanged(const UWaterInputWavesComponent* Input)
{
	check(IsInGameThread());
	// Gerstner broadcasts the edit before it regenerates the waves, so the old height is still visible here.
	MaxStandaloneWaveHeight.Reset();
	DirtyRenderState(Input);
}
#endif

void UWaterInputsSubsystem::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(Inputs.GetAllocatedSize() + NotReadyInputs.GetAllocatedSize() + RegistrationIds.GetAllocatedSize()
		+ DirtyInputs.GetAllocatedSize() + PublishedInputIds.GetAllocatedSize() + PendingZoneAssignments.GetAllocatedSize());
}

void UWaterInputsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	bAcceptingRegistrations = true;

	const FDebugDrawDelegate Draw = FDebugDrawDelegate::CreateUObject(this, &UWaterInputsSubsystem::DrawTimingStats);
	GameDrawHandle = UDebugDrawService::Register(TEXT("Game"), Draw);
#if WITH_EDITOR
	EditorDrawHandle = UDebugDrawService::Register(TEXT("Editor"), Draw);
#endif
}

void UWaterInputsSubsystem::Deinitialize()
{
	UDebugDrawService::Unregister(GameDrawHandle);
#if WITH_EDITOR
	UDebugDrawService::Unregister(EditorDrawHandle);
#endif

	bAcceptingRegistrations = false;
	UnregisterAllWaterInputs();
	PendingZoneAssignments.Reset();
	OnWaterZonesChanged.Clear();
	Super::Deinitialize();
}

void UWaterInputsSubsystem::DumpToLog() const
{
	UE_LOGF(LogWater, Display, "Water inputs [%ls] (%d ready, %d pending)", *GetWorld()->GetName(), Inputs.Num(), NotReadyInputs.Num());
	for (const TPair<FObjectKey, uint64>& Registration : RegistrationIds)
	{
		if (const UObject* Input = Registration.Key.ResolveObjectPtr())
		{
			UE_LOGF(LogWater, Display, "  %ls (%ls) zone %d, %ls", *WaterInputsSubsystem::GetOwnerLabel(Input), *Input->GetClass()->GetName(),
				ResolveInputZoneIndex(Input), PublishedInputIds.Contains(Registration.Value) ? TEXT("published") : TEXT("unpublished"));
		}
	}

	if (FSceneInterface* Scene = GetWorld()->Scene)
	{
		ENQUEUE_RENDER_COMMAND(DumpWaterInputPages)([Scene](FRHICommandListImmediate&)
		{
			FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene);
			if (FWaterStageDisplacement* Stage = Extension ? Extension->FindStage_RT<FWaterStageDisplacement>() : nullptr)
			{
				Stage->RequestInputPageCounts_RT();
			}
		});
	}
}

void UWaterInputsSubsystem::DrawTimingStats(UCanvas* Canvas, APlayerController*)
{
	if (!WaterProfiling::IsOverlayEnabled() || !Canvas || !Canvas->Canvas || !Canvas->SceneView || !Canvas->SceneView->Family
		|| Canvas->SceneView->Family->Scene != GetWorld()->Scene)
	{
		return;
	}

	if (const FWaterSceneExtension* Scene = FWaterSceneExtension::Get(GetWorld()->Scene))
	{
		Scene->GetTimingCollector()->DrawTimings(*Canvas);
	}
}

void UWaterInputsSubsystem::Tick(float DeltaTime)
{
	check(IsInGameThread());

	if (WaterProfiling::IsLoggingEnabled())
	{
		if (const FWaterSceneExtension* Scene = FWaterSceneExtension::Get(GetWorld()->Scene))
		{
			Scene->GetTimingCollector()->LogTimings(*GetWorld());
		}
	}

	TMap<TWeakObjectPtr<UWaterInputComponent>, bool> Assignments = MoveTemp(PendingZoneAssignments);
	for (const TPair<TWeakObjectPtr<UWaterInputComponent>, bool>& Assignment : Assignments)
	{
		if (UWaterInputComponent* Component = Assignment.Key.Get())
		{
			Component->UpdateWaterZoneFromNotification(Assignment.Value);
		}
	}

	for (int32 Index = NotReadyInputs.Num() - 1; Index >= 0; --Index)
	{
		const IWaterInput* Input = Cast<IWaterInput>(NotReadyInputs[Index]);
		if (!Input)
		{
			NotReadyInputs.RemoveAtSwap(Index);
			continue;
		}

		if (Input->IsReady())
		{
			if (ensure(!Inputs.Contains(NotReadyInputs[Index])))
			{
				Inputs.Add(NotReadyInputs[Index]);
				DirtyRenderState(NotReadyInputs[Index]);
			}

			NotReadyInputs.RemoveAtSwap(Index);
		}
	}
}

FWaterInputHandle UWaterInputsSubsystem::RegisterWaterInput(const UObject* InInput)
{
	check(IsInGameThread());
	if (!bAcceptingRegistrations)
	{
		return nullptr;
	}

	const IWaterInput* WaterInput = Cast<IWaterInput>(InInput);
	if (!ensure(WaterInput))
	{
		return nullptr;
	}

	if (WaterInput->IsReady())
	{
		NotReadyInputs.Remove(InInput);

		if (!Inputs.Contains(InInput))
		{
			Inputs.Add(InInput);
		}
	}
	else
	{
		Inputs.Remove(InInput);

		NotReadyInputs.AddUnique(InInput);
	}

	const uint64 RegistrationId = NextRegistrationId++;
	check(RegistrationId != 0);

	const FObjectKey InputKey(InInput);
	if (const uint64* PreviousId = RegistrationIds.Find(InputKey))
	{
		QueueInputProxyUpdate(*PreviousId, nullptr);
	}

	RegistrationIds.Add(InputKey, RegistrationId);
	DirtyRenderState(InInput);

	return FWaterInputHandle(new FWaterInputRegistration(FWaterInputRegistration::EReleaseThread::Game, [WeakThis = TWeakObjectPtr<UWaterInputsSubsystem>(this), InputKey, RegistrationId]()
	{
		if (UWaterInputsSubsystem* Subsystem = WeakThis.Get())
		{
			Subsystem->UnregisterWaterInput(InputKey, RegistrationId);
		}
	}));
}

void UWaterInputsSubsystem::UnregisterWaterInput(FObjectKey InputKey, uint64 RegistrationId)
{
	check(IsInGameThread());
	const uint64* CurrentId = RegistrationIds.Find(InputKey);
	if (!CurrentId || *CurrentId != RegistrationId)
	{
		return;
	}

	RegistrationIds.Remove(InputKey);
	if (InputKey == MaxWaveInput)
	{
		MaxStandaloneWaveHeight.Reset();
	}

	DirtyInputs.Remove(InputKey);
	QueueInputProxyUpdate(RegistrationId, nullptr);

	const auto MatchesInput = [InputKey](const TObjectPtr<const UObject>& Input) { return !Input || FObjectKey(Input.Get()) == InputKey; };
	NotReadyInputs.RemoveAll(MatchesInput);
	Inputs.RemoveAll(MatchesInput);
}

void UWaterInputsSubsystem::UnregisterAllWaterInputs()
{
	check(IsInGameThread());
	const TArray<uint64> PublishedIds = PublishedInputIds.Array();
	for (uint64 Id : PublishedIds)
	{
		QueueInputProxyUpdate(Id, nullptr);
	}

	RegistrationIds.Reset();
	MaxStandaloneWaveHeight.Reset();
	DirtyInputs.Reset();
	NotReadyInputs.Empty();

	if (!Inputs.IsEmpty())
	{
		Inputs.Empty();

		DirtyRenderState();
	}
}

void UWaterInputsSubsystem::DirtyRenderState(const UObject* Input)
{
	check(IsInGameThread());
	const FObjectKey InputKey(Input);
	if (!Input || !RegistrationIds.Contains(InputKey))
	{
		return;
	}

	DirtyInputs.Add(InputKey);
	if (MaxStandaloneWaveHeight.IsSet())
	{
		UpdateMaxWaveHeight(InputKey, Input);
	}
}

void UWaterInputsSubsystem::UpdateMaxWaveHeight(FObjectKey InputKey, const UObject* Input)
{
	if (const UWaterInputWavesComponent* Waves = Cast<UWaterInputWavesComponent>(Input))
	{
		const float Height = Waves->GetMaxWaveHeight();
		if (Height > MaxStandaloneWaveHeight.GetValue())
		{
			MaxStandaloneWaveHeight = Height;
			MaxWaveInput = InputKey;
		}
		else if (InputKey == MaxWaveInput && Height < MaxStandaloneWaveHeight.GetValue())
		{
			MaxStandaloneWaveHeight.Reset();
		}
	}
}

float UWaterInputsSubsystem::GetMaxStandaloneWaveHeight()
{
	check(IsInGameThread());
	if (!MaxStandaloneWaveHeight.IsSet())
	{
		MaxStandaloneWaveHeight = 0.0f;
		MaxWaveInput = FObjectKey();

		for (const TPair<FObjectKey, uint64>& Registration : RegistrationIds)
		{
			UpdateMaxWaveHeight(Registration.Key, Registration.Key.ResolveObjectPtr());
		}
	}

	return MaxStandaloneWaveHeight.GetValue();
}

void UWaterInputsSubsystem::NotifyWaterZoneChanged(bool bReassign, const FSoftObjectPath& DeletedZone)
{
	DirtyRenderState();
	OnWaterZonesChanged.Broadcast(bReassign, DeletedZone);
}

void UWaterInputsSubsystem::RequestZoneAssignment(UWaterInputComponent* Input, bool bReassign)
{
	PendingZoneAssignments.FindOrAdd(Input) |= bReassign;
}

void UWaterInputsSubsystem::FlushPendingZoneAssignment(UWaterInputComponent* Input)
{
	bool bReassign = false;
	if (PendingZoneAssignments.RemoveAndCopyValue(Input, bReassign))
	{
		Input->UpdateWaterZoneFromNotification(bReassign);
	}
}

int32 UWaterInputsSubsystem::ResolveInputZoneIndex(const UObject* InputObject) const
{
	const IWaterInput* Input = Cast<IWaterInput>(InputObject);
	const AWaterZone* Zone = Input ? Input->GetWaterZone() : nullptr;
	const FWaterBodyManager* Manager = UWaterSubsystem::GetWaterBodyManager(GetWorld());
	const int32 ZoneIndex = Zone ? Zone->GetWaterZoneIndex() : INDEX_NONE;
	return ZoneIndex >= 0 && ZoneIndex < WATER_MAX_ZONES && Manager && Manager->GetWaterZone(ZoneIndex) == Zone ? ZoneIndex : INDEX_NONE;
}

TUniquePtr<FWaterInputProxy> UWaterInputsSubsystem::CreateInputProxy(const UObject* InputObject) const
{
	const IWaterInput* Input = Cast<IWaterInput>(InputObject);
	TUniquePtr<FWaterInputProxy> Proxy(Input && Input->IsReady() ? Input->CreateWaterInputProxy() : nullptr);
	if (!Proxy)
	{
		return nullptr;
	}

	Proxy->SetDebugLabel(WaterInputsSubsystem::GetOwnerLabel(InputObject));

	const TConstArrayView<FWaterStageTypeId> Stages = Proxy->GetSupportedStages();
	if (!Stages.Contains(GetWaterStageTypeId<FWaterStageDisplacement>())
		&& !Stages.Contains(GetWaterStageTypeId<FWaterStageFoam>())
		&& !Stages.Contains(GetWaterStageTypeId<FWaterStageHeightfield>()))
	{
		return Proxy;
	}

	Proxy->SetZoneIndex(ResolveInputZoneIndex(InputObject));

	if (Proxy->GetZoneIndex() == INDEX_NONE)
	{
		return nullptr;
	}

	return Proxy;
}

void UWaterInputsSubsystem::QueueInputProxyUpdate(uint64 RegistrationId, TUniquePtr<FWaterInputProxy> Proxy)
{
	check(IsInGameThread());
	if (!Proxy && !PublishedInputIds.Remove(RegistrationId))
	{
		return;
	}

	FSceneInterface* Scene = GetWorld() ? GetWorld()->Scene : nullptr;
	if (!Scene)
	{
		return;
	}

	if (Proxy)
	{
		PublishedInputIds.Add(RegistrationId);
	}

	ENQUEUE_RENDER_COMMAND(UpdateWaterInputProxy)([Scene, RegistrationId, Proxy = MoveTemp(Proxy)](FRHICommandListImmediate&) mutable
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Extension->SetWaterInputProxy_RenderThread(RegistrationId, MoveTemp(Proxy));
		}
	});
}

void UWaterInputsSubsystem::UpdateRenderState(bool bEnabled)
{
	check(IsInGameThread());
	TRACE_CPUPROFILER_EVENT_SCOPE(WaterInputPublication);

	if (!bEnabled)
	{
		if (bRenderProxiesEnabled)
		{
			const TArray<uint64> PublishedIds = PublishedInputIds.Array();
			for (uint64 Id : PublishedIds)
			{
				QueueInputProxyUpdate(Id, nullptr);
			}
		}

		bRenderProxiesEnabled = false;
		bAllInputsDirty = true;
		return;
	}

	if (!bAcceptingRegistrations || !GetWorld() || !GetWorld()->Scene)
	{
		return;
	}

	bAllInputsDirty |= !bRenderProxiesEnabled;
	bRenderProxiesEnabled = true;

	if (bAllInputsDirty)
	{
		for (const TPair<FObjectKey, uint64>& Registration : RegistrationIds)
		{
			DirtyInputs.Add(Registration.Key);
		}
	}

	TArray<FObjectKey> PendingInputs = DirtyInputs.Array();
	// Match component registration order when several equal-priority inputs become ready together.
	PendingInputs.Sort([this](const FObjectKey& A, const FObjectKey& B) { return RegistrationIds.FindChecked(A) < RegistrationIds.FindChecked(B); });
	DirtyInputs.Reset();
	bAllInputsDirty = false;

	for (FObjectKey Key : PendingInputs)
	{
		const uint64* CurrentId = RegistrationIds.Find(Key);
		if (!CurrentId)
		{
			continue;
		}

		const uint64 RegistrationId = *CurrentId;
		const UObject* InputObject = Key.ResolveObjectPtr();
		const IWaterInput* Input = Cast<IWaterInput>(InputObject);
		const bool bReady = Input && Input->IsReady();
		if (bReady)
		{
			NotReadyInputs.Remove(InputObject);
			Inputs.AddUnique(InputObject);
		}
		else if (InputObject)
		{
			Inputs.Remove(InputObject);
			NotReadyInputs.AddUnique(InputObject);
		}

		TUniquePtr<FWaterInputProxy> Proxy = bReady ? CreateInputProxy(InputObject) : nullptr;

		// Input callbacks may unregister or replace a component while constructing its proxy.
		CurrentId = RegistrationIds.Find(Key);
		if (CurrentId && *CurrentId == RegistrationId)
		{
			QueueInputProxyUpdate(RegistrationId, MoveTemp(Proxy));
		}
	}
}
