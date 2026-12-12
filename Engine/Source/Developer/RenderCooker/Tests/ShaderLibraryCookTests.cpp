// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The cook-side shader library: the cook host RenderCore reaches it through, the resources it stores, and the merge of
// published shader map metadata that an incremental cook starts from.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "DataDrivenShaderPlatformInfo.h"
#include "IO/IoHash.h"
#include "Memory/CompositeBuffer.h"
#include "Misc/ScopeExit.h"
#include "RenderCooker/ShaderLibraryCookData.h"
#include "RenderCooker/ShaderLibraryCooker.h"
#include "RenderCookerTestShaders.h"
#include "ShaderCodeArchive.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCore.h"
#include "ShaderLibrary/EditorShaderCodeArchive.h"
#include "ShaderLibrary/IShaderLibraryCookHost.h"
#include "TestHarness.h"

namespace UE::Cook::Tests
{

TEST_CASE("RenderCooker::ShaderLibrary::CookHostFollowsTheCookCollection", "[RenderCooker]")
{
	const TArray<FName> Formats = GetTestShaderFormats();
	REQUIRE(!Formats.IsEmpty());
	const EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(Formats[0]);

	// RenderCooker registers its host when it loads; with no cook running it collects nothing.
	UE::ShaderLibrary::IShaderLibraryCookHost& Host = UE::ShaderLibrary::GetShaderLibraryCookHost();
	REQUIRE(!FShaderLibraryCooker::IsShaderLibraryEnabled());
	CHECK(!Host.IsShaderLibraryEnabled());
	CHECK(!Host.NeedsShaderStableKeys(EShaderPlatform::SP_NumPlatforms));

	FShaderLibraryCooker::InitForCooking(false, nullptr);
	// Shuts the cook down if a check below fails early; Shutdown is safe to call again after the explicit call at the end.
	ON_SCOPE_EXIT
	{
		FShaderLibraryCooker::Shutdown();
	};

	// A cook runs the runtime collection too, so code that asks FShaderCodeLibrary sees an enabled library.
	CHECK(Host.IsShaderLibraryEnabled());
	CHECK(FShaderCodeLibrary::IsEnabled());
	CHECK(!Host.NeedsShaderStableKeys(EShaderPlatform::SP_NumPlatforms));

	FShaderLibraryCooker::CookShaderFormats({ { Formats[0], true, false } });
	CHECK(Host.NeedsShaderStableKeys(Platform));
	CHECK(Host.NeedsShaderStableKeys(EShaderPlatform::SP_NumPlatforms));

	FShaderLibraryCooker::Shutdown();
	CHECK(!Host.IsShaderLibraryEnabled());
	CHECK(!Host.NeedsShaderStableKeys(EShaderPlatform::SP_NumPlatforms));
	CHECK(!FShaderCodeLibrary::IsEnabled());
}

TEST_CASE("RenderCooker::ShaderLibrary::ResourceBufferClearsPipelineUsage", "[RenderCooker]")
{
	const uint8 CodeBytes[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	FShaderCode Code;
	Code.GetWriteAccess().Append(CodeBytes, UE_ARRAY_COUNT(CodeBytes));
	Code.FinalizeShaderCode();
	FShaderHash ShaderHash;
	ShaderHash.Hash = 1;
	const FShaderCodeResource Compiled = Code.GetFinalizedResource(SF_Vertex, ShaderHash);
	FShaderCodeResource InShaderMap = Compiled;
	InShaderMap.AddPipelineUsage(EShaderPipelineUsageFlags::SupportsNullPixelShader);

	using UE::ShaderLibrary::Private::MakeShaderLibraryResourceBuffer;
	const FIoHash CompiledHash = FIoHash::HashBuffer(Compiled.GetCacheBuffer());
	// The usage of a shader map changes the bytes of the resource it holds.
	CHECK(FIoHash::HashBuffer(InShaderMap.GetCacheBuffer()) != CompiledHash);
	// A resource without usage is stored as it is.
	CHECK(FIoHash::HashBuffer(MakeShaderLibraryResourceBuffer(Compiled)) == CompiledHash);
	// A resource with usage is stored as the compile job produced it.
	CHECK(FIoHash::HashBuffer(MakeShaderLibraryResourceBuffer(InShaderMap)) == CompiledHash);
	// The resource of the shader map keeps its usage.
	CHECK(InShaderMap.GetPipelineUsage() == EShaderPipelineUsageFlags::SupportsNullPixelShader);
}

TEST_CASE("RenderCooker::ShaderLibrary::MergePublishedShaderMapMetadata", "[RenderCooker]")
{
	const auto Hash = [](uint64 Value) { FShaderHash Result; Result.Hash = Value; return Result; };
	FSerializedShaderArchive Source;
	for (int32 Index = 0; Index < 3; ++Index)
	{
		int32 AddedIndex = INDEX_NONE;
		REQUIRE(Source.FindOrAddShader(Hash(10 * (Index + 1)), AddedIndex));
		FShaderCodeEntry& Entry = Source.ShaderEntries[AddedIndex];
		Entry.Size = 4;
		Entry.SetUncompressedSize(4);
		Entry.SetFrequency(SF_Vertex);
		Source.ShaderTypes[AddedIndex].Data.Add(100 + Index);
	}
	const FName AssetA(TEXT("/Game/ZenMergeA"));
	const FName AssetB(TEXT("/Game/ZenMergeB"));
	for (int32 Index = 0; Index < 2; ++Index)
	{
		FShaderMapAssetPaths Assets;
		Assets.Add(Index == 0 ? AssetA : AssetB);
		int32 MapIndex = INDEX_NONE;
		REQUIRE(Source.FindOrAddShaderMapEditor(Hash(200 + Index), MapIndex, &Assets, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook));
		FShaderMapEntry& MapEntry = Source.ShaderMapEntries[MapIndex];
		MapEntry.ShaderIndicesOffset = Index * 2;
		MapEntry.NumShaders = 2;
	}
	Source.ShaderIndices = { 2, 0, 0, 1 };
	Source.AddShaderPipelineUsage(0, EShaderPipelineUsageFlags::SupportsNullPixelShader);
	Source.AddShaderPipelineUsage(1, EShaderPipelineUsageFlags::SupportsNullPixelShader);
	Source.Finalize();

	// The current cook already holds the first shader; its entry wins over the published one.
	FSerializedShaderArchive Target;
	int32 CurrentIndex = INDEX_NONE;
	Target.FindOrAddShader(Hash(10), CurrentIndex);
	Target.ShaderEntries[CurrentIndex].Size = 9;
	Target.ShaderEntries[CurrentIndex].SetUncompressedSize(9);
	Target.ShaderEntries[CurrentIndex].SetFrequency(SF_Vertex);

	TArray<TPair<int32, int32>> Installed;
	const auto Previous = ShaderCodeArchive::ECookShaderLibrarySource::PreviousIncremental;
	const int32 FirstMap = MergePreviousShaderMapMetadata(Target, Source, 0, Previous, Installed, nullptr);
	CHECK(FirstMap == 0);
	REQUIRE(Installed.Num() == 1);
	// The source shader of the first semantic slot is installed after the current shader.
	CHECK(Installed[0].Key == 2);
	CHECK(Installed[0].Value == 1);
	CHECK(Target.ShaderEntries[0].Size == uint32(9));
	CHECK(Target.GetShaderPipelineUsage(0) == EShaderPipelineUsageFlags::SupportsNullPixelShader);
	CHECK(Target.ShaderIndices[0] == uint32(1));
	CHECK(Target.ShaderIndices[1] == uint32(0));

	// Merging a map that is already there installs nothing but still merges newly contributed pipeline usage.
	Source.AddShaderPipelineUsage(2, EShaderPipelineUsageFlags::SupportsNullPixelShader);
	const int32 DuplicateMap = MergePreviousShaderMapMetadata(Target, Source, 0, Previous, Installed, nullptr);
	CHECK(DuplicateMap == FirstMap);
	CHECK(Installed.Num() == 0);
	CHECK(Target.GetShaderPipelineUsage(1) == EShaderPipelineUsageFlags::SupportsNullPixelShader);

	// The second map shares the current shader and installs only the shader it adds.
	const int32 SecondMap = MergePreviousShaderMapMetadata(Target, Source, 1, Previous, Installed, nullptr);
	CHECK(SecondMap == 1);
	CHECK(Target.GetNumShaders() == 3);
	REQUIRE(Installed.Num() == 1);
	CHECK(Installed[0].Key == 1);
	CHECK(Installed[0].Value == 2);
	CHECK(Target.ShaderIndices[2] == uint32(0));
	CHECK(Target.GetShaderPipelineUsage(2) == EShaderPipelineUsageFlags::SupportsNullPixelShader);
	CHECK(Target.GetShaderMapAssetAssociations().FindShaderMap(Hash(200)) != nullptr);
	CHECK(Target.GetShaderMapAssetAssociations().FindShaderMap(Hash(201)) != nullptr);
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
