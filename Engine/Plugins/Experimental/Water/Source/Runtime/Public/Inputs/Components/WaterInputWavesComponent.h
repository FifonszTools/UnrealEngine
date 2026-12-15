// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WaterWaves.h"
#include "Inputs/WaterInputDirectionSettings.h"
#include "Inputs/Components/WaterInputBoundedComponent.h"

#include "WaterInputWavesComponent.generated.h"

class FWaterInputWavesProxy;

UCLASS(ClassGroup = (Water), meta = (BlueprintSpawnableComponent))
class UWaterInputWavesComponent
	: public UWaterInputBoundedComponent
{
	GENERATED_BODY()

public:
	/** Changes the source and refreshes the registered input on the next publication update. */
	UFUNCTION(BlueprintSetter, Category = "Waves")
	WATER_API void SetWaterWaves(UWaterWavesBase* InWaterWaves);

	/** Estimated vertical displacement in cm at full influence, before distance and edge fades. */
	float GetMaxWaveHeight() const;

#if WITH_EDITOR
	/** Details dropdown restrictions for the selected wave source. */
	UFUNCTION()
	TArray<FString> GetRestrictedWaveDirectionModes() const;
#endif

protected:
	// Begin IWaterInput interface
	virtual bool IsReady() const override;
	virtual FWaterInputProxy* CreateWaterInputProxy() const override;
	// End IWaterInput interface

	virtual FFloatInterval GetDisplacementZRange() const override;

#if WITH_EDITOR
	virtual void OnRegister() override;
	virtual void OnUnregister() override;

	virtual void PreEditChange(FProperty* PropertyThatWillChange) override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;

	void RegisterOnUpdateWavesData(bool bRegister);

	void OnWavesDataUpdated(UWaterWavesBase* InWaterWaves, EPropertyChangeType::Type InChangeType);
#endif

protected:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, BlueprintSetter = SetWaterWaves, Instanced, Interp, Category = "Waves", DisplayName = "Waves Source")
	TObjectPtr<UWaterWavesBase> WaterWaves = nullptr;

	/** Foam generation multiplier for this wave input. Zero disables its foam contribution. */
	UPROPERTY(EditAnywhere, Category = "Foam", meta = (ClampMin = "0.0"))
	float FoamGenerationStrength = 1.0f;

	UPROPERTY(EditAnywhere, Category = "Waves", meta = (ShowOnlyInnerProperties))
	FWaterInputDirectionSettings WaveDirection;
};
