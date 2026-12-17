// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "AsyncFunctionResult/AsyncFunctionResult.h"
#include "DNA3ScriptResult.h"
#include "RL5Configuration.h"
#include "RL5ResidencyStats.h"
#include "UObject/ObjectMacros.h"

#include "RL5ScriptResult.generated.h"

// What a rig of a DNA3 asset is made from on this machine now, and why.
USTRUCT(BlueprintType)
struct FRL5CompiledUnitsStatus
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	ERL5UnitRepresentation Representation = ERL5UnitRepresentation::Compiled;

	// The library's status name of the compiled units' validation: Ok where they restore, else why the rig compiles
	// from source.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Status;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	bool bHasResidency = false;
};

// rl5::Stats of a standing rig, with the kernels its configuration runs and its LOD count; NumLanes stays 0: a rig holds no instance's lanes.
USTRUCT(BlueprintType)
struct FRL5RigStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	ERL5InstructionSet InstructionSet = ERL5InstructionSet::Any;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	ERL5FloatingPointType FloatingPointType = ERL5FloatingPointType::Float;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	ERL5FloatingPointModel FloatingPointModel = ERL5FloatingPointModel::Default;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumLODs = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumUnits = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumSteps = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumOrderedLODs = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumControlSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumTransformSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumBlendShapeWeightSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumAnimatedMapSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumMaskSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumIntermediateSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumLanes = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumRestoredUnits = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumRefusedUnits = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumDamagedUnits = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumAdaptedUnits = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumBlockLayoutUnits = 0;
};

// The stats of one residency a scripted call reads; the defaults where Result is not Ok.
USTRUCT(BlueprintType)
struct FRL5ResidencyStatsResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FRL5ResidencyStats Stats;
};

// The records of the residencies a scripted call lists; none where Result is not Ok.
USTRUCT(BlueprintType)
struct FRL5ResidencyListResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FRL5ResidencyStats> Residencies;
};

// The values of one output address space of a rig after one evaluation, by the objects FRL5RigNames names in it.
USTRUCT(BlueprintType)
struct FRL5EvaluationOutputs
{
	GENERATED_BODY()

	// The library's name of the address space.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FName AddressSpace;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FName> Names;

	// Values is Names.Num() runs of this many; a joint's are deltas from the rig's.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumValuesPerName = 1;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<float> Values;
};

USTRUCT(BlueprintType)
struct FRL5EvaluationValue
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FRL5EvaluationOutputs> Outputs;
};

// The awaitable result of one evaluation of a rig; completed exactly once, by Complete.
UCLASS(BlueprintType, MinimalAPI)
class URL5EvaluationResult : public UAsyncFunctionResult
{
	GENERATED_BODY()

public:
	// Ok completes with the value, on the game thread alone; any other status of Value.Result by
	// UE::DNA3Module::CompleteRefused, on any thread.
	RL5MODULE_API void Complete(FRL5EvaluationValue&& InValue);

	UPROPERTY(BlueprintReadOnly, Category = "AsyncFunctionResult")
	FRL5EvaluationValue Value;
};
