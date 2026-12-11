// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "CascadeToNiagaraConverterV2.h"
#include "Tests/CascadeConvMaterialTestUtils.h"
#include "Tools/CascadeConvConversionReport.h"

#include "Engine/StaticMesh.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionDynamicParameter.h"
#include "Misc/AutomationTest.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "Particles/Parameter/ParticleModuleParameterDynamic.h"
#include "Particles/ParticleLODLevel.h"
#include "Particles/ParticleModuleRequired.h"
#include "Particles/ParticleSpriteEmitter.h"
#include "Particles/ParticleSystem.h"
#include "Particles/TypeData/ParticleModuleTypeDataGpu.h"
#include "Particles/TypeData/ParticleModuleTypeDataMesh.h"
#include "UObject/Package.h"

namespace CascadeConvDynamicParameterDefaultTestsPrivate
{
	bool FindEmitterSpawnDefault(const FVersionedNiagaraEmitterData& EmitterData, FVector4f& OutValue)
	{
		const UNiagaraScript* Script = EmitterData.EmitterSpawnScriptProps.Script;
		if (Script == nullptr)
		{
			return false;
		}
		TArray<FNiagaraVariable> Variables;
		Script->RapidIterationParameters.GetParameters(Variables);
		for (const FNiagaraVariable& Variable : Variables)
		{
			// Rapid iteration names carry the emitter's name in place of the Emitter namespace.
			if (Variable.GetType() == FNiagaraTypeDefinition::GetVec4Def() && Variable.GetName().ToString().EndsWith(TEXT(".CascadeDynamicMaterialParameter")))
			{
				OutValue = Script->RapidIterationParameters.GetParameterValue<FVector4f>(Variable);
				return true;
			}
		}
		return false;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvDynamicParameterDefaultTest, "CascadeConvV2.Material.DynamicParameterDefaultsToCascadeNull",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvDynamicParameterDefaultTest::RunTest(const FString& Parameters)
{
	using namespace CascadeConvDynamicParameterDefaultTestsPrivate;

	// Cascade draws dynamic parameter 0 at (1,0,0,1) for an emitter without a Parameter Dynamic module, or (0,0,0,0) on the GPU, whatever the material's defaults.
	const FName EmitterDefault(TEXT("Emitter.CascadeDynamicMaterialParameter"));
	const FVector4f CpuValue(1.0f, 0.0f, 0.0f, 1.0f);
	const FVector4f GpuValue(0.0f, 0.0f, 0.0f, 0.0f);
	struct FDefaultCase
	{
		const TCHAR* Name;
		FLinearColor MaterialDefault;
		bool bParameterDynamicModule;
		bool bMesh;
		bool bGpu;
		bool bExpectBound;
	};
	const FDefaultCase Cases[] = {
		{ TEXT("No module, non-unit material default"), FLinearColor(0.5f, 0.25f, 0.0f, 2.0f), false, false, false, true },
		{ TEXT("No module, unit material default"), FLinearColor::White, false, false, false, true },
		{ TEXT("No module, material default matches Cascade"), FLinearColor(1.0f, 0.0f, 0.0f, 1.0f), false, false, false, false },
		{ TEXT("Parameter Dynamic module"), FLinearColor(0.5f, 0.25f, 0.0f, 2.0f), true, false, false, false },
		{ TEXT("Mesh without render data"), FLinearColor(0.5f, 0.25f, 0.0f, 2.0f), false, true, false, true },
		{ TEXT("GPU, unit material default"), FLinearColor::White, false, false, true, true },
		{ TEXT("GPU, material default matches Cascade"), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f), false, false, true, false },
	};
	AddExpectedError(TEXT("Material policy cannot inspect mesh sections"), EAutomationExpectedErrorFlags::Contains, 1);
	for (const FDefaultCase& Case : Cases)
	{
		const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UMaterial* Material = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Material"))), TEXT("Material"), RF_Public | RF_Standalone);
		Material->bAutomaticallySetUsageInEditor = false;
		UMaterialExpressionDynamicParameter* DynamicParameter = NewObject<UMaterialExpressionDynamicParameter>(Material);
		DynamicParameter->DefaultValue = Case.MaterialDefault;
		Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(DynamicParameter);

		UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("Source"))), TEXT("Source"), RF_Public | RF_Standalone);
		UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
		Emitter->SetEmitterName(TEXT("Sprites"));
		Emitter->CreateLODLevel(0);
		UParticleLODLevel* Lod = Emitter->GetLODLevel(0);
		Lod->RequiredModule->Material = Material;
		if (Case.bParameterDynamicModule)
		{
			Lod->Modules.Add(NewObject<UParticleModuleParameterDynamic>(Source));
		}
		if (Case.bMesh)
		{
			UStaticMesh* Mesh = NewObject<UStaticMesh>(CreatePackage(*(Folder / TEXT("Mesh"))), TEXT("Mesh"), RF_Public | RF_Standalone);
			Mesh->GetStaticMaterials().Add(FStaticMaterial(Material));
			UParticleModuleTypeDataMesh* MeshTypeData = NewObject<UParticleModuleTypeDataMesh>(Source);
			MeshTypeData->Mesh = Mesh;
			Lod->TypeDataModule = MeshTypeData;
		}
		if (Case.bGpu)
		{
			Lod->TypeDataModule = NewObject<UParticleModuleTypeDataGpu>(Source);
		}
		Source->Emitters.Add(Emitter);

		FCascadeConvConversionReport Report;
		UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_DynamicParameterDefault"), &Report, FCascadeConvOptions());
		const FVersionedNiagaraEmitterData* EmitterData = Converted != nullptr && Converted->GetEmitterHandles().Num() == 1 ? Converted->GetEmitterHandles()[0].GetEmitterData() : nullptr;
		const UNiagaraRendererProperties* Renderer = EmitterData != nullptr && EmitterData->GetRenderers().Num() == 1 ? EmitterData->GetRenderers()[0] : nullptr;
		const UNiagaraSpriteRendererProperties* Sprite = Cast<UNiagaraSpriteRendererProperties>(Renderer);
		const UNiagaraMeshRendererProperties* MeshRenderer = Cast<UNiagaraMeshRendererProperties>(Renderer);
		const FNiagaraVariableAttributeBinding* Binding = Case.bMesh ? (MeshRenderer != nullptr ? &MeshRenderer->DynamicMaterialBinding : nullptr) : (Sprite != nullptr ? &Sprite->DynamicMaterialBinding : nullptr);
		if (TestNotNull(FString::Printf(TEXT("%s: converted renderer"), Case.Name), Binding))
		{
			const FName Bound = Binding->GetName();
			TestEqual(FString::Printf(TEXT("%s: dynamic material binding %s"), Case.Name, *Bound.ToString()), Bound == EmitterDefault && !Binding->IsParticleBinding(), Case.bExpectBound);
		}
		FVector4f Value;
		if (Case.bExpectBound && TestTrue(FString::Printf(TEXT("%s: emitter spawn sets the default"), Case.Name), EmitterData != nullptr && FindEmitterSpawnDefault(*EmitterData, Value)))
		{
			const FVector4f& Expected = Case.bGpu ? GpuValue : CpuValue;
			TestTrue(FString::Printf(TEXT("%s: default %s, expected %s"), Case.Name, *Value.ToString(), *Expected.ToString()), Value.Equals(Expected));
		}
		CascadeConvMaterialTests::CleanupAssets(Folder);
	}
	return true;
}

#endif
