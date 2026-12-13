// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Stateless/Modules/NiagaraStatelessModule_MeshIndex.h"
#include "Stateless/NiagaraStatelessParticleSimContext.h"

#include "Interfaces/ITargetPlatform.h"
#include "Math/WeightedRandomSampler.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraStatelessModule_MeshIndex)

namespace NSMMeshIndexPrivate
{
	struct FMeshIndexWeightedSampler : public FWeightedRandomSampler
	{
		explicit FMeshIndexWeightedSampler(TArray<float> InPerEntryWeight)
			: PerEntryWeight(MoveTemp(InPerEntryWeight))
		{
			for (float Weight : PerEntryWeight)
			{
				TotalWeight += Weight;
			}
		}

		virtual float GetWeights(TArray<float>& OutWeights) override
		{
			OutWeights = PerEntryWeight;
			return TotalWeight;
		}

		TArray<float> PerEntryWeight;
		float TotalWeight = 0.0f;
	};

	struct FModuleBuiltData
	{
		int	Index				= 0;
		int	TableOffset			= INDEX_NONE;
		int	TableNumElements	= 0;

		int MeshIndexOffset		= INDEX_NONE;

		FUintVector3 Distribution = FUintVector3::ZeroValue;
	};

	static void ParticleSimulate(const NiagaraStateless::FParticleSimulationContext& ParticleSimulationContext)
	{
		using namespace NiagaraStateless;

		const FModuleBuiltData* ModuleBuiltData = ParticleSimulationContext.ReadBuiltData<FModuleBuiltData>();

		const bool bIsParameter = (ModuleBuiltData->Index & 0x80000000) != 0;
		int32 MeshIndex = ModuleBuiltData->Index & ~0x80000000;;
		if (bIsParameter)
		{
			MeshIndex = ParticleSimulationContext.GetParameterBufferInt(MeshIndex, 0);
		}

		if (ModuleBuiltData->TableNumElements < 0)
		{
			const bool bLookupUniqueID = FNiagaraStatelessBuiltDistribution::GetLookupValueMode(ModuleBuiltData->Distribution) == uint8(ENiagaraDistributionIndexLookupValueMode::UniqueID);
			const float* NormalizedAgeData = ParticleSimulationContext.GetParticleNormalizedAge();
			const int32* UniqueIDData = ParticleSimulationContext.GetParticleUniqueID();
			for (uint32 i = 0; i < ParticleSimulationContext.GetNumInstances(); ++i)
			{
				const float LookupValue = bLookupUniqueID ? float(UniqueIDData[i]) : NormalizedAgeData[i];
				const int32 ArrayMeshIndex = int32(ParticleSimulationContext.SampleDistributionValue<float>(ModuleBuiltData->Distribution, i, 0, LookupValue));
				ParticleSimulationContext.WriteParticleVariable(ModuleBuiltData->MeshIndexOffset, i, ArrayMeshIndex);
			}
		}
		else if (ModuleBuiltData->TableNumElements > 0)
		{
			for (uint32 i = 0; i < ParticleSimulationContext.GetNumInstances(); ++i)
			{
				const FVector2f Rand = ParticleSimulationContext.RandomFloat2(i, 0);
				const int32 Column = FMath::Min(int32(Rand.X * static_cast<float>(ModuleBuiltData->TableNumElements)), ModuleBuiltData->TableNumElements - 1);
				int32 SelectedMeshIndex = MeshIndex + Column;
				if (ModuleBuiltData->TableOffset != INDEX_NONE)
				{
					const float Probability = ParticleSimulationContext.GetStaticFloat<float>(ModuleBuiltData->TableOffset, (Column * 3) + 0);
					SelectedMeshIndex = int32(ParticleSimulationContext.GetStaticFloat<float>(ModuleBuiltData->TableOffset, (Column * 3) + (Rand.Y > Probability ? 2 : 1)));
				}
				ParticleSimulationContext.WriteParticleVariable(ModuleBuiltData->MeshIndexOffset, i, SelectedMeshIndex);
			}
		}
		else
		{
			for (uint32 i = 0; i < ParticleSimulationContext.GetNumInstances(); ++i)
			{
				ParticleSimulationContext.WriteParticleVariable(ModuleBuiltData->MeshIndexOffset, i, MeshIndex);
			}
		}
	}

