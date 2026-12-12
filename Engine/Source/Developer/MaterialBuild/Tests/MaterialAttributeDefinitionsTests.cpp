// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "Materials/MaterialAttributeDefinitions.h"
#include "Materials/MaterialProperty.h"
#include "Misc/StringBuilder.h"
#include "RHIDefinitions.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests
{

TEST_CASE("MaterialBuild::MaterialAttributeDefinitions::DefinitionsWithoutEngine", "[MaterialBuild][MaterialAttributeDefinitions]")
{
	const FGuid BaseColorID(0x69B8D336, 0x16ED4D49, 0x9AA49729, 0x2F050F7A);
	CHECK(FMaterialAttributeDefinitions::GetID(MP_BaseColor) == BaseColorID);
	CHECK(FMaterialAttributeDefinitions::GetProperty(BaseColorID) == MP_BaseColor);
	CHECK(FMaterialAttributeDefinitions::GetAttributeName(MP_BaseColor) == TEXT("BaseColor"));
	CHECK(FMaterialAttributeDefinitions::GetValueType(MP_Normal) == MCT_Float3);
	CHECK(FMaterialAttributeDefinitions::GetShaderFrequency(MP_WorldPositionOffset) == SF_Vertex);
	CHECK(FMaterialAttributeDefinitions::GetDefaultValue(MP_Opacity) == FVector4f(1, 0, 0, 0));

	// The built-in custom outputs are defined here; Engine only adds their expression classes.
	const FGuid BentNormalID(0xfbd7b46e, 0xb1234824, 0xbde76b23, 0x609f984c);
	CHECK(FMaterialAttributeDefinitions::GetCustomAttributeID(TEXT("BentNormal")) == BentNormalID);
	TOptional<FMaterialCustomOutputAttributeDefinition> BentNormal = FMaterialAttributeDefinitions::GetCustomAttributeCopy(BentNormalID);
	REQUIRE(BentNormal.IsSet());
	CHECK(BentNormal->FunctionName == TEXT("GetBentNormal"));
	CHECK(BentNormal->Property == MP_CustomOutput);

	TArray<FMaterialCustomOutputAttributeDefinition> CustomAttributes;
	FMaterialAttributeDefinitions::GetCustomAttributeList(CustomAttributes);
	CHECK(CustomAttributes.Num() == 9);
}

TEST_CASE("MaterialBuild::MaterialAttributeDefinitions::DDCKeyIsStable", "[MaterialBuild][MaterialAttributeDefinitions]")
{
	// SHA1 of the attribute IDs in definition order, then the custom output IDs. A change here invalidates every material shader map.
	TUtf8StringBuilder<64> Key;
	FMaterialAttributeDefinitions::AppendDDCKeyString(Key);
	CHECK(FUtf8StringView(Key) == UTF8TEXTVIEW("832BCA007A2C4164BA2FB30C8CD0F64684ACE108"));
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
