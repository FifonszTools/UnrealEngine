// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "CascadeToNiagaraConverterV2.h"
#include "Core/CascadeConvMaterialConversion.h"
#include "Tests/CascadeConvMaterialTestUtils.h"
#include "Tools/CascadeConvConversionReport.h"

#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraMessages.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "ObjectTools.h"
#include "Engine/StaticMesh.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Editor/TransBuffer.h"
#include "Misc/ScopeExit.h"
#include "UObject/StrongObjectPtr.h"
#include "StaticMeshResources.h"
#include "Distributions/DistributionFloatConstant.h"
#include "Particles/Lifetime/ParticleModuleLifetime.h"
#include "Particles/ParticleLODLevel.h"
#include "Particles/ParticleModuleRequired.h"
#include "Particles/ParticleSpriteEmitter.h"
#include "Particles/ParticleSystem.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "HAL/FileManager.h"

namespace
{
	// The module's default lifetime is 0, which Cascade treats as immortal and the Lightweight classifier blocks.
	UParticleModuleLifetime* MakeFiniteLifetime(UParticleSystem* Source)
	{
		UParticleModuleLifetime* Lifetime = NewObject<UParticleModuleLifetime>(Source);
		UDistributionFloatConstant* Value = NewObject<UDistributionFloatConstant>(Lifetime);
		Value->Constant = 1.0f;
		Lifetime->Lifetime.Distribution = Value;
		return Lifetime;
	}

