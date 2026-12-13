// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Tests for the compact material uniform buffer helpers RenderAssets shares with material translation: the copy segments
// that move members from the canonical buffer into the compact one, and the compact buffer's struct with merged segments.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialShared.h"
#include "Materials/MaterialSharedInternal.h"
#include "ShaderParameterMetadata.h"
#include "Templates/UniquePtr.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::MaterialCompactUniformBuffer
{

FShaderParametersMetadata::FMember MakeMember(const TCHAR* Name, uint32 Offset, uint32 NumElements = 0)
{
	return FShaderParametersMetadata::FMember(Name, TEXT(""), __LINE__, Offset, UBMT_FLOAT32, EShaderPrecisionModifier::Float, 1, 4, NumElements, nullptr);
}

FCompactionMetaDataSegment MakeSegment(uint16 SrcOffset, uint16 DestOffset, uint16 SizeToCopy)
{
	FCompactionMetaDataSegment Segment;
	Segment.SrcOffset = SrcOffset;
	Segment.DestOffset = DestOffset;
	Segment.SizeToCopy = SizeToCopy;
	return Segment;
}

void CheckSegment(const FCompactionMetaDataSegment& Segment, uint16 SrcOffset, uint16 DestOffset, uint16 SizeToCopy)
{
	CHECK(Segment.SrcOffset == SrcOffset);
	CHECK(Segment.DestOffset == DestOffset);
	CHECK(Segment.SizeToCopy == SizeToCopy);
}

TEST_CASE("MaterialBuild::MaterialCompactUniformBuffer::A copy segment takes the offsets of its members", "[MaterialBuild][MaterialCompactUniformBuffer]")
{
	TArray<FCompactionMetaDataSegment> Segments;
	AddCopySegment(Segments, MakeMember(TEXT("Source"), 48), MakeMember(TEXT("Dest"), 16), 12);
	AddCopySegment(Segments, MakeMember(TEXT("Source"), 0), MakeMember(TEXT("Dest"), 0), 16);
	REQUIRE(Segments.Num() == 2);
	CheckSegment(Segments[0], 48, 16, 12);
	CheckSegment(Segments[1], 0, 0, 16);
}

TEST_CASE("MaterialBuild::MaterialCompactUniformBuffer::The compact struct merges contiguous segments", "[MaterialBuild][MaterialCompactUniformBuffer]")
{
	const TArray<FShaderParametersMetadata::FMember> Members{ MakeMember(TEXT("Vectors"), 0, 3) };
	const uint32 StructSize = 3 * sizeof(FVector4f);

	SECTION("Without a compact expression set there is no struct")
	{
		TArray<FCompactionMetaDataSegment> Segments{ MakeSegment(0, 0, 16) };
		CHECK(CreateCompactShaderParametersMetadata(nullptr, TEXT("MaterialVS"), TEXT("MaterialVS"), TEXT("MaterialUniformsVS"), TEXT("MaterialVS"), Members, StructSize, Segments) == nullptr);
	}

	SECTION("Segments are sorted by source and merged where the source has no hole")
	{
		// Given out of order: two members next to each other in the canonical buffer, then one after a hole.
		TArray<FCompactionMetaDataSegment> Segments{ MakeSegment(64, 32, 16), MakeSegment(16, 16, 16), MakeSegment(0, 0, 16) };
		FCompactUniformExpressionSet Compact;
		const TUniquePtr<FShaderParametersMetadata> Struct(CreateCompactShaderParametersMetadata(&Compact, TEXT("MaterialVSLayout"), TEXT("MaterialVS"), TEXT("MaterialUniformsVS"), TEXT("MaterialVS"), Members, StructSize, Segments));
		REQUIRE(Struct);

		CHECK(Struct->GetSize() == StructSize);
		CHECK(FCString::Strcmp(Struct->GetStructTypeName(), TEXT("MaterialUniformsVS")) == 0);
		CHECK(FCString::Strcmp(Struct->GetShaderVariableName(), TEXT("MaterialVS")) == 0);
		CHECK(Struct->GetMembers().Num() == 1);
		CHECK(FString(Compact.UniformBufferLayoutInitializer.GetDebugName()) == TEXT("MaterialVSLayout"));

		// The segments given are left sorted.
		REQUIRE(Segments.Num() == 3);
		CheckSegment(Segments[0], 0, 0, 16);
		CheckSegment(Segments[1], 16, 16, 16);
		CheckSegment(Segments[2], 64, 32, 16);

		REQUIRE(Compact.CompactionSegments.Num() == 2);
		CheckSegment(Compact.CompactionSegments[0], 0, 0, 32);
		CheckSegment(Compact.CompactionSegments[1], 64, 32, 16);
	}

	SECTION("A single segment stays as it is")
	{
		TArray<FCompactionMetaDataSegment> Segments{ MakeSegment(32, 0, 48) };
		FCompactUniformExpressionSet Compact;
		const TUniquePtr<FShaderParametersMetadata> Struct(CreateCompactShaderParametersMetadata(&Compact, TEXT("MaterialVS"), TEXT("MaterialVS"), TEXT("MaterialUniformsVS"), TEXT("MaterialVS"), Members, StructSize, Segments));
		REQUIRE(Struct);
		REQUIRE(Compact.CompactionSegments.Num() == 1);
		CheckSegment(Compact.CompactionSegments[0], 32, 0, 48);
	}

	SECTION("No segments leave one empty segment")
	{
		TArray<FCompactionMetaDataSegment> Segments;
		FCompactUniformExpressionSet Compact;
		const TUniquePtr<FShaderParametersMetadata> Struct(CreateCompactShaderParametersMetadata(&Compact, TEXT("MaterialVS"), TEXT("MaterialVS"), TEXT("MaterialUniformsVS"), TEXT("MaterialVS"), Members, StructSize, Segments));
		REQUIRE(Struct);
		REQUIRE(Compact.CompactionSegments.Num() == 1);
		CheckSegment(Compact.CompactionSegments[0], 0, 0, 0);
	}
}

} // namespace UE::MaterialBuild::Tests::MaterialCompactUniformBuffer

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
