// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The parameter value types that moved down from Engine, tested without Engine: their script paths, the instance arrays that hold
// them, and the instance's override lookup, redundancy, equivalence, clearing and copying for them.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCollection.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameters.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "VT/RuntimeVirtualTexture.h"

namespace UE::RenderAssets::Tests::MaterialInstanceParameterTypes
{

static void CheckMovedType(UScriptStruct* Struct, const TCHAR* Name, const TCHAR* ArrayName)
{
	REQUIRE(Struct);
	const FString EnginePath = FString::Printf(TEXT("/Script/Engine.%s"), Name);
	CHECK(Struct->GetPathName() == EnginePath);
	CHECK(FindObject<UScriptStruct>(nullptr, *EnginePath) == Struct);
	CHECK(FindObject<UScriptStruct>(nullptr, *FString::Printf(TEXT("/Script/RenderAssets.%s"), Name)) == nullptr);

	// The instance array keeps its name on /Script/RenderAssets.MaterialInstance and holds the moved type
	const FArrayProperty* Array = CastField<FArrayProperty>(UMaterialInstance::StaticClass()->FindPropertyByName(ArrayName));
	REQUIRE(Array);
	CHECK(Array->GetOwnerStruct() == UMaterialInstance::StaticClass());
	const FStructProperty* Inner = CastField<FStructProperty>(Array->Inner);
	REQUIRE(Inner);
	CHECK(Inner->Struct == Struct);
}

// Saved instances, Blueprints and cooked data name these types by their Engine path
TEST_CASE("RenderAssets::MaterialInstanceParameterTypes::Types keep their Engine path", "[RenderAssets][MaterialInstance]")
{
	CheckMovedType(FTextureCollectionParameterValue::StaticStruct(), TEXT("TextureCollectionParameterValue"), TEXT("TextureCollectionParameterValues"));
	CheckMovedType(FParameterCollectionParameterValue::StaticStruct(), TEXT("ParameterCollectionParameterValue"), TEXT("ParameterCollectionParameterValues"));
	CheckMovedType(FRuntimeVirtualTextureParameterValue::StaticStruct(), TEXT("RuntimeVirtualTextureParameterValue"), TEXT("RuntimeVirtualTextureParameterValues"));
	CheckMovedType(FSparseVolumeTextureParameterValue::StaticStruct(), TEXT("SparseVolumeTextureParameterValue"), TEXT("SparseVolumeTextureParameterValues"));
	CheckMovedType(FFontParameterValue::StaticStruct(), TEXT("FontParameterValue"), TEXT("FontParameterValues"));
	CheckMovedType(FToonProfileParameterValue::StaticStruct(), TEXT("ToonProfileParameterValue"), TEXT("ToonProfileParameterValues"));
	CheckMovedType(FMaterialCacheFieldParameterValue::StaticStruct(), TEXT("MaterialCacheFieldParameterValue"), TEXT("MaterialCacheFieldParameterValues"));
}

struct FFixture
{
	TStrongObjectPtr<UMaterial> Material{ NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient) };
	TStrongObjectPtr<UMaterialInstanceConstant> Parent{ NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient) };
	TStrongObjectPtr<UMaterialInstanceConstant> Child{ NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient) };
	TStrongObjectPtr<UMaterialInstanceConstant> Other{ NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient) };
	TStrongObjectPtr<UFont> Font{ NewObject<UFont>(GetTransientPackage(), NAME_None, RF_Transient) };
	TStrongObjectPtr<UFont> OtherFont{ NewObject<UFont>(GetTransientPackage(), NAME_None, RF_Transient) };
	TStrongObjectPtr<URuntimeVirtualTexture> VirtualTexture{ NewObject<URuntimeVirtualTexture>(GetTransientPackage(), NAME_None, RF_Transient) };
	FGuid FontGuid = FGuid::NewGuid();

	FFixture()
	{
		Parent->Parent = Material.Get();
		Child->Parent = Parent.Get();
		Other->Parent = Parent.Get();

		// A font parameter resolves to the texture of its page, so the fonts need pages
		for (UFont* EachFont : { Font.Get(), OtherFont.Get() })
		{
			for (int32 Page = 0; Page < 5; ++Page)
			{
				EachFont->Textures.Add(NewObject<UTexture2D>(EachFont, NAME_None, RF_Transient));
			}
		}
	}

	FFontParameterValue MakeFont(UFont* Value, int32 Page) const
	{
		FFontParameterValue Param;
		Param.ParameterInfo = FMaterialParameterInfo(TEXT("Glyphs"));
		Param.FontValue = Value;
		Param.FontPage = Page;
		Param.ExpressionGUID = FontGuid;
		return Param;
	}
};

