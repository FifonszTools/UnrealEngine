// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "CoreTypes.h"
#include "PerQualityLevelProperties.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "TestHarness.h"
#include "UObject/Class.h"

namespace UE::EngineCore::Tests
{

// FPerQualityLevelInt holds UStaticMesh's per-quality-level minimum LOD, which the running game reads at the quality
// level it runs at. Its serialized bytes and its /Script path are part of every saved and cooked asset that holds one.
// This executable links EngineCore without Engine.

TEST_CASE("EngineCore::PerQualityLevelProperties::The types keep their Engine script paths", "[EngineCore][PerQualityLevelProperties]")
{
	CHECK(FPerQualityLevelInt::StaticStruct()->GetPathName() == TEXT("/Script/Engine.PerQualityLevelInt"));
	CHECK(FPerQualityLevelFloat::StaticStruct()->GetPathName() == TEXT("/Script/Engine.PerQualityLevelFloat"));
	CHECK(StaticEnum<EPerQualityLevels>()->GetPathName() == TEXT("/Script/Engine.EPerQualityLevels"));
}

TEST_CASE("EngineCore::PerQualityLevelProperties::Values by quality level", "[EngineCore][PerQualityLevelProperties]")
{
	FPerQualityLevelInt Property(4);
	CHECK(Property.GetValue(2) == 4);
	CHECK(Property.GetLowestValue() == 4);

	Property.PerQuality.Add((int32)EPerQualityLevels::Medium, 2);
	Property.PerQuality.Add((int32)EPerQualityLevels::Epic, 6);
	CHECK(Property.GetDefault() == 4);
	CHECK(Property.GetValue((int32)EPerQualityLevels::Medium) == 2);
	CHECK(Property.GetValue((int32)EPerQualityLevels::Epic) == 6);
	// A level without its own value, and an unset (negative) level, fall back to the default.
	CHECK(Property.GetValue((int32)EPerQualityLevels::Low) == 4);
	CHECK(Property.GetValue(-1) == 4);
	CHECK(Property.GetLowestValue() == 2);

	FPerQualityLevelFloat FloatProperty(1.5f);
	FloatProperty.PerQuality.Add((int32)EPerQualityLevels::Low, 0.25f);
	CHECK(FloatProperty.GetValue((int32)EPerQualityLevels::Low) == 0.25f);
	CHECK(FloatProperty.GetValue((int32)EPerQualityLevels::High) == 1.5f);
	CHECK(FloatProperty.GetLowestValue() == 0.25f);
}

TEST_CASE("EngineCore::PerQualityLevelProperties::Quality level names and conversions", "[EngineCore][PerQualityLevelProperties]")
{
	CHECK(QualityLevelProperty::QualityLevelToFName(0) == FName(TEXT("Low")));
	CHECK(QualityLevelProperty::QualityLevelToFName(4) == FName(TEXT("Cinematic")));
	CHECK(QualityLevelProperty::QualityLevelToFName(5) == NAME_None);
	CHECK(QualityLevelProperty::QualityLevelToFName(-1) == NAME_None);
	CHECK(QualityLevelProperty::FNameToQualityLevel(FName(TEXT("Epic"))) == 3);
	CHECK(QualityLevelProperty::FNameToQualityLevel(FName(TEXT("Ultra"))) == INDEX_NONE);

	TMap<EPerQualityLevels, int32> ByEnum;
	ByEnum.Add(EPerQualityLevels::High, 7);
	const TMap<int32, int32> ByIndex = QualityLevelProperty::ConvertQualityLevelData(ByEnum);
	REQUIRE(ByIndex.Num() == 1);
	CHECK(ByIndex.FindChecked(2) == 7);
	const TMap<EPerQualityLevels, int32> BackByEnum = QualityLevelProperty::ConvertQualityLevelData(ByIndex);
	CHECK(BackByEnum.FindChecked(EPerQualityLevels::High) == 7);

	FPerQualityLevelInt Property(4);
	Property.PerQuality.Add((int32)EPerQualityLevels::Medium, 2);
	FPerQualityLevelFloat FloatProperty(1.5f);
	FloatProperty.PerQuality.Add((int32)EPerQualityLevels::Low, 0.25f);
#if WITH_EDITORONLY_DATA
	CHECK(Property.ToString() == TEXT("4, Medium=2"));
	CHECK(FloatProperty.ToString() == TEXT("1.500000, Low=0.250000"));
#else
	CHECK(Property.ToString() == TEXT("4"));
	CHECK(FloatProperty.ToString() == TEXT("1.500000"));
#endif
}

TEST_CASE("EngineCore::PerQualityLevelProperties::Serialize writes the cooked flag, the default and the per-quality map, and reads them back", "[EngineCore][PerQualityLevelProperties]")
{
	FPerQualityLevelInt Property(4);
	Property.PerQuality.Add((int32)EPerQualityLevels::Medium, 2);

	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Property.Serialize(Writer);

	// bCooked (false, outside a cook), Default, then PerQuality (count, then each level and value)
	const TArray<uint8> Expected = {
		0, 0, 0, 0,
		4, 0, 0, 0,
		1, 0, 0, 0,
		1, 0, 0, 0,
		2, 0, 0, 0 };
	CHECK(Bytes == Expected);

	FPerQualityLevelInt Loaded;
	FMemoryReader Reader(Bytes);
	Loaded.Serialize(Reader);
	CHECK(Loaded.Default == 4);
	REQUIRE(Loaded.PerQuality.Num() == 1);
	CHECK(Loaded.PerQuality.FindChecked((int32)EPerQualityLevels::Medium) == 2);

	FPerQualityLevelFloat FloatProperty(1.0f);
	TArray<uint8> FloatBytes;
	FMemoryWriter FloatWriter(FloatBytes);
	FloatProperty.Serialize(FloatWriter);
	// bCooked, Default 1.0f, then an empty PerQuality
	const TArray<uint8> FloatExpected = {
		0, 0, 0, 0,
		0x00, 0x00, 0x80, 0x3F,
		0, 0, 0, 0 };
	CHECK(FloatBytes == FloatExpected);
}

} // namespace UE::EngineCore::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
