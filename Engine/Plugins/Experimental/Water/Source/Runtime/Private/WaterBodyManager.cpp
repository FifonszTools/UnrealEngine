// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterBodyManager.h"
#include "WaterBodyComponent.h"
#include "WaterInputsSubsystem.h"
#include "WaterSubsystem.h"
#include "WaterViewExtension.h"
#include "Engine/World.h"

void FWaterBodyManager::Initialize(UWorld* World)
{
	if (World != nullptr)
	{
		OwningWorld = World;
		WaterViewExtension = FSceneViewExtensions::NewExtension<FWaterViewExtension>(World);
		WaterViewExtension->Initialize();
	}
}

void FWaterBodyManager::Deinitialize()
{
	WaterViewExtension->Deinitialize();
	WaterViewExtension.Reset();
	OwningWorld.Reset();
}

int32 FWaterBodyManager::AddWaterBodyComponent(UWaterBodyComponent* InWaterBodyComponent)
{
	int32 LowestFreeIndex = 0;
	const int32 WaterIndex = WaterBodyComponents.EmplaceAtLowestFreeIndex(LowestFreeIndex, InWaterBodyComponent);
	RequestWaveDataRebuild();

	if (UWaterInputsSubsystem* InputsSubsystem = UWorld::GetSubsystem<UWaterInputsSubsystem>(InWaterBodyComponent->GetWorld()))
	{
		InputsSubsystem->DirtyRenderState();
	}

	OnWaterBodyAdded.Broadcast(InWaterBodyComponent);
	return WaterIndex;
}

void FWaterBodyManager::RemoveWaterBodyComponent(UWaterBodyComponent* InWaterBodyComponent)
{
	WaterBodyComponents.RemoveAt(InWaterBodyComponent->GetWaterBodyIndex());
	RequestWaveDataRebuild();

	if (UWaterInputsSubsystem* InputsSubsystem = UWorld::GetSubsystem<UWaterInputsSubsystem>(InWaterBodyComponent->GetWorld()))
	{
		InputsSubsystem->DirtyRenderState();
	}

	OnWaterBodyRemoved.Broadcast(InWaterBodyComponent);
}

int32 FWaterBodyManager::AddWaterZone(AWaterZone* InWaterZone)
{
	int32 LowestFreeIndex = 0;
	int32 WaterZoneIndex = WaterZones.EmplaceAtLowestFreeIndex(LowestFreeIndex, InWaterZone);

	if (WaterViewExtension)
	{
		WaterViewExtension->AddWaterZone(InWaterZone);
	}

	RequestGPUDataRebuild();

	return WaterZoneIndex;
}

void FWaterBodyManager::RemoveWaterZone(AWaterZone* InWaterZone)
{
	if (WaterViewExtension)
	{
		WaterViewExtension->RemoveWaterZone(InWaterZone);
	}

	WaterZones.RemoveAt(InWaterZone->GetWaterZoneIndex());

	RequestGPUDataRebuild();
}

void FWaterBodyManager::RequestGPUDataRebuild()
{
	if (WaterViewExtension)
	{
		WaterViewExtension->MarkGPUDataDirty();
	}
}

void FWaterBodyManager::RequestWaveDataRebuild()
{
	RequestGPUDataRebuild();

	MaxWaterBodyWaveHeight = 0.0f;
	ForEachWaterBodyComponent([this](UWaterBodyComponent* WaterBodyComponent)
	{
		MaxWaterBodyWaveHeight = FMath::Max(MaxWaterBodyWaveHeight, WaterBodyComponent->GetMaxWaveHeight());
		return true;
	});
}

float FWaterBodyManager::GetGlobalMaxWaveHeight() const
{
	check(IsInGameThread());
	if (UWaterInputsSubsystem* Inputs = UWorld::GetSubsystem<UWaterInputsSubsystem>(OwningWorld.Get()))
	{
		return FMath::Max(MaxWaterBodyWaveHeight, Inputs->GetMaxStandaloneWaveHeight());
	}

	return MaxWaterBodyWaveHeight;
}

void FWaterBodyManager::ForEachWaterBodyComponent(TFunctionRef<bool(UWaterBodyComponent*)> Pred) const
{
	for (const TWeakObjectPtr<UWaterBodyComponent>& WaterBodyComponentPtr : WaterBodyComponents)
	{
		if (UWaterBodyComponent* WaterBodyComponent = WaterBodyComponentPtr.Get())
		{
			if (!Pred(WaterBodyComponent))
			{
				return;
			}
		}
	}
}

void FWaterBodyManager::ForEachWaterBodyComponent(const UWorld* World, TFunctionRef<bool(UWaterBodyComponent*)> Pred)
{
	if (FWaterBodyManager* Manager = UWaterSubsystem::GetWaterBodyManager(World))
	{
		Manager->ForEachWaterBodyComponent(Pred);
	}
}

void FWaterBodyManager::ForEachWaterZone(TFunctionRef<bool(AWaterZone*)> Pred) const
{
	for (const TWeakObjectPtr<AWaterZone>& WaterZonePtr : WaterZones)
	{
		if (AWaterZone* WaterZone = WaterZonePtr.Get())
		{
			if (!Pred(WaterZone))
			{
				return;
			}
		}
	}
}

void FWaterBodyManager::ForEachWaterZone(const UWorld* World, TFunctionRef<bool(AWaterZone*)> Pred)
{
	if (FWaterBodyManager* Manager = UWaterSubsystem::GetWaterBodyManager(World))
	{
		Manager->ForEachWaterZone(Pred);
	}
}

void FWaterBodyManager::Shrink()
{
	WaterBodyComponents.Shrink();
	WaterZones.Shrink();
}