TEST_CASE("RenderAssets::MaterialInstanceParameterTypes::Font overrides", "[RenderAssets][MaterialInstance]")
{
	FFixture F;
	REQUIRE(F.Material);
	REQUIRE(F.Parent);
	REQUIRE(F.Child);
	REQUIRE(F.Font);
	REQUIRE(F.OtherFont);

	CHECK_FALSE(F.Child->HasAnyParameterOverride());
	// No comparable override at all is not redundant
	CHECK_FALSE(F.Child->AreParameterOverridesValueRedundant());

	F.Child->FontParameterValues.Add(F.MakeFont(F.Font.Get(), 2));
	CHECK(F.Child->HasAnyParameterOverride());

	// The override is found by its parameter info, with its font and page
	FMaterialParameterMetadata Value;
	REQUIRE(F.Child->GetParameterOverrideValue(EMaterialParameterType::Font, FMemoryImageMaterialParameterInfo(FName(TEXT("Glyphs"))), Value));
	CHECK(Value.Value.Font.Value == F.Font.Get());
	CHECK(Value.Value.Font.Page == 2);
	CHECK_FALSE(F.Child->GetParameterOverrideValue(EMaterialParameterType::Font, FMemoryImageMaterialParameterInfo(FName(TEXT("Missing"))), Value));
	CHECK_FALSE(F.Child->GetParameterOverrideValue(EMaterialParameterType::Scalar, FMemoryImageMaterialParameterInfo(FName(TEXT("Glyphs"))), Value));

	// A page the font does not have resolves to no texture, so the override is not found
	F.Child->FontParameterValues[0].FontPage = 7;
	CHECK_FALSE(F.Child->GetParameterOverrideValue(EMaterialParameterType::Font, FMemoryImageMaterialParameterInfo(FName(TEXT("Glyphs"))), Value));
	F.Child->FontParameterValues[0].FontPage = 2;

	SECTION("Redundant only when the parent resolves the same font and page")
	{
		// The parent has no such parameter
		CHECK_FALSE(F.Child->AreParameterOverridesValueRedundant());

		F.Parent->FontParameterValues.Add(F.MakeFont(F.Font.Get(), 2));
		CHECK(F.Child->AreParameterOverridesValueRedundant());

		F.Parent->FontParameterValues[0].FontPage = 3;
		CHECK_FALSE(F.Child->AreParameterOverridesValueRedundant());

		F.Parent->FontParameterValues[0] = F.MakeFont(F.OtherFont.Get(), 2);
		CHECK_FALSE(F.Child->AreParameterOverridesValueRedundant());

		// A layer parameter is never compared
		F.Parent->FontParameterValues[0] = F.MakeFont(F.Font.Get(), 2);
		F.Child->FontParameterValues[0].ParameterInfo = FMaterialParameterInfo(TEXT("Glyphs"), EMaterialParameterAssociation::LayerParameter, 0);
		CHECK_FALSE(F.Child->AreParameterOverridesValueRedundant());
	}

	SECTION("Equivalent only with the same font override")
	{
		CHECK_FALSE(F.Child->Equivalent(F.Other.Get()));
		F.Other->FontParameterValues.Add(F.MakeFont(F.Font.Get(), 2));
		CHECK(F.Child->Equivalent(F.Other.Get()));
		F.Other->FontParameterValues[0].FontPage = 1;
		CHECK_FALSE(F.Child->Equivalent(F.Other.Get()));
	}
}

TEST_CASE("RenderAssets::MaterialInstanceParameterTypes::Other moved types", "[RenderAssets][MaterialInstance]")
{
	FFixture F;
	REQUIRE(F.Child);
	REQUIRE(F.VirtualTexture);

	FRuntimeVirtualTextureParameterValue VirtualTextureParam;
	VirtualTextureParam.ParameterInfo = FMaterialParameterInfo(TEXT("Terrain"));
	VirtualTextureParam.ParameterValue = F.VirtualTexture.Get();
	VirtualTextureParam.ExpressionGUID = FGuid::NewGuid();
	F.Child->RuntimeVirtualTextureParameterValues.Add(VirtualTextureParam);

	CHECK(F.Child->HasAnyParameterOverride());
	FMaterialParameterMetadata Value;
	REQUIRE(F.Child->GetParameterOverrideValue(EMaterialParameterType::RuntimeVirtualTexture, FMemoryImageMaterialParameterInfo(FName(TEXT("Terrain"))), Value));
	CHECK(Value.Value == FMaterialParameterValue(F.VirtualTexture.Get()));

	// These types are never compared with the parent, so any of them keeps the instance from being redundant
	F.Parent->RuntimeVirtualTextureParameterValues.Add(VirtualTextureParam);
	CHECK_FALSE(F.Child->AreParameterOverridesValueRedundant());

	CHECK_FALSE(F.Child->Equivalent(F.Other.Get()));
	F.Other->RuntimeVirtualTextureParameterValues.Add(VirtualTextureParam);
	CHECK(F.Child->Equivalent(F.Other.Get()));

	FParameterCollectionParameterValue CollectionParam;
	CollectionParam.ParameterInfo = FMaterialParameterInfo(TEXT("Collection"));
	CollectionParam.ExpressionGUID = FGuid::NewGuid();
	F.Child->ParameterCollectionParameterValues.Add(CollectionParam);
	CHECK_FALSE(F.Child->Equivalent(F.Other.Get()));
	F.Other->ParameterCollectionParameterValues.Add(CollectionParam);
	CHECK(F.Child->Equivalent(F.Other.Get()));
}

