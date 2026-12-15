// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// A material saved before the tessellation parameters were removed, loaded from a file in the process without Engine. The
// saved file is changed to carry the older version of the asset, as an old asset has it.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialCookFixture.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionCollection.h"
#include "Misc/FileHelper.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/UE5MainStreamObjectVersion.h"

namespace UE::Cook::Tests
{

// Sets the version of UE5Main in the custom versions of the saved package summary, which are a count and then each key with its version.
static bool SetSavedUE5MainVersion(const FString& Filename, int32 Version)
{
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Filename))
	{
		return false;
	}

	const FGuid Key = FUE5MainStreamObjectVersion::GUID;
	const uint32 KeyParts[4] = { Key.A, Key.B, Key.C, Key.D };
	for (int32 Offset = 0; Offset + 20 <= Bytes.Num(); ++Offset)
	{
		if (FMemory::Memcmp(Bytes.GetData() + Offset, KeyParts, sizeof(KeyParts)) == 0)
		{
			FMemory::Memcpy(Bytes.GetData() + Offset + sizeof(KeyParts), &Version, sizeof(Version));
			return FFileHelper::SaveArrayToFile(Bytes, *Filename);
		}
	}
	return false;
}

TEST_CASE("RenderCooker::A material saved before the tessellation parameters were removed loads with remapped Break outputs", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;
	UPackage* Package = Fixture.NewPackage(TEXT("OldBreakAsset"));
	UMaterial* Material = Fixture.NewAsset<UMaterial>(*Package, TEXT("Material"));
	UMaterialEditorOnlyData* EditorOnly = Material->GetEditorOnlyData();
	REQUIRE(EditorOnly);

	UMaterialExpressionBreakMaterialAttributes* Break = NewObject<UMaterialExpressionBreakMaterialAttributes>(Material, TEXT("Break"));
	EditorOnly->ExpressionCollection.AddExpression(Break);
	EditorOnly->Roughness.Expression = Break;
	EditorOnly->Roughness.OutputIndex = 13;   // an output after the removed pair
	EditorOnly->Metallic.Expression = Break;
	EditorOnly->Metallic.OutputIndex = 12;    // MP_TessellationMultiplier, removed
	EditorOnly->BaseColor.Expression = Break;
	EditorOnly->BaseColor.OutputIndex = 3;    // before the removed pair

	bool bEdited = false;
	UMaterial* Loaded = Fixture.SaveEditAndReload<UMaterial>(*Package, TEXT("Material"), [&bEdited](const FString& Filename)
	{
		bEdited = SetSavedUE5MainVersion(Filename, FUE5MainStreamObjectVersion::RemovingTessellationParameters - 1);
	});
	REQUIRE(bEdited);
	REQUIRE(Loaded);

	const UMaterialEditorOnlyData* LoadedData = Loaded->GetEditorOnlyData();
	REQUIRE(LoadedData);
	CHECK(LoadedData->Roughness.Expression != nullptr);
	CHECK(LoadedData->Roughness.OutputIndex == 11);
	CHECK(LoadedData->Metallic.Expression == nullptr);
	CHECK(LoadedData->BaseColor.Expression != nullptr);
	CHECK(LoadedData->BaseColor.OutputIndex == 3);
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