	static void BuildWeightedData(const FNiagaraStatelessEmitterDataBuildContext& BuildContext, TConstArrayView<FNiagaraStatelessMeshIndexWeight> MeshIndexWeights, FModuleBuiltData& BuiltData)
	{
		if (MeshIndexWeights.Num() <= 1)
		{
			BuiltData.Index = MeshIndexWeights.Num() == 1 ? FMath::Max(MeshIndexWeights[0].MeshIndex, 0) : 0;
			return;
		}

		TArray<float> PerEntryWeight;
		PerEntryWeight.Reserve(MeshIndexWeights.Num());
		float TotalWeight = 0.0f;
		for (const FNiagaraStatelessMeshIndexWeight& Entry : MeshIndexWeights)
		{
			TotalWeight += PerEntryWeight.Add_GetRef(FMath::Max(Entry.Weight, 0.0f));
		}

		if (TotalWeight <= 0.0f)
		{
			for (float& Weight : PerEntryWeight)
			{
				Weight = 1.0f;
			}
		}

		FMeshIndexWeightedSampler Sampler(MoveTemp(PerEntryWeight));
		Sampler.Initialize();

		// Each column holds its probability, its own mesh index and its alias mesh index
		const int32 NumTableEntries = Sampler.GetNumEntries();
		TArray<float, TInlineAllocator<48>> StaticData;
		StaticData.AddUninitialized(NumTableEntries * 3);
		for (int32 i = 0; i < NumTableEntries; ++i)
		{
			StaticData[i * 3 + 0] = Sampler.GetProb()[i];
			StaticData[i * 3 + 1] = float(FMath::Max(MeshIndexWeights[i].MeshIndex, 0));
			StaticData[i * 3 + 2] = float(FMath::Max(MeshIndexWeights[Sampler.GetAlias()[i]].MeshIndex, 0));
		}

		BuiltData.Index = 0;
		BuiltData.TableNumElements = NumTableEntries;
		BuiltData.TableOffset = BuildContext.AddStaticData(StaticData);
	}

	static void BuildRangeData(const FNiagaraStatelessRangeInt& MeshIndexRange, FModuleBuiltData& BuiltData)
	{
		// Negative indices are clamped as the top bit of the built index flags a parameter binding
		const int32 FirstIndex = FMath::Max(FMath::Min(MeshIndexRange.Min, MeshIndexRange.Max), 0);
		const int32 LastIndex = FMath::Max(FMath::Max(MeshIndexRange.Min, MeshIndexRange.Max), 0);
		const int32 NumIndices = int32(FMath::Min<int64>(int64(LastIndex) - int64(FirstIndex) + 1, MAX_int32));

		BuiltData.Index = FirstIndex;
		BuiltData.TableNumElements = NumIndices > 1 ? NumIndices : 0;
	}
}

void UNiagaraStatelessModule_MeshIndex::BuildEmitterData(const FNiagaraStatelessEmitterDataBuildContext& BuildContext) const
{
	using namespace NSMMeshIndexPrivate;

	FModuleBuiltData* BuiltData = BuildContext.AllocateBuiltData<FModuleBuiltData>();
	if (!IsModuleEnabled())
	{
		return;
	}

	const FNiagaraStatelessGlobals& StatelessGlobals = FNiagaraStatelessGlobals::Get();
	BuiltData->MeshIndexOffset = BuildContext.FindParticleVariableIndex(StatelessGlobals.MeshIndexVariable);
	if (BuiltData->MeshIndexOffset == INDEX_NONE)
	{
		return;
	}

	if (SelectionMode == ENSMMeshIndexSelectionMode::Weighted)
	{
		BuildWeightedData(BuildContext, MeshIndexWeights, *BuiltData);
	}
	else if (MeshIndex.IsArray())
	{
		BuiltData->TableNumElements = -1;
		BuiltData->Distribution = BuildContext.AddDistribution(MeshIndex);
	}
	else
	{
		const FNiagaraStatelessRangeInt MeshIndexRange = BuildContext.ConvertDistributionToRange(MeshIndex, 0);
		if (MeshIndexRange.ParameterOffset != INDEX_NONE)
		{
			BuiltData->Index = MeshIndexRange.ParameterOffset | 0x80000000;
		}
		else
		{
			BuildRangeData(MeshIndexRange, *BuiltData);
		}
	}

	BuildContext.AddParticleSimulationExecSimulate(&ParticleSimulate);
}

