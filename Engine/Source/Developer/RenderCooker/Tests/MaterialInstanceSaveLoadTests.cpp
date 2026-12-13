// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// A material instance written to a package and read back, in the cooker process without Engine: the parent it points
// to and the parameter values and property overrides it carries.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "MaterialCookFixture.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "TestHarness.h"
#include "UObject/Package.h"

namespace UE::Cook::Tests
{

TEST_CASE("RenderCooker::MaterialInstanceSaveLoad::An instance keeps its parent, parameters and overrides through a save and a load", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;

	// The parent is saved and loaded first, so the instance below points to the material of the file.
	UPackage* ParentPackage = Fixture.NewPackage(TEXT("M_InstanceParent"));
	REQUIRE(Fixture.NewAsset<UMaterial>(*ParentPackage, TEXT("M_InstanceParent")));
	UMaterial* Parent = Fixture.SaveAndReload<UMaterial>(*ParentPackage, TEXT("M_InstanceParent"));
	REQUIRE(Parent);

	UPackage* InstancePackage = Fixture.NewPackage(TEXT("MI_Saved"));
	UMaterialInstanceConstant* Instance = Fixture.NewAsset<UMaterialInstanceConstant>(*InstancePackage, TEXT("MI_Saved"));
	REQUIRE(Instance);
	Instance->Parent = Parent;

	FScalarParameterValue Scalar;
	Scalar.ParameterInfo.Name = TEXT("Brightness");
	Scalar.ParameterValue = 2.5f;
	Instance->ScalarParameterValues.Add(Scalar);
	FScalarParameterValue OtherScalar;
	OtherScalar.ParameterInfo.Name = TEXT("Roughness");
	OtherScalar.ParameterValue = -0.25f;
	Instance->ScalarParameterValues.Add(OtherScalar);

	FVectorParameterValue Vector;
	Vector.ParameterInfo.Name = TEXT("Tint");
	Vector.ParameterValue = FLinearColor(0.25f, 0.5f, 0.75f, 1.f);
	Instance->VectorParameterValues.Add(Vector);

	Instance->BasePropertyOverrides.bOverride_OpacityMaskClipValue = true;
	Instance->BasePropertyOverrides.OpacityMaskClipValue = 0.125f;

	UMaterialInstanceConstant* Loaded = Fixture.SaveAndReload<UMaterialInstanceConstant>(*InstancePackage, TEXT("MI_Saved"));
	REQUIRE(Loaded);

	REQUIRE(Loaded->Parent != nullptr);
	CHECK(Loaded->Parent->GetPathName() == TEXT("/MaterialCookTests/M_InstanceParent.M_InstanceParent"));

	REQUIRE(Loaded->ScalarParameterValues.Num() == 2);
	CHECK(Loaded->ScalarParameterValues[0].ParameterInfo == Scalar.ParameterInfo);
	CHECK(Loaded->ScalarParameterValues[0].ParameterInfo.Name == TEXT("Brightness"));
	CHECK(Loaded->ScalarParameterValues[0].ParameterValue == 2.5f);
	CHECK(Loaded->ScalarParameterValues[1].ParameterInfo == OtherScalar.ParameterInfo);
	CHECK(Loaded->ScalarParameterValues[1].ParameterInfo.Name == TEXT("Roughness"));
	CHECK(Loaded->ScalarParameterValues[1].ParameterValue == -0.25f);

	REQUIRE(Loaded->VectorParameterValues.Num() == 1);
	CHECK(Loaded->VectorParameterValues[0].ParameterInfo == Vector.ParameterInfo);
	CHECK(Loaded->VectorParameterValues[0].ParameterInfo.Name == TEXT("Tint"));
	CHECK(Loaded->VectorParameterValues[0].ParameterValue == FLinearColor(0.25f, 0.5f, 0.75f, 1.f));

	CHECK(Loaded->BasePropertyOverrides.bOverride_OpacityMaskClipValue);
	CHECK(Loaded->BasePropertyOverrides.OpacityMaskClipValue == 0.125f);
	// A property the instance does not override stays off
	CHECK(!Loaded->BasePropertyOverrides.bOverride_BlendMode);
	CHECK(!Loaded->BasePropertyOverrides.bOverride_TwoSided);
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
