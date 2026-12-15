// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Inputs/Components/WaterInputWavesComponent.h"

#include "WaterInputsSubsystem.h"
#include "WaterModule.h"
#include "DynamicData/WaterInputWavesProxy.h"
#include "Engine/World.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(WaterInputWavesComponent)

void UWaterInputWavesComponent::SetWaterWaves(UWaterWavesBase* InWaterWaves)
{
	if (WaterWaves == InWaterWaves)
	{
		return;
	}

#if WITH_EDITOR
	RegisterOnUpdateWavesData(false);
#endif
	WaterWaves = InWaterWaves;
#if WITH_EDITOR
	RegisterOnUpdateWavesData(true);
#endif
	DirtyRenderState();
}

bool UWaterInputWavesComponent::IsReady() const
{
	return Super::IsReady() && WaveDirection.IsReady();
}

float UWaterInputWavesComponent::GetMaxWaveHeight() const
{
	const UWaterWaves* Source = WaterWaves ? WaterWaves->GetWaterWaves() : nullptr;
	if (!bActive || !Source || Weight <= UE_KINDA_SMALL_NUMBER || Source->GetWeight() <= UE_KINDA_SMALL_NUMBER)
	{
		return 0.0f;
	}

	return Source->GetMaxWaveHeight() * Source->GetWeight() * Weight;
}

FFloatInterval UWaterInputWavesComponent::GetDisplacementZRange() const
{
	const float H = WaterWaves ? WaterWaves->GetMaxWaveHeight() : 0.0f;
	return FFloatInterval(-H, H);
}

FWaterInputProxy* UWaterInputWavesComponent::CreateWaterInputProxy() const
{
	const float ComponentWeight = bActive ? Weight : 0.0f;

	if (!WaterWaves || ComponentWeight <= UE_KINDA_SMALL_NUMBER)
	{
		return nullptr;
	}

	FWaterInputWavesProxy* Proxy = WaterWaves->CreateRenderProxy();
	if (!Proxy)
	{
		UE_LOGF(LogWater, Verbose, "No proxy for waves '%ls'", *WaterWaves->GetFullName());
		return nullptr;
	}

	Proxy->FoamGenerationStrength = FMath::Max(0.0f, FoamGenerationStrength);
	Proxy->ScaleWeight(ComponentWeight);
	Proxy->SetFeather(Feather);
	Proxy->SetMaxDistance(bUseMaxDistance ? MaxDistance : -1.0f);
	Proxy->SetMaxDistanceFeather(MaxDistanceFeather);

	const FTransform ComponentTransform = GetComponentToWorld();
	Proxy->SetCenter(ComponentTransform.GetLocation());

	FillProxyBoundsData(*Proxy);

	WaveDirection.FillProxy(*Proxy);

	Proxy->SetPriority(Priority);

	return Proxy;
}

#if WITH_EDITOR
TArray<FString> UWaterInputWavesComponent::GetRestrictedWaveDirectionModes() const
{
	return FWaterInputDirectionSettings::GetRestrictedModes(WaterWaves);
}

void UWaterInputWavesComponent::OnRegister()
{
	Super::OnRegister();

	RegisterOnUpdateWavesData(true);
}

void UWaterInputWavesComponent::OnUnregister()
{
	RegisterOnUpdateWavesData(false);

	Super::OnUnregister();
}

void UWaterInputWavesComponent::PreEditChange(FProperty* PropertyThatWillChange)
{
	Super::PreEditChange(PropertyThatWillChange);

	const FName PropertyName = PropertyThatWillChange ? PropertyThatWillChange->GetFName() : NAME_None;
	if (PropertyName == GET_MEMBER_NAME_CHECKED(UWaterInputWavesComponent, WaterWaves))
	{
		RegisterOnUpdateWavesData(false);
	}
}

void UWaterInputWavesComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UWaterInputWavesComponent, WaterWaves))
	{
		RegisterOnUpdateWavesData(true);
	}
}

void UWaterInputWavesComponent::RegisterOnUpdateWavesData(bool bRegister)
{
	if (bRegister && (!IsValid(this) || !IsRegistered()))
	{
		return;
	}

	if (WaterWaves)
	{
		if (bRegister)
		{
			// Multicast delegates do not dedupe; guard against editor paths that bind without a matching unbind.
			WaterWaves->OnUpdateWavesData.RemoveAll(this);
			WaterWaves->OnUpdateWavesData.AddUObject(this, &UWaterInputWavesComponent::OnWavesDataUpdated);
		}
		else
		{
			WaterWaves->OnUpdateWavesData.RemoveAll(this);
		}
	}
}

void UWaterInputWavesComponent::OnWavesDataUpdated(UWaterWavesBase* InWaterWaves, EPropertyChangeType::Type InChangeType)
{
	if (WaterWaves && WaterWaves == InWaterWaves)
	{
		if (UWaterInputsSubsystem* Inputs = UWorld::GetSubsystem<UWaterInputsSubsystem>(GetWorld()))
		{
			Inputs->NotifyWaveSourceChanged(this);
		}
	}
}
#endif