void UNiagaraStatelessModule_MeshIndex::BuildShaderParameters(FNiagaraStatelessShaderParametersBuilder& ShaderParametersBuilder) const
{
	ShaderParametersBuilder.AddParameterNestedStruct<FParameters>();
}

void UNiagaraStatelessModule_MeshIndex::SetShaderParameters(const FNiagaraStatelessSetShaderParameterContext& SetShaderParameterContext) const
{
	using namespace NSMMeshIndexPrivate;

	FParameters* Parameters = SetShaderParameterContext.GetParameterNestedStruct<FParameters>();
	const FModuleBuiltData* ModuleBuiltData = SetShaderParameterContext.ReadBuiltData<FModuleBuiltData>();
	Parameters->MeshIndex_Index				= ModuleBuiltData->Index;
	Parameters->MeshIndex_TableOffset		= ModuleBuiltData->TableOffset;
	Parameters->MeshIndex_TableNumElements	= ModuleBuiltData->TableNumElements;
	Parameters->MeshIndex_Distribution		= ModuleBuiltData->Distribution;
}

void UNiagaraStatelessModule_MeshIndex::Serialize(FArchive& Ar)
{
#if WITH_EDITORONLY_DATA
	// When cooking strip the weights if they are unused, the editor copy is kept so toggling the selection mode does not lose them
	TOptional<TGuardValue<TArray<FNiagaraStatelessMeshIndexWeight>>> MeshIndexWeightsGuard;
	if (Ar.IsCooking() && Ar.CookingTarget()->RequiresCookedData() && SelectionMode != ENSMMeshIndexSelectionMode::Weighted)
	{
		MeshIndexWeightsGuard.Emplace(MeshIndexWeights, TArray<FNiagaraStatelessMeshIndexWeight>());
	}
#endif

	Super::Serialize(Ar);
}

#if WITH_EDITORONLY_DATA
const TCHAR* UNiagaraStatelessModule_MeshIndex::GetShaderTemplatePath() const
{
	return TEXT("/Plugin/FX/Niagara/Private/Stateless/Modules/NiagaraStatelessModule_MeshIndex.ush");
}

void UNiagaraStatelessModule_MeshIndex::GetOutputVariables(TArray<FNiagaraVariableBase>& OutVariables, EVariableFilter Filter) const
{
	const FNiagaraStatelessGlobals& StatelessGlobals = FNiagaraStatelessGlobals::Get();
	OutVariables.AddUnique(StatelessGlobals.MeshIndexVariable);
}

void UNiagaraStatelessModule_MeshIndex::PostLoad()
{
	Super::PostLoad();

	if (MeshIndexWeight_DEPRECATED.Num() > 0)
	{
		// Legacy weights were positional from Min, only applied to ranges of 2 to 256 indices, and indices past the end of the array had zero weight
		const int64 LegacyRangeScale = int64(MeshIndex.Max) - int64(MeshIndex.Min);
		if (MeshIndex.IsRange() && LegacyRangeScale > 0 && LegacyRangeScale < 256)
		{
			SelectionMode = ENSMMeshIndexSelectionMode::Weighted;
			MeshIndexWeights.Reset(int32(LegacyRangeScale) + 1);
			for (int32 i = 0; i <= int32(LegacyRangeScale); ++i)
			{
				FNiagaraStatelessMeshIndexWeight& Entry = MeshIndexWeights.AddDefaulted_GetRef();
				Entry.MeshIndex = MeshIndex.Min + i;
				Entry.Weight = MeshIndexWeight_DEPRECATED.IsValidIndex(i) ? FMath::Max(MeshIndexWeight_DEPRECATED[i], 0.0f) : 0.0f;
			}
		}
		MeshIndexWeight_DEPRECATED.Empty();
	}
}
#endif
