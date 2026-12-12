// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The editor-only data of materials, instances and functions with MaterialBuild loaded: its partials create the objects with the
// class of the owner's class and the name saved packages use, and RenderAssets reaches them through the owners' accessors.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "Materials/MaterialFunctionInterfaceEditorOnlyData.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterfaceEditorOnlyData.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"

namespace UE::MaterialBuild::Tests
{

// The editor-only data object sits under its owner, named after it.
static void CheckEditorOnlyDataObject(const UObject* EditorOnlyData, const UObject& Owner, const UClass* ExpectedClass)
{
	REQUIRE(EditorOnlyData);
	CHECK(EditorOnlyData->GetClass() == ExpectedClass);
	CHECK(EditorOnlyData->GetOuter() == &Owner);
	CHECK(EditorOnlyData->GetName() == Owner.GetName() + TEXT("EditorOnlyData"));
}

// Index of a class in a DeclareConstructClasses list, INDEX_NONE if missing.
static int32 IndexOfClass(const TArray<FTopLevelAssetPath>& ConstructClasses, const UClass* Class)
{
	return ConstructClasses.IndexOfByKey(FTopLevelAssetPath(Class));
}

TEST_CASE("MaterialBuild::MaterialEditorOnlyData::Partials create and expose the editor-only data", "[MaterialBuild][MaterialEditorOnlyData]")
{
	// Saved and cooked packages name the classes by these paths, so they stay in RenderAssets' script package.
	CHECK(FTopLevelAssetPath(UMaterialInterfaceEditorOnlyData::StaticClass()).ToString() == TEXT("/Script/RenderAssets.MaterialInterfaceEditorOnlyData"));
	CHECK(FTopLevelAssetPath(UMaterialInstanceEditorOnlyData::StaticClass()).ToString() == TEXT("/Script/RenderAssets.MaterialInstanceEditorOnlyData"));
	CHECK(FTopLevelAssetPath(UMaterialFunctionInterfaceEditorOnlyData::StaticClass()).ToString() == TEXT("/Script/RenderAssets.MaterialFunctionInterfaceEditorOnlyData"));

	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Material);
	REQUIRE(Instance);
	REQUIRE(Function);

	// Each owner class gets its own editor-only data class, through the functions partial overridden for that class.
	CheckEditorOnlyDataObject(Material->GetEditorOnlyData(), *Material, UMaterialEditorOnlyData::StaticClass());
	CheckEditorOnlyDataObject(Instance->GetEditorOnlyData(), *Instance, UMaterialInstanceEditorOnlyData::StaticClass());
	CheckEditorOnlyDataObject(Function->GetEditorOnlyData(), *Function, UMaterialFunctionEditorOnlyData::StaticClass());

	// The owners' accessors, typed or not, return what the state partials hold.
	const UMaterialInterface* MaterialInterface = Material.Get();
	const UMaterialInterface* InstanceInterface = Instance.Get();
	const UMaterialFunctionInterface* FunctionInterface = Function.Get();
	CHECK(MaterialInterface->GetEditorOnlyData() == Material->GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData);
	CHECK(MaterialInterface->GetEditorOnlyData() == Material->GetEditorOnlyData());
	CHECK(InstanceInterface->GetEditorOnlyData() == Instance->GetEditorOnlyData());
	CHECK(FunctionInterface->GetEditorOnlyData() == Function->GetPartial<FMaterialFunctionInterfaceEditorOnly>().EditorOnlyData);
	CHECK(FunctionInterface->GetEditorOnlyData() == Function->GetEditorOnlyData());

	// The instance partial reads the static parameters of the instance's editor-only data.
	const FStaticParameterSetEditorOnlyData& StaticParameters = Instance->GetPartial<FMaterialInstanceEditorOnlyFunctions>().GetEditorOnlyStaticParameters();
	CHECK(&StaticParameters == &Instance->GetEditorOnlyData()->StaticParameters);

	// Construct classes list the editor-only data class of each class in the chain, base classes first.
	{
		TArray<FTopLevelAssetPath> ConstructClasses;
		UMaterial::StaticClass()->CallDeclareConstructClasses(ConstructClasses);
		const int32 InterfaceIndex = IndexOfClass(ConstructClasses, UMaterialInterfaceEditorOnlyData::StaticClass());
		const int32 MaterialIndex = IndexOfClass(ConstructClasses, UMaterialEditorOnlyData::StaticClass());
		CHECK(InterfaceIndex != INDEX_NONE);
		CHECK(MaterialIndex > InterfaceIndex);
	}
	{
		TArray<FTopLevelAssetPath> ConstructClasses;
		UMaterialInstanceConstant::StaticClass()->CallDeclareConstructClasses(ConstructClasses);
		const int32 InterfaceIndex = IndexOfClass(ConstructClasses, UMaterialInterfaceEditorOnlyData::StaticClass());
		const int32 InstanceIndex = IndexOfClass(ConstructClasses, UMaterialInstanceEditorOnlyData::StaticClass());
		CHECK(InterfaceIndex != INDEX_NONE);
		CHECK(InstanceIndex > InterfaceIndex);
		CHECK(IndexOfClass(ConstructClasses, UMaterialEditorOnlyData::StaticClass()) == INDEX_NONE);
	}
	{
		TArray<FTopLevelAssetPath> ConstructClasses;
		UMaterialFunction::StaticClass()->CallDeclareConstructClasses(ConstructClasses);
		const int32 InterfaceIndex = IndexOfClass(ConstructClasses, UMaterialFunctionInterfaceEditorOnlyData::StaticClass());
		const int32 FunctionIndex = IndexOfClass(ConstructClasses, UMaterialFunctionEditorOnlyData::StaticClass());
		CHECK(InterfaceIndex != INDEX_NONE);
		CHECK(FunctionIndex > InterfaceIndex);
	}

	// Renaming an owner renames its editor-only data along with it, which RenderAssets does through the host.
	const UMaterialInstanceEditorOnlyData* InstanceEditorOnlyData = Instance->GetEditorOnlyData();
	REQUIRE(Instance->Rename(TEXT("MaterialEditorOnlyDataTestInstance"), nullptr, REN_NonTransactional | REN_DontCreateRedirectors));
	CHECK(Instance->GetEditorOnlyData() == InstanceEditorOnlyData);
	CheckEditorOnlyDataObject(Instance->GetEditorOnlyData(), *Instance, UMaterialInstanceEditorOnlyData::StaticClass());

	REQUIRE(Function->Rename(TEXT("MaterialEditorOnlyDataTestFunction"), nullptr, REN_NonTransactional | REN_DontCreateRedirectors));
	CheckEditorOnlyDataObject(Function->GetEditorOnlyData(), *Function, UMaterialFunctionEditorOnlyData::StaticClass());
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
