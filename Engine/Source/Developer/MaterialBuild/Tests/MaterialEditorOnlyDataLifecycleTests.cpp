// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The editor-only data objects of materials, instances and functions after they are created: the IMaterialEditorOnlyDataHost
// accessors MaterialBuild registers for RenderAssets, the serialize of a material's object and of a function's object, the
// function's load fix for an object under a wrong name, the cleanup before a function's object is saved, and a material's
// object defaults.
//
// Not run here:
// - The cached expression data a cook writes: the archive needs a cook target platform.
// - The cached expression data a duplicate writes: only on a platform that requires cooked data.
// - Modify of an owner reaching its editor-only data: it records only inside a transaction, which needs the editor's undo buffer.
// - The typed getters given an object of another class: the cast check is fatal.
// - Function instances and dynamic instances as owners: their classes are Engine's.
// - A Substrate conversion that stays without a front material: hidden asset conversion is always on in this build.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialCachedData.h"
#include "Materials/IMaterialEditorOnlyDataHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitions.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "Materials/MaterialFunctionInterfaceEditorOnlyData.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterfaceEditorOnlyData.h"
#include "RenderUtils.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectWriter.h"
#include "TestHarness.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MaterialBuild::Tests::MaterialEditorOnlyDataLifecycle
{

TEST_CASE("MaterialBuild::MaterialEditorOnlyData::The host, serialize and load fixes keep owners on their editor-only data", "[MaterialBuild][MaterialEditorOnlyData]")
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialEditorOnlyData* MaterialData = Material->GetEditorOnlyData();
	UMaterialInstanceEditorOnlyData* InstanceData = Instance->GetEditorOnlyData();
	UMaterialFunctionEditorOnlyData* FunctionData = Function->GetEditorOnlyData();
	REQUIRE(MaterialData);
	REQUIRE(InstanceData);
	REQUIRE(FunctionData);
	UE::Materials::IMaterialEditorOnlyDataHost& Host = UE::Materials::GetMaterialEditorOnlyDataHost();

	SECTION("The host gives RenderAssets each owner's object, typed or not, and the members it reads and writes")
	{
		CHECK(UE::Materials::GetEditorOnlyDataName(TEXT("M_Owner")) == TEXT("M_OwnerEditorOnlyData"));

		CHECK(Host.GetEditorOnlyDataClass(*Material) == UMaterialEditorOnlyData::StaticClass());
		CHECK(Host.GetEditorOnlyDataClass(*Instance) == UMaterialInstanceEditorOnlyData::StaticClass());
		CHECK(Host.GetEditorOnlyDataClass(*Function) == UMaterialFunctionEditorOnlyData::StaticClass());
		CHECK(Host.GetEditorOnlyDataClass(*GetDefault<UMaterialInterface>()) == UMaterialInterfaceEditorOnlyData::StaticClass());
		CHECK(Host.GetEditorOnlyDataClass(*GetDefault<UMaterialFunctionInterface>()) == UMaterialFunctionInterfaceEditorOnlyData::StaticClass());

		CHECK(Host.GetEditorOnlyDataObject(*Material) == MaterialData);
		CHECK(Host.GetEditorOnlyDataObject(*Function) == FunctionData);
		CHECK(Host.GetMaterialInterfaceEditorOnlyData(*Instance) == InstanceData);
		CHECK(Host.GetMaterialInstanceEditorOnlyData(*Instance) == InstanceData);
		CHECK(Host.GetMaterialEditorOnlyData(*Material) == MaterialData);
		CHECK(Host.GetMaterialFunctionInterfaceEditorOnlyData(*Function) == FunctionData);
		CHECK(Host.GetMaterialFunctionEditorOnlyData(*Function) == FunctionData);
		CHECK(Host.GetMaterialInstanceStaticParameters(*Instance) == &InstanceData->StaticParameters);

		UMaterialExpressionConstant* Constant = NewObject<UMaterialExpressionConstant>(Function.Get());
		FunctionData->ExpressionCollection.AddExpression(Constant);
		const TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions = Host.GetMaterialFunctionExpressions(*FunctionData);
		REQUIRE(Expressions.Num() == 1);
		CHECK(Expressions[0] == Constant);

		const TSharedPtr<FMaterialCachedExpressionEditorOnlyData> CachedData = MakeShared<FMaterialCachedExpressionEditorOnlyData>();
		Host.SetCachedExpressionData(*Material, CachedData);
		CHECK(MaterialData->CachedExpressionData == CachedData);

		// A function can be pointed at another object, or at none.
		UMaterialFunctionEditorOnlyData* Other = NewObject<UMaterialFunctionEditorOnlyData>(Function.Get(), TEXT("Other"));
		Host.SetEditorOnlyDataObject(*Function, Other);
		CHECK(Function->GetEditorOnlyData() == Other);
		Host.SetEditorOnlyDataObject(*Function, nullptr);
		CHECK(Function->GetEditorOnlyData() == nullptr);
		CHECK(Host.GetMaterialFunctionEditorOnlyData(*Function) == nullptr);
		Host.SetEditorOnlyDataObject(*Function, FunctionData);

		// The instance partial reads its object's static parameters; without the object, or with one of another class, it reads
		// one shared empty set, and the host has none.
		const FMaterialInstanceEditorOnlyFunctions& InstanceFunctions = Instance->GetPartial<FMaterialInstanceEditorOnlyFunctions>();
		InstanceData->StaticParameters.StaticComponentMaskParameters.AddDefaulted();
		CHECK(&InstanceFunctions.GetEditorOnlyStaticParameters() == &InstanceData->StaticParameters);
		TObjectPtr<UMaterialInterfaceEditorOnlyData>& InstancePointer = Instance->GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData;
		InstancePointer = nullptr;
		CHECK(Host.GetMaterialInstanceStaticParameters(*Instance) == nullptr);
		CHECK(Host.GetMaterialInstanceEditorOnlyData(*Instance) == nullptr);
		const FStaticParameterSetEditorOnlyData& Empty = InstanceFunctions.GetEditorOnlyStaticParameters();
		CHECK(&Empty != &InstanceData->StaticParameters);
		CHECK(Empty.StaticComponentMaskParameters.IsEmpty());
		// Cached expression data for an owner without the object goes nowhere.
		Host.SetCachedExpressionData(*Instance, CachedData);
		InstancePointer = NewObject<UMaterialInterfaceEditorOnlyData>(Instance.Get(), TEXT("OtherClass"));
		CHECK(&InstanceFunctions.GetEditorOnlyStaticParameters() == &Empty);
		InstancePointer = InstanceData;
	}

	SECTION("A material's object saved outside a cook carries no cached expression data")
	{
		Material->UpdateCachedExpressionData();
		REQUIRE(MaterialData->CachedExpressionData);

		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		MaterialData->Serialize(Writer);

		// The object ends with the flag that cached data follows, cleared.
		REQUIRE(Bytes.Num() >= int32(sizeof(uint32)));
		uint32 SavedFlag = 1;
		FMemory::Memcpy(&SavedFlag, Bytes.GetData() + Bytes.Num() - sizeof(uint32), sizeof(uint32));
		CHECK(SavedFlag == 0);

		UMaterialEditorOnlyData* Loaded = NewObject<UMaterialEditorOnlyData>(GetTransientPackage(), TEXT("LoadedEditorOnlyData"));
		FMemoryReader Reader(Bytes);
		Loaded->Serialize(Reader);
		CHECK(Reader.Tell() == Bytes.Num());
		CHECK(!Loaded->bLoadedCachedExpressionData);
	}

	SECTION("A material's object read with cached expression data fills its owner's data, under a wrong name taking its place")
	{
		Material->UpdateCachedExpressionData();
		const TSharedPtr<FMaterialCachedExpressionEditorOnlyData> OwnerCachedData = Material->GetCachedExpressionData().EditorOnlyData;
		REQUIRE(OwnerCachedData);

		// The layout Serialize reads: the object's properties, then the flag that cached data follows, then the tagged data.
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		UMaterialInterfaceEditorOnlyData* Source = NewObject<UMaterialInterfaceEditorOnlyData>(GetTransientPackage(), TEXT("SourceEditorOnlyData"));
		Source->UObject::Serialize(Writer);
		bool bSavedCachedData = true;
		Writer << bSavedCachedData;
		FMaterialCachedExpressionEditorOnlyData SavedData;
		SavedData.ShaderTags = { TEXT("SavedTag") };
		UScriptStruct* Struct = FMaterialCachedExpressionEditorOnlyData::StaticStruct();
		Struct->SerializeTaggedProperties(Writer, (uint8*)&SavedData, Struct, nullptr);

		// The owner's own object reads into the data it already shares with the owner.
		{
			FMemoryReader OwnReader(Bytes);
			MaterialData->Serialize(OwnReader);
			CHECK(OwnReader.Tell() == Bytes.Num());
		}
		CHECK(Material->GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData == MaterialData);
		CHECK(MaterialData->CachedExpressionData == OwnerCachedData);
		CHECK(OwnerCachedData->ShaderTags == TArray<FName>{ TEXT("SavedTag") });
		CHECK(MaterialData->bLoadedCachedExpressionData);
		OwnerCachedData->ShaderTags.Reset();

		UMaterialInterfaceEditorOnlyData* WrongName = NewObject<UMaterialInterfaceEditorOnlyData>(Material.Get(), TEXT("WrongName"));
		FMemoryReader Reader(Bytes);
		WrongName->Serialize(Reader);
		CHECK(Reader.Tell() == Bytes.Num());
		CHECK(Material->GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData == WrongName);
		CHECK(WrongName->CachedExpressionData == OwnerCachedData);
		CHECK(OwnerCachedData->ShaderTags == TArray<FName>{ TEXT("SavedTag") });
		CHECK(WrongName->bLoadedCachedExpressionData);
		Material->GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData = MaterialData;
	}

	SECTION("A function's object under a wrong name takes its owner's place when serialized; the default object doesn't")
	{
		TArray<uint8> OwnBytes;
		FObjectWriter(FunctionData, OwnBytes);
		CHECK(Function->GetEditorOnlyData() == FunctionData);

		UMaterialFunctionEditorOnlyData* WrongName = NewObject<UMaterialFunctionEditorOnlyData>(Function.Get(), TEXT("WrongName"));
		TArray<uint8> Bytes;
		FObjectWriter(WrongName, Bytes);
		CHECK(Function->GetEditorOnlyData() == WrongName);

		// The class default object has no function as its outer.
		TArray<uint8> DefaultBytes;
		FObjectWriter(GetMutableDefault<UMaterialFunctionEditorOnlyData>(), DefaultBytes);
		CHECK(Function->GetEditorOnlyData() == WrongName);
		Host.SetEditorOnlyDataObject(*Function, FunctionData);
	}

	SECTION("A function loaded with its object under a wrong name copies it to the object with the right name")
	{
		UMaterialFunctionEditorOnlyData* WrongName = NewObject<UMaterialFunctionEditorOnlyData>(Function.Get(), TEXT("WrongName"));
		UMaterialExpressionConstant* Constant = NewObject<UMaterialExpressionConstant>(Function.Get());
		WrongName->ExpressionCollection.AddExpression(Constant);
		Host.SetEditorOnlyDataObject(*Function, WrongName);
		REQUIRE(FunctionData->ExpressionCollection.Expressions.IsEmpty());

		// Reading the copy into the right object points the function at it too, so the copied expressions are what tell.
		Function->PostLoad();
		CHECK(Function->GetEditorOnlyData() == FunctionData);
		CHECK(FunctionData->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ Constant });

		// An object with the right name is left as it is, and a function without one doesn't fail.
		WrongName->ExpressionCollection.Expressions.Reset();
		Function->PostLoad();
		CHECK(FunctionData->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ Constant });
		Host.SetEditorOnlyDataObject(*Function, nullptr);
		Function->PostLoad();
		CHECK(Function->GetEditorOnlyData() == nullptr);
		Host.SetEditorOnlyDataObject(*Function, FunctionData);

		// A cooked function keeps the object it has.
		UPackage* CookedPackage = CreatePackage(TEXT("/Temp/MaterialEditorOnlyDataLifecycleCooked"));
		CookedPackage->SetPackageFlags(PKG_Cooked);
		UMaterialFunction* Cooked = NewObject<UMaterialFunction>(CookedPackage, TEXT("MF_Cooked"), RF_Transient);
		TStrongObjectPtr<UMaterialFunction> KeepCooked(Cooked);
		UMaterialFunctionEditorOnlyData* CookedWrongName = NewObject<UMaterialFunctionEditorOnlyData>(Cooked, TEXT("WrongName"));
		Host.SetEditorOnlyDataObject(*Cooked, CookedWrongName);
		Cooked->PostLoad();
		CHECK(Cooked->GetEditorOnlyData() == CookedWrongName);

		// Without an object of the right name, the function keeps the one it has.
		UMaterialFunction* Lone = NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient);
		TStrongObjectPtr<UMaterialFunction> KeepLone(Lone);
		UMaterialFunctionEditorOnlyData* LoneWrongName = NewObject<UMaterialFunctionEditorOnlyData>(Lone, TEXT("WrongName"));
		Lone->GetEditorOnlyData()->Rename(TEXT("Renamed"), nullptr, REN_NonTransactional | REN_DontCreateRedirectors);
		Host.SetEditorOnlyDataObject(*Lone, LoneWrongName);
		Lone->PostLoad();
		CHECK(Lone->GetEditorOnlyData() == LoneWrongName);
	}

	SECTION("A function's object drops null expressions before it is saved")
	{
		UMaterialExpressionConstant* Constant = NewObject<UMaterialExpressionConstant>(Function.Get());
		FunctionData->ExpressionCollection.Expressions = { nullptr, Constant, nullptr };
		FObjectSaveContextData SaveData;
		FunctionData->PreSave(FObjectPreSaveContext(SaveData));
		CHECK(FunctionData->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ Constant });
		CHECK(SaveData.bBaseClassCalled);

		// A clean list stays as it is.
		FObjectSaveContextData CleanSaveData;
		FunctionData->PreSave(FObjectPreSaveContext(CleanSaveData));
		CHECK(FunctionData->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ Constant });
		CHECK(CleanSaveData.bBaseClassCalled);
	}

	SECTION("A material's object starts with each scalar input's default and a Substrate conversion not yet run")
	{
		const TArray<TPair<EMaterialProperty, const FScalarMaterialInput*>> ScalarInputs = {
			{ MP_Metallic, &MaterialData->Metallic },
			{ MP_Specular, &MaterialData->Specular },
			{ MP_Roughness, &MaterialData->Roughness },
			{ MP_Anisotropy, &MaterialData->Anisotropy },
			{ MP_Opacity, &MaterialData->Opacity },
			{ MP_OpacityMask, &MaterialData->OpacityMask },
			{ MP_Displacement, &MaterialData->Displacement },
			{ MP_CustomData0, &MaterialData->ClearCoat },
			{ MP_CustomData1, &MaterialData->ClearCoatRoughness },
			{ MP_AmbientOcclusion, &MaterialData->AmbientOcclusion },
			{ MP_Refraction, &MaterialData->Refraction },
			{ MP_SurfaceThickness, &MaterialData->SurfaceThickness },
		};
		for (const TPair<EMaterialProperty, const FScalarMaterialInput*>& Input : ScalarInputs)
		{
			INFO("Property " << int32(Input.Key));
			CHECK(Input.Value->Constant == FMaterialAttributeDefinitions::GetDefaultValue(Input.Key).X);
		}
		CHECK(MaterialData->SubstrateConversionVersion == -1);
		CHECK(MaterialData->SubstrateVersion == -1);
		CHECK(!MaterialData->IsSubstrateAutoConverted());

		// A conversion that changed the material counts as auto-converted until the conversion is reset.
		MaterialData->SubstrateConversionVersion = 2;
		CHECK(MaterialData->IsSubstrateAutoConverted());
		// With the front material connected the reset always applies; without it, only when hidden asset conversion is off.
		MaterialData->ResetSubstrateConversionVersion();
		CHECK(MaterialData->SubstrateConversionVersion == (Substrate::IsHiddenMaterialAssetConversionEnabled() ? 2 : 0));
		MaterialData->FrontMaterial.Connect(0, NewObject<UMaterialExpressionConstant>(Material.Get()));
		MaterialData->ResetSubstrateConversionVersion();
		CHECK(MaterialData->SubstrateConversionVersion == 0);
		CHECK(!MaterialData->IsSubstrateAutoConverted());

		// Every material input has its member, the customized UVs by index; other properties have none.
		TArray<TPair<EMaterialProperty, FExpressionInput*>> Inputs = {
			{ MP_EmissiveColor, &MaterialData->EmissiveColor },
			{ MP_Opacity, &MaterialData->Opacity },
			{ MP_OpacityMask, &MaterialData->OpacityMask },
			{ MP_BaseColor, &MaterialData->BaseColor },
			{ MP_Metallic, &MaterialData->Metallic },
			{ MP_Specular, &MaterialData->Specular },
			{ MP_Roughness, &MaterialData->Roughness },
			{ MP_Anisotropy, &MaterialData->Anisotropy },
			{ MP_Normal, &MaterialData->Normal },
			{ MP_Tangent, &MaterialData->Tangent },
			{ MP_WorldPositionOffset, &MaterialData->WorldPositionOffset },
			{ MP_Displacement, &MaterialData->Displacement },
			{ MP_SubsurfaceColor, &MaterialData->SubsurfaceColor },
			{ MP_CustomData0, &MaterialData->ClearCoat },
			{ MP_CustomData1, &MaterialData->ClearCoatRoughness },
			{ MP_AmbientOcclusion, &MaterialData->AmbientOcclusion },
			{ MP_Refraction, &MaterialData->Refraction },
			{ MP_MaterialAttributes, &MaterialData->MaterialAttributes },
			{ MP_PixelDepthOffset, &MaterialData->PixelDepthOffset },
			{ MP_ShadingModel, &MaterialData->ShadingModelFromMaterialExpression },
			{ MP_SurfaceThickness, &MaterialData->SurfaceThickness },
			{ MP_FrontMaterial, &MaterialData->FrontMaterial },
			{ MP_MAX, nullptr },
		};
		for (int32 UVIndex = 0; UVIndex < 8; ++UVIndex)
		{
			Inputs.Add({ EMaterialProperty(MP_CustomizedUVs0 + UVIndex), &MaterialData->CustomizedUVs[UVIndex] });
		}
		for (const TPair<EMaterialProperty, FExpressionInput*>& Input : Inputs)
		{
			INFO("Property " << int32(Input.Key));
			CHECK(MaterialData->GetExpressionInputForProperty(Input.Key) == Input.Value);
		}
	}
}

} // namespace UE::MaterialBuild::Tests::MaterialEditorOnlyDataLifecycle

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