TEST_CASE("RenderAssets::MaterialInstanceParameterTypes::Equivalent compares texture collection overrides", "[RenderAssets][MaterialInstance]")
{
	FFixture F;
	REQUIRE(F.Child);
	REQUIRE(F.Other);
	CHECK(F.Child->Equivalent(F.Other.Get()));

	// An instance with a texture collection override is not equivalent to one without it
	FTextureCollectionParameterValue CollectionParam(FMaterialParameterInfo(TEXT("Textures")));
	CollectionParam.ExpressionGUID = FGuid::NewGuid();
	F.Child->TextureCollectionParameterValues.Add(CollectionParam);
	CHECK_FALSE(F.Child->Equivalent(F.Other.Get()));

	F.Other->TextureCollectionParameterValues.Add(CollectionParam);
	CHECK(F.Child->Equivalent(F.Other.Get()));

	// Nor to one that sets the same parameter to another collection
	TStrongObjectPtr<UTextureCollection> Collection(NewObject<UTextureCollection>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UTextureCollection> OtherCollection(NewObject<UTextureCollection>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Collection);
	REQUIRE(OtherCollection);
	F.Child->TextureCollectionParameterValues[0].ParameterValue = Collection.Get();
	F.Other->TextureCollectionParameterValues[0].ParameterValue = Collection.Get();
	CHECK(F.Child->Equivalent(F.Other.Get()));
	F.Other->TextureCollectionParameterValues[0].ParameterValue = OtherCollection.Get();
	CHECK_FALSE(F.Child->Equivalent(F.Other.Get()));

	// Nor to one that overrides another texture collection parameter
	F.Other->TextureCollectionParameterValues[0] = F.Child->TextureCollectionParameterValues[0];
	F.Other->TextureCollectionParameterValues[0].ParameterInfo = FMaterialParameterInfo(TEXT("OtherTextures"));
	CHECK_FALSE(F.Child->Equivalent(F.Other.Get()));
}

TEST_CASE("RenderAssets::MaterialInstanceParameterTypes::Dynamic instances clear and copy them", "[RenderAssets][MaterialInstance]")
{
	FFixture F;
	REQUIRE(F.Parent);
	TStrongObjectPtr<UMaterialInstanceDynamic> Dynamic(UMaterialInstanceDynamic::Create(F.Parent.Get(), GetTransientPackage()));
	REQUIRE(Dynamic);

	F.Child->FontParameterValues.Add(F.MakeFont(F.Font.Get(), 4));
	FTextureCollectionParameterValue CollectionParam;
	CollectionParam.ParameterInfo = FMaterialParameterInfo(TEXT("Textures"));
	F.Child->TextureCollectionParameterValues.Add(CollectionParam);
	FRuntimeVirtualTextureParameterValue VirtualTextureParam;
	VirtualTextureParam.ParameterInfo = FMaterialParameterInfo(TEXT("Terrain"));
	VirtualTextureParam.ParameterValue = F.VirtualTexture.Get();
	F.Child->RuntimeVirtualTextureParameterValues.Add(VirtualTextureParam);

	// Copying overrides takes fonts and texture collections, as before the move, and leaves the other moved types out
	Dynamic->CopyParameterOverrides(F.Child.Get());
	REQUIRE(Dynamic->FontParameterValues.Num() == 1);
	CHECK(Dynamic->FontParameterValues[0].FontValue == F.Font.Get());
	CHECK(Dynamic->FontParameterValues[0].FontPage == 4);
	CHECK(Dynamic->TextureCollectionParameterValues.Num() == 1);
	CHECK(Dynamic->RuntimeVirtualTextureParameterValues.IsEmpty());

	Dynamic->RuntimeVirtualTextureParameterValues.Add(VirtualTextureParam);
	FToonProfileParameterValue ToonParam;
	ToonParam.ParameterInfo = FMaterialParameterInfo(TEXT("Toon"));
	Dynamic->ToonProfileParameterValues.Add(ToonParam);

	Dynamic->ClearParameterValues();
	CHECK(Dynamic->FontParameterValues.IsEmpty());
	CHECK(Dynamic->TextureCollectionParameterValues.IsEmpty());
	CHECK(Dynamic->RuntimeVirtualTextureParameterValues.IsEmpty());
	CHECK(Dynamic->ToonProfileParameterValues.IsEmpty());
	CHECK_FALSE(Dynamic->HasAnyParameterOverride());
}

} // namespace UE::RenderAssets::Tests::MaterialInstanceParameterTypes

#endif // WITH_LOW_LEVEL_TESTS