	UMaterialInterface* FindSpriteMaterial(const UNiagaraSystem* System, bool bStateless)
	{
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (bStateless)
			{
				if (const UNiagaraStatelessEmitter* Emitter = Handle.GetStatelessEmitter())
				{
					for (UNiagaraRendererProperties* Renderer : Emitter->GetRenderers())
					{
						if (const UNiagaraSpriteRendererProperties* Sprite = Cast<UNiagaraSpriteRendererProperties>(Renderer))
						{
							return Sprite->Material;
						}
					}
				}
			}
			else if (const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData())
			{
				for (UNiagaraRendererProperties* Renderer : Data->GetRenderers())
				{
					if (const UNiagaraSpriteRendererProperties* Sprite = Cast<UNiagaraSpriteRendererProperties>(Renderer))
					{
						return Sprite->Material;
					}
				}
			}
		}
		return nullptr;
	}

	bool HasMissingMaterialWarning(const FCascadeConvEmitterReport& Emitter)
	{
		return Emitter.Messages.ContainsByPredicate([](const FCascadeConvMessage& Message) { return Message.MessageSeverity == ENiagaraMessageSeverity::Warning && Message.Message.Contains(TEXT("Renderer has no material")); });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialBothEmitterPathsTest, "CascadeConvV2.MaterialPolicy.StatefulAndLightweight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialBothEmitterPathsTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UMaterial* Material = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("SourceMaterial"))), TEXT("SourceMaterial"), RF_Public | RF_Standalone);
	Material->bAutomaticallySetUsageInEditor = false;
	UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("SourceSystem"))), TEXT("SourceSystem"), RF_Public | RF_Standalone);
	UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
	Emitter->SetEmitterName(TEXT("SpriteEmitter"));
	Emitter->CreateLODLevel(0);
	UParticleLODLevel* LOD = Emitter->GetLODLevel(0);
	LOD->RequiredModule->Material = Material;
	LOD->RequiredModule->bUseLocalSpace = true;
	// Lightweight eligibility needs a finite lifetime
	LOD->Modules.Add(MakeFiniteLifetime(Source));
	Source->Emitters.Add(Emitter);

	FCascadeConvOptions StatefulOptions;
	StatefulOptions.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::CreateCopies;
	FCascadeConvConversionReport StatefulReport;
	UNiagaraSystem* Stateful = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_StatefulTest"), &StatefulReport, StatefulOptions);
	TestNotNull(TEXT("Stateful system created"), Stateful);
	TestTrue(TEXT("Stateful policy succeeds"), StatefulReport.bSuccess);
	TestEqual(TEXT("Stateful material variant recorded"), StatefulReport.ModifiedMaterialPackages.Num(), 1);
	UMaterialInterface* StatefulMaterial = Stateful ? FindSpriteMaterial(Stateful, false) : nullptr;
	TestNotNull(TEXT("Stateful sprite material assigned"), StatefulMaterial);
	if (StatefulMaterial != nullptr)
	{
		TestTrue(TEXT("Stateful sprite usage available"), StatefulMaterial->GetUsageByFlag(MATUSAGE_NiagaraSprites));
		TestTrue(TEXT("Stateful uses material variant"), StatefulMaterial != Material);
	}

	FCascadeConvOptions LightweightOptions;
	LightweightOptions.bConvertToLightweightEmitters = true;
	LightweightOptions.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::CreateCopies;
	FCascadeConvConversionReport LightweightReport;
	UNiagaraSystem* Lightweight = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_LightweightTest"), &LightweightReport, LightweightOptions);
	TestNotNull(TEXT("Lightweight system created"), Lightweight);
	TestTrue(TEXT("Lightweight policy succeeds"), LightweightReport.bSuccess);
	TestEqual(TEXT("Lightweight material variant recorded"), LightweightReport.ModifiedMaterialPackages.Num(), 1);
	UMaterialInterface* LightweightMaterial = Lightweight ? FindSpriteMaterial(Lightweight, true) : nullptr;
	TestNotNull(TEXT("Lightweight sprite material assigned"), LightweightMaterial);
	if (LightweightMaterial != nullptr)
	{
		TestTrue(TEXT("Lightweight sprite usage available"), LightweightMaterial->GetUsageByFlag(MATUSAGE_NiagaraSprites));
		TestTrue(TEXT("Lightweight uses material variant"), LightweightMaterial != Material);
	}
	TestFalse(TEXT("Original usage remains disabled"), Material->GetUsageByFlag(MATUSAGE_NiagaraSprites));
	TestFalse(TEXT("Original package remains clean"), Material->GetOutermost()->IsDirty());

	CascadeConvMaterialTests::CleanupAssets(Folder);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialInstanceUpdateTest, "CascadeConvV2.MaterialPolicy.UpdateInstanceOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialInstanceUpdateTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UMaterial* Parent = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Parent"))), TEXT("Parent"), RF_Public | RF_Standalone);
	Parent->bAutomaticallySetUsageInEditor = false;
	UMaterialInstanceConstant* Leaf = NewObject<UMaterialInstanceConstant>(CreatePackage(*(Folder / TEXT("Leaf"))), TEXT("Leaf"), RF_Public | RF_Standalone);
	Leaf->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(Parent);
	UNiagaraSpriteRendererProperties* Sprite = NewObject<UNiagaraSpriteRendererProperties>();
	Sprite->Material = Leaf;
	TArray<CascadeConvMaterials::FRendererInput> Inputs = {
		{ Sprite, [](const FString&, ENiagaraMessageSeverity) {} }
	};
	const CascadeConvMaterials::FResult Result = CascadeConvMaterials::Resolve(Inputs, ECascadeConvMaterialUsagePolicy::UpdateExisting, Folder);
	TestTrue(TEXT("Instance update succeeds"), Result.bSuccess);
	TestTrue(TEXT("Renderer retains leaf identity"), Sprite->Material == Leaf);
	TestTrue(TEXT("Leaf usage enabled"), Leaf->GetUsageByFlag(MATUSAGE_NiagaraSprites));
	TestFalse(TEXT("Parent usage unchanged"), Parent->GetUsageByFlag(MATUSAGE_NiagaraSprites));
	TestEqual(TEXT("Only leaf package recorded"), Result.ModifiedMaterialPackages.Num(), 1);
	if (Result.ModifiedMaterialPackages.Num() == 1)
	{
		TestEqual(TEXT("Exact leaf package"), Result.ModifiedMaterialPackages[0], Leaf->GetOutermost()->GetName());
	}
	Sprite->Material = nullptr;
	ObjectTools::DeleteObjectsUnchecked({ Leaf, Parent });
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialMeshSlotsTest, "CascadeConvV2.MaterialPolicy.MeshSparseFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialMeshSlotsTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("Engine cube fixture available"), Cube))
	{
		return false;
	}
	UStaticMesh* Mesh = DuplicateObject<UStaticMesh>(Cube, CreatePackage(*(Folder / TEXT("Mesh"))), TEXT("Mesh"));
	if (!TestNotNull(TEXT("Private mesh fixture duplicated"), Mesh) || !TestNotNull(TEXT("Private mesh has render data"), Mesh->GetRenderData()))
	{
		CascadeConvMaterialTests::CleanupAssets(Folder);
		return false;
	}
	if (!TestTrue(TEXT("Render data is private to fixture"), Mesh->GetRenderData() != Cube->GetRenderData()))
	{
		CascadeConvMaterialTests::CleanupAssets(Folder);
		return false;
	}
	UMaterial* Compatible = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Compatible"))), TEXT("Compatible"), RF_Public | RF_Standalone);
	Compatible->SetUsageByFlag(MATUSAGE_NiagaraMeshParticles, true);
	UMaterial* Missing = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Missing"))), TEXT("Missing"), RF_Public | RF_Standalone);
	Missing->bAutomaticallySetUsageInEditor = false;
	UMaterial* Stale = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Stale"))), TEXT("Stale"), RF_Public | RF_Standalone);
	Mesh->GetStaticMaterials().SetNum(4);
	Mesh->GetStaticMaterials()[0].MaterialInterface = Compatible;
	Mesh->GetStaticMaterials()[3].MaterialInterface = Missing;
	for (FStaticMeshLODResources& LOD : Mesh->GetRenderData()->LODResources)
	{
		if (LOD.Sections.IsEmpty())
		{
			continue;
		}
		FStaticMeshSection ExtraSection = LOD.Sections[0];
		ExtraSection.MaterialIndex = 3;
		LOD.Sections.Add(ExtraSection);
	}
	UNiagaraMeshRendererProperties* Renderer = NewObject<UNiagaraMeshRendererProperties>();
	FNiagaraMeshRendererMeshProperties Entry;
	Entry.Mesh = Mesh;
	Renderer->Meshes.Add(Entry);
	Renderer->bOverrideMaterials = false;
	Renderer->OverrideMaterials.SetNum(4);
	Renderer->OverrideMaterials[0].ExplicitMat = Stale;
	Renderer->OverrideMaterials[3].ExplicitMat = Stale;
	TArray<CascadeConvMaterials::FRendererInput> Inputs = {
		{ Renderer, [](const FString&, ENiagaraMessageSeverity) {} }
	};
	const CascadeConvMaterials::FResult Inactive = CascadeConvMaterials::Resolve(Inputs, ECascadeConvMaterialUsagePolicy::CreateCopies, Folder);
	TestTrue(TEXT("Sparse fallback resolved"), Inactive.bSuccess);
	TestTrue(TEXT("Overrides enabled for replacement"), Renderer->bOverrideMaterials);
	TestTrue(TEXT("Sparse slot retained"), Renderer->OverrideMaterials.IsValidIndex(3));
	TestNull(TEXT("Inactive stale slot cleared"), Renderer->OverrideMaterials[0].ExplicitMat.Get());
	UMaterialInstanceConstant* Copy = Renderer->OverrideMaterials.IsValidIndex(3) ? Cast<UMaterialInstanceConstant>(Renderer->OverrideMaterials[3].ExplicitMat) : nullptr;
	TestNotNull(TEXT("Sparse slot receives instance variant"), Copy);
	if (Copy)
	{
		TestTrue(TEXT("Sparse fallback parent retained"), Copy->Parent == Missing);
		TestTrue(TEXT("Sparse fallback usage enabled"), Copy->GetUsageByFlag(MATUSAGE_NiagaraMeshParticles));
	}
	TestTrue(TEXT("Compatible mesh slot unchanged"), Mesh->GetMaterial(0) == Compatible);
	TestTrue(TEXT("Missing mesh slot unchanged"), Mesh->GetMaterial(3) == Missing);
	TestEqual(TEXT("Only variant package recorded"), Inactive.ModifiedMaterialPackages.Num(), 1);
	if (Inactive.ModifiedMaterialPackages.Num() == 1)
	{
		const FString Filename = FPackageName::LongPackageNameToFilename(Inactive.ModifiedMaterialPackages[0], FPackageName::GetAssetPackageExtension());
		TestFalse(TEXT("Resolver does not save copy"), IFileManager::Get().FileExists(*Filename));
	}

	UNiagaraMeshRendererProperties* NullOverrideRenderer = NewObject<UNiagaraMeshRendererProperties>();
	NullOverrideRenderer->Meshes.Add(Entry);
	NullOverrideRenderer->bOverrideMaterials = true;
	NullOverrideRenderer->OverrideMaterials.SetNum(4);
	Inputs[0].Renderer = NullOverrideRenderer;
	const CascadeConvMaterials::FResult NullOverride = CascadeConvMaterials::Resolve(Inputs, ECascadeConvMaterialUsagePolicy::CreateCopies, Folder);
	TestTrue(TEXT("Null override falls back to mesh slot"), NullOverride.bSuccess);
	TestNull(TEXT("Compatible slot remains null override"), NullOverrideRenderer->OverrideMaterials[0].ExplicitMat.Get());
	TestNotNull(TEXT("Null sparse slot gets replacement"), NullOverrideRenderer->OverrideMaterials[3].ExplicitMat.Get());

	UNiagaraMeshRendererProperties* PartialRenderer = NewObject<UNiagaraMeshRendererProperties>();
	PartialRenderer->Meshes.Add(Entry);
	PartialRenderer->bOverrideMaterials = true;
	PartialRenderer->OverrideMaterials.SetNum(1);
	Inputs[0].Renderer = PartialRenderer;
	const CascadeConvMaterials::FResult Partial = CascadeConvMaterials::Resolve(Inputs, ECascadeConvMaterialUsagePolicy::CreateCopies, Folder);
	TestTrue(TEXT("Partial override falls back to sparse mesh slot"), Partial.bSuccess);
	TestTrue(TEXT("Partial override expands at original index"), PartialRenderer->OverrideMaterials.IsValidIndex(3));
	TestNotNull(TEXT("Partial sparse slot gets replacement"), PartialRenderer->OverrideMaterials.IsValidIndex(3) ? PartialRenderer->OverrideMaterials[3].ExplicitMat.Get() : nullptr);

	Renderer->Meshes.Reset();
	NullOverrideRenderer->Meshes.Reset();
	PartialRenderer->Meshes.Reset();
	Renderer->OverrideMaterials.Reset();
	NullOverrideRenderer->OverrideMaterials.Reset();
	PartialRenderer->OverrideMaterials.Reset();
	CascadeConvMaterialTests::CleanupAssets(Folder);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialDisabledEmitterTest, "CascadeConvV2.MaterialPolicy.DisabledEmitter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialDisabledEmitterTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UMaterial* Material = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("SourceMaterial"))), TEXT("SourceMaterial"), RF_Public | RF_Standalone);
	Material->bAutomaticallySetUsageInEditor = false;
	UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("SourceSystem"))), TEXT("SourceSystem"), RF_Public | RF_Standalone);
	UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
	Emitter->SetEmitterName(TEXT("DisabledSprite"));
	Emitter->CreateLODLevel(0);
	UParticleLODLevel* LOD = Emitter->GetLODLevel(0);
	LOD->bEnabled = false;
	LOD->RequiredModule->Material = Material;
	LOD->RequiredModule->bUseLocalSpace = true;
	// Lightweight eligibility needs a finite lifetime
	LOD->Modules.Add(MakeFiniteLifetime(Source));
	Source->Emitters.Add(Emitter);

	TArray<UObject*> CreatedAssets;
	for (bool bLightweight : { false, true })
	{
		FCascadeConvOptions Options;
		Options.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::Preserve;
		Options.bConvertToLightweightEmitters = bLightweight;
		FCascadeConvConversionReport Report;
		UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, bLightweight ? TEXT("_DisabledLWE") : TEXT("_DisabledStateful"), &Report, Options);
		if (!TestNotNull(TEXT("Disabled emitter system created"), Converted))
		{
			continue;
		}
		CreatedAssets.Add(Converted);
		TestTrue(TEXT("Disabled emitter does not fail Preserve"), Report.bSuccess);
		TestTrue(TEXT("Disabled emitter does not change material packages"), Report.ModifiedMaterialPackages.IsEmpty());
		TestEqual(TEXT("One disabled emitter remains"), Converted->GetEmitterHandles().Num(), 1);
		if (Converted->GetEmitterHandles().Num() == 1)
		{
			const FNiagaraEmitterHandle& Handle = Converted->GetEmitterHandles()[0];
			TestFalse(TEXT("Converted emitter remains disabled"), Handle.GetIsEnabled());
			TestEqual(TEXT("Disabled emitter follows requested conversion path"), Handle.GetStatelessEmitter() != nullptr, bLightweight);
		}
	}
	TestFalse(TEXT("Disabled source material usage unchanged"), Material->GetUsageByFlag(MATUSAGE_NiagaraSprites));
	TestFalse(TEXT("Disabled source material package clean"), Material->GetOutermost()->IsDirty());
	CreatedAssets.Add(Source);
	CreatedAssets.Add(Material);
	ObjectTools::DeleteObjectsUnchecked(CreatedAssets);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialConflictingMeshSlotsTest, "CascadeConvV2.MaterialPolicy.ConflictingMeshSlots",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialConflictingMeshSlotsTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("Engine cube fixture available"), Cube))
	{
		return false;
	}
	UStaticMesh* FirstMesh = DuplicateObject<UStaticMesh>(Cube, CreatePackage(*(Folder / TEXT("FirstMesh"))), TEXT("FirstMesh"));
	UStaticMesh* SecondMesh = DuplicateObject<UStaticMesh>(Cube, CreatePackage(*(Folder / TEXT("SecondMesh"))), TEXT("SecondMesh"));
	if (!TestNotNull(TEXT("First mesh render data available"), FirstMesh->GetRenderData()) ||
		!TestNotNull(TEXT("Second mesh render data available"), SecondMesh->GetRenderData()))
	{
		CascadeConvMaterialTests::CleanupAssets(Folder);
		return false;
	}
	UMaterial* Missing = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Missing"))), TEXT("Missing"), RF_Public | RF_Standalone);
	Missing->bAutomaticallySetUsageInEditor = false;
	UMaterial* Compatible = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Compatible"))), TEXT("Compatible"), RF_Public | RF_Standalone);
	Compatible->SetUsageByFlag(MATUSAGE_NiagaraMeshParticles, true);
	FirstMesh->GetStaticMaterials()[0].MaterialInterface = Missing;
	SecondMesh->GetStaticMaterials()[0].MaterialInterface = Compatible;
	UNiagaraMeshRendererProperties* Renderer = NewObject<UNiagaraMeshRendererProperties>();
	FNiagaraMeshRendererMeshProperties FirstEntry;
	FirstEntry.Mesh = FirstMesh;
	Renderer->Meshes.Add(FirstEntry);
	FNiagaraMeshRendererMeshProperties SecondEntry;
	SecondEntry.Mesh = SecondMesh;
	Renderer->Meshes.Add(SecondEntry);
	int32 Errors = 0;
	TArray<CascadeConvMaterials::FRendererInput> Inputs = {
		{ Renderer, [&Errors](const FString&, ENiagaraMessageSeverity Severity) { Errors += Severity == ENiagaraMessageSeverity::Error ? 1 : 0; } }
	};
	const CascadeConvMaterials::FResult Result = CascadeConvMaterials::Resolve(Inputs, ECascadeConvMaterialUsagePolicy::CreateCopies, Folder);
	TestFalse(TEXT("Conflicting shared slot reports failure"), Result.bSuccess);
	TestEqual(TEXT("One conflict diagnostic"), Errors, 1);
	TestFalse(TEXT("Conflicting renderer has no material overrides"), Renderer->bOverrideMaterials);
	TestTrue(TEXT("Conflicting renderer has no new overrides"), Renderer->OverrideMaterials.IsEmpty());
	TestTrue(TEXT("Conflicting slot leaves both mesh materials unchanged"), FirstMesh->GetMaterial(0) == Missing && SecondMesh->GetMaterial(0) == Compatible);
	TestFalse(TEXT("Missing material usage unchanged"), Missing->GetUsageByFlag(MATUSAGE_NiagaraMeshParticles));
	TestTrue(TEXT("Conflict creates no material packages"), Result.ModifiedMaterialPackages.IsEmpty());
	Renderer->bOverrideMaterials = true;
	Renderer->OverrideMaterials.SetNum(1);
	Renderer->OverrideMaterials[0].UserParamBinding.Parameter = FNiagaraVariable(FNiagaraTypeDefinition::GetUMaterialDef(), TEXT("User.Material"));
	Errors = 0;
	const CascadeConvMaterials::FResult Bound = CascadeConvMaterials::Resolve(Inputs, ECascadeConvMaterialUsagePolicy::CreateCopies, Folder);
	TestFalse(TEXT("Runtime material binding is unresolved"), Bound.bSuccess);
	TestEqual(TEXT("Shared bound slot reports once across meshes"), Errors, 1);
	TestTrue(TEXT("Runtime binding creates no material packages"), Bound.ModifiedMaterialPackages.IsEmpty());
	Renderer->Meshes.Reset();
	CascadeConvMaterialTests::CleanupAssets(Folder);
	return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialDuplicateEmitterNamesTest, "CascadeConvV2.MaterialPolicy.DuplicateEmitterNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialDuplicateEmitterNamesTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UMaterial* Missing = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Missing"))), TEXT("Missing"), RF_Public | RF_Standalone);
	Missing->bAutomaticallySetUsageInEditor = false;
	UMaterial* Compatible = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Compatible"))), TEXT("Compatible"), RF_Public | RF_Standalone);
	Compatible->SetUsageByFlag(MATUSAGE_NiagaraSprites, true);
	UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("Source"))), TEXT("Source"), RF_Public | RF_Standalone);
	for (int32 Index = 0; Index < 2; ++Index)
	{
		UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
		Emitter->SetEmitterName(TEXT("Particle Emitter"));
		Emitter->CreateLODLevel(0);
		Emitter->GetLODLevel(0)->RequiredModule->Material = Index == 0 ? Missing : Compatible;
		Emitter->GetLODLevel(0)->RequiredModule->bUseLocalSpace = Index == 0;
		Source->Emitters.Add(Emitter);
	}
	AddExpectedErrorPlain(TEXT("preserve policy"), EAutomationExpectedErrorFlags::Contains, 1);
	FCascadeConvOptions Options;
	Options.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::Preserve;
	FCascadeConvConversionReport Report;
	UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_DuplicateNames"), &Report, Options);
	TestNotNull(TEXT("System created"), Converted);
	TestFalse(TEXT("Missing usage fails conversion"), Report.bSuccess);
	TestEqual(TEXT("One report row per Cascade emitter"), Report.Emitters.Num(), 2);
	if (Converted != nullptr)
	{
		TestEqual(TEXT("Two converted emitter handles"), Converted->GetEmitterHandles().Num(), 2);
	}
	if (Converted != nullptr && Converted->GetEmitterHandles().Num() == 2 && Report.Emitters.Num() == 2)
	{
		TestNotEqual(TEXT("Niagara handle names are unique"), Converted->GetEmitterHandles()[0].GetName(), Converted->GetEmitterHandles()[1].GetName());
		TestTrue(TEXT("Material error attached to first emitter"), Report.Emitters[0].Messages.ContainsByPredicate([](const FCascadeConvMessage& Message) { return Message.Message.Contains(TEXT("preserve policy")); }));
		TestFalse(TEXT("Second emitter has no material error"), Report.Emitters[1].Messages.ContainsByPredicate([](const FCascadeConvMessage& Message) { return Message.Message.Contains(TEXT("preserve policy")); }));
		TestTrue(TEXT("First report retains local-space metadata"), Report.Emitters[0].bCascadeLocalSpace);
		TestFalse(TEXT("Second report retains local-space metadata"), Report.Emitters[1].bCascadeLocalSpace);
	}
	TArray<UObject*> Assets = { Source, Missing, Compatible };
	if (Converted != nullptr) { Assets.Insert(Converted, 0); }
	ObjectTools::DeleteObjectsUnchecked(Assets);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialMissingWarningTest, "CascadeConvV2.MaterialPolicy.MissingMaterialWarns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialMissingWarningTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UMaterial* Compatible = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Compatible"))), TEXT("Compatible"), RF_Public | RF_Standalone);
	Compatible->SetUsageByFlag(MATUSAGE_NiagaraSprites, true);
	UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("Source"))), TEXT("Source"), RF_Public | RF_Standalone);
	for (int32 Index = 0; Index < 2; ++Index)
	{
		UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
		Emitter->SetEmitterName(Index == 0 ? TEXT("WithMaterial") : TEXT("WithoutMaterial"));
		Emitter->CreateLODLevel(0);
		Emitter->GetLODLevel(0)->RequiredModule->Material = Index == 0 ? Compatible : nullptr;
		Emitter->GetLODLevel(0)->RequiredModule->bUseLocalSpace = true;
		// Lightweight eligibility needs a finite lifetime
		Emitter->GetLODLevel(0)->Modules.Add(MakeFiniteLifetime(Source));
		Source->Emitters.Add(Emitter);
	}
	TArray<UObject*> Assets = { Source, Compatible };
	AddExpectedMessagePlain(TEXT("Renderer has no material"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	for (bool bLightweight : { false, true })
	{
		FCascadeConvOptions Options;
		Options.bConvertToLightweightEmitters = bLightweight;
		Options.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::Preserve;
		FCascadeConvConversionReport Report;
		UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, bLightweight ? TEXT("_MissingLightweight") : TEXT("_MissingStateful"), &Report, Options);
		if (Converted != nullptr)
		{
			Assets.Add(Converted);
		}
		if (!TestEqual(TEXT("One report row per Cascade emitter"), Report.Emitters.Num(), 2))
		{
			continue;
		}
		TestTrue(TEXT("Missing material keeps the conversion successful"), Report.bSuccess);
		TestFalse(TEXT("Emitter with a material has no warning"), HasMissingMaterialWarning(Report.Emitters[0]));
		TestTrue(TEXT("Emitter without a material warns"), HasMissingMaterialWarning(Report.Emitters[1]));
	}
	ObjectTools::DeleteObjectsUnchecked(Assets);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialLightweightFailureWithoutReportTest, "CascadeConvV2.MaterialPolicy.LightweightFailureWithoutReport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialLightweightFailureWithoutReportTest::RunTest(const FString& Parameters)
{
	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UMaterial* Material = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Missing"))), TEXT("Missing"), RF_Public | RF_Standalone);
	Material->bAutomaticallySetUsageInEditor = false;
	UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("Source"))), TEXT("Source"), RF_Public | RF_Standalone);
	UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
	Emitter->SetEmitterName(TEXT("LightweightEmitter"));
	Emitter->CreateLODLevel(0);
	Emitter->GetLODLevel(0)->RequiredModule->Material = Material;
	Emitter->GetLODLevel(0)->RequiredModule->bUseLocalSpace = true;
	// Lightweight eligibility needs a finite lifetime
	Emitter->GetLODLevel(0)->Modules.Add(MakeFiniteLifetime(Source));
	Source->Emitters.Add(Emitter);

	FCascadeConvOptions Options;
	Options.bConvertToLightweightEmitters = true;
	Options.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::Preserve;
	AddExpectedErrorPlain(TEXT("preserve policy"), EAutomationExpectedErrorFlags::Contains, 1);
	UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_NoReport"), nullptr, Options);
	if (TestNotNull(TEXT("Lightweight system created"), Converted) && Converted)
	{
		TestEqual(TEXT("Emitter converted as Lightweight"), Converted->GetEmitterHandles().Num(), 1);
		if (Converted->GetEmitterHandles().Num() == 1)
		{
			TestNotNull(TEXT("Stateless emitter present"), Converted->GetEmitterHandles()[0].GetStatelessEmitter());
		}
		bool bFoundMaterialError = false;
		for (const TPair<FGuid, TObjectPtr<UNiagaraMessageDataBase>>& Entry : Converted->GetMessageStore().GetMessages())
		{
			if (const UNiagaraMessageDataText* Data = Cast<UNiagaraMessageDataText>(Entry.Value))
			{
				const FString Text = Data->GenerateNiagaraMessage()->GenerateMessageText().ToString();
				bFoundMaterialError |= Text.Contains(TEXT("LightweightEmitter")) && Text.Contains(TEXT("preserve policy"));
			}
		}
		TestTrue(TEXT("Material error persists on Niagara system without a report"), bFoundMaterialError);
	}
	TArray<UObject*> Assets = { Source, Material };
	if (Converted != nullptr) { Assets.Insert(Converted, 0); }
	ObjectTools::DeleteObjectsUnchecked(Assets);
	return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvMaterialUndoTest, "CascadeConvV2.MaterialPolicy.UpdateExistingUndoRedo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvMaterialUndoTest::RunTest(const FString& Parameters)
{
	if (!TestFalse(TEXT("No editor transaction active"), GEditor->Trans->IsActive()))
	{
		return false;
	}
	TStrongObjectPtr<UTransactor> OriginalBuffer(GEditor->Trans);
	TStrongObjectPtr<UTransBuffer> TestBuffer(NewObject<UTransBuffer>());
	TestBuffer->Initialize(64 * 1024 * 1024);
	GEditor->Trans = TestBuffer.Get();
	ON_SCOPE_EXIT { GEditor->Trans = OriginalBuffer.Get(); };
	for (bool bUseInstance : { false, true })
	{
		const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UMaterial* Base = NewObject<UMaterial>(CreatePackage(*(Folder / TEXT("Base"))), TEXT("Base"), RF_Public | RF_Standalone | RF_Transactional);
		Base->bAutomaticallySetUsageInEditor = false;
		UMaterialInterface* Material = Base;
		if (bUseInstance)
		{
			UMaterialInstanceConstant* Instance = NewObject<UMaterialInstanceConstant>(CreatePackage(*(Folder / TEXT("Instance"))), TEXT("Instance"), RF_Public | RF_Standalone | RF_Transactional);
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(Base);
			Material = Instance;
		}
		UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("Source"))), TEXT("Source"), RF_Public | RF_Standalone);
		UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
		Emitter->SetEmitterName(TEXT("SpriteEmitter"));
		Emitter->CreateLODLevel(0);
		Emitter->GetLODLevel(0)->RequiredModule->Material = Material;
		Source->Emitters.Add(Emitter);
		const int32 TransactionsBefore = GEditor->Trans->GetQueueLength();
		FCascadeConvOptions Options;
		Options.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::UpdateExisting;
		FCascadeConvConversionReport Report;
		TestNotNull(TEXT("Conversion produces a system"), FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_UndoTest"), &Report, Options));
		TestTrue(TEXT("Material update succeeds"), Report.bSuccess);
		TestTrue(TEXT("Shared material usage set"), Material->GetUsageByFlag(MATUSAGE_NiagaraSprites));
		if (TestTrue(TEXT("Material transaction recorded"), GEditor->Trans->GetQueueLength() > TransactionsBefore))
		{
			TestTrue(TEXT("Material update can be undone"), GEditor->UndoTransaction());
			TestFalse(TEXT("Undo restores missing usage"), Material->GetUsageByFlag(MATUSAGE_NiagaraSprites));
			TestTrue(TEXT("Material update can be redone"), GEditor->RedoTransaction());
			TestTrue(TEXT("Redo restores Niagara usage"), Material->GetUsageByFlag(MATUSAGE_NiagaraSprites));
		}
		TestBuffer->Reset(NSLOCTEXT("CascadeConvMaterialTests", "ResetUndoFixture", "Finished material undo fixture"));
		CascadeConvMaterialTests::CleanupAssets(Folder);
	}
	return true;
}

#endif
