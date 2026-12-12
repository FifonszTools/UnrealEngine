// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Materials, instances and functions in a process without MaterialBuild, where the editor-only data classes and the partials
// that create them live: nothing creates editor-only data, and every editor-only path has to cope with none.

#if WITH_LOW_LEVEL_TESTS

#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "StaticParameterSet.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITORONLY_DATA

namespace UE::RenderAssets::Tests
{

TEST_CASE("RenderAssets::MaterialEditorOnlyData::Materials without MaterialBuild have no editor-only data", "[RenderAssets][MaterialEditorOnlyData]")
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Material);
	REQUIRE(Instance);
	REQUIRE(Function);

	const UMaterialInterface* MaterialInterface = Material.Get();
	const UMaterialInterface* InstanceInterface = Instance.Get();
	const UMaterialFunctionInterface* FunctionInterface = Function.Get();

	// Nothing was created in PostInitProperties, and every typed accessor answers null.
	CHECK(MaterialInterface->GetEditorOnlyData() == nullptr);
	CHECK(Material->GetEditorOnlyData() == nullptr);
	CHECK(InstanceInterface->GetEditorOnlyData() == nullptr);
	CHECK(Instance->GetEditorOnlyData() == nullptr);
	CHECK(FunctionInterface->GetEditorOnlyData() == nullptr);
	CHECK(Function->GetEditorOnlyData() == nullptr);

	// The object operations that also act on the editor-only data skip it.
	Material->Modify();
	Instance->Modify();
	Function->Modify();
	CHECK(Material->Rename(TEXT("RenamedMaterial"), nullptr, REN_NonTransactional | REN_DontCreateRedirectors));
	CHECK(Instance->Rename(TEXT("RenamedInstance"), nullptr, REN_NonTransactional | REN_DontCreateRedirectors));
	CHECK(Function->Rename(TEXT("RenamedFunction"), nullptr, REN_NonTransactional | REN_DontCreateRedirectors));
	Function->PostLoad();

	// An instance's editor-only static parameters live on its editor-only data, so it has none.
	CHECK_FALSE(Instance->HasStaticParameters());
	const FStaticParameterSet StaticParameters = Instance->GetStaticParameters();
	CHECK(StaticParameters.EditorOnly.StaticComponentMaskParameters.IsEmpty());
	CHECK(StaticParameters.EditorOnly.TerrainLayerWeightParameters.IsEmpty());

	FMaterialLayersFunctions Layers;
	CHECK_FALSE(Instance->GetMaterialLayers(Layers));

#if WITH_EDITOR
	Instance->SwapLayerParameterIndices(0, 1);
	Instance->RemoveLayerParameterIndex(0);
	Instance->RemapLayerParameterIndices({ 0 });
#endif // WITH_EDITOR
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_EDITORONLY_DATA

#endif // WITH_LOW_LEVEL_TESTS
