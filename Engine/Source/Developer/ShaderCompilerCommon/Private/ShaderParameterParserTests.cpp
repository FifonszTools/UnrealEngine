// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "ShaderCompilerCore.h"
#include "ShaderParameterMetadata.h"
#include "ShaderParameterParser.h"
#include "Tests/TestHarnessAdapter.h"

namespace UE::ShaderParameterParser::Tests
{
	/** Bindless platform setup that reads resources and samplers from two named heaps, so the rewritten source is easy to check. */
	struct FTestPlatformConfiguration : public FShaderParameterParser::FPlatformConfiguration
	{
		FTestPlatformConfiguration()
			: FPlatformConfiguration(FStringView(), EShaderParameterParserConfigurationFlags::SupportsBindless)
		{
		}

		virtual FString GenerateBindlessAccess(EBindlessConversionType BindlessType, FStringView FullTypeString, FStringView ArrayNameOverride, FStringView IndexString) const override
		{
			const TCHAR* HeapString = BindlessType == EBindlessConversionType::Sampler ? TEXT("SamplerHeap") : TEXT("ResourceHeap");
			return FString::Printf(TEXT("(%.*s)%s[%.*s]"), FullTypeString.Len(), FullTypeString.GetData(), HeapString, IndexString.Len(), IndexString.GetData());
		}
	};

	static const TCHAR* TestShaderSource =
		TEXT("Texture2D MyTexture;\n")
		TEXT("RWBuffer<float> MyBuffer;\n")
		TEXT("SamplerState MySampler;\n")
		TEXT("Texture2D MyFixedTexture : register(t0);\n")
		TEXT("float MyScale;\n")
		TEXT("float4 MainPS(float2 UV : TEXCOORD0) : SV_Target0\n")
		TEXT("{\n")
		TEXT("\treturn (MyTexture.Sample(MySampler, UV) + MyBuffer[0] + MyFixedTexture.Sample(MySampler, UV)) * MyScale;\n")
		TEXT("}\n");
}

TEST_CASE_NAMED(FShaderParameterParserBindlessTest, "Shaders::ShaderParameterParser::Bindless", "[EditorContext][EngineFilter]")
{
	using namespace UE::ShaderParameterParser::Tests;

	SECTION("Bindless prefixes match the names RenderCore writes into uniform buffer declarations")
	{
		const EShaderParameterType Types[] = { EShaderParameterType::BindlessSRV, EShaderParameterType::BindlessUAV, EShaderParameterType::BindlessSampler, EShaderParameterType::DescriptorRange };
		const TCHAR* Prefixes[] = { UE::ShaderParameters::BindlessSRVPrefix, UE::ShaderParameters::BindlessUAVPrefix, UE::ShaderParameters::BindlessSamplerPrefix, UE::ShaderParameters::DescriptorRangePrefix };

		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Types); ++Index)
		{
			CHECK(FShaderParameterParser::GetBindlessParameterPrefix(Types[Index]) == FStringView(Prefixes[Index]));

			FString Name = FString(Prefixes[Index]) + TEXT("MyParam");
			CHECK(FShaderParameterParser::ParseAndRemoveBindlessParameterPrefix(Name) == Types[Index]);
			CHECK(Name.Equals(TEXT("MyParam"), ESearchCase::CaseSensitive));
		}

		FString LooseName(TEXT("MyParam"));
		CHECK(FShaderParameterParser::ParseAndRemoveBindlessParameterPrefix(LooseName) == EShaderParameterType::LooseData);
		CHECK(LooseName.Equals(TEXT("MyParam"), ESearchCase::CaseSensitive));
	}

	SECTION("With bindless enabled, global resources and samplers become an index and a heap getter")
	{
		FTestPlatformConfiguration PlatformConfiguration;
		FShaderParameterParser Parser(PlatformConfiguration);

		FShaderCompilerInput Input;
		Input.bBindlessEnabled = true;

		FString Source(TestShaderSource);
		TArray<FShaderCompilerError> Errors;
		REQUIRE(Parser.ParseAndModify(Input, Errors, Source));
		CHECK(Errors.IsEmpty());
		CHECK(Parser.DidModifyShader());

		CHECK(Parser.FindParameterInfos(TEXT("MyTexture")).BindlessConversionType == EBindlessConversionType::SRV);
		CHECK(Parser.FindParameterInfos(TEXT("MyBuffer")).BindlessConversionType == EBindlessConversionType::UAV);
		CHECK(Parser.FindParameterInfos(TEXT("MySampler")).BindlessConversionType == EBindlessConversionType::Sampler);
		CHECK(Parser.FindParameterInfos(TEXT("MyScale")).BindlessConversionType == EBindlessConversionType::None);

		CHECK(Source.Contains(TEXT("uint BindlessSRV_MyTexture;"), ESearchCase::CaseSensitive));
		CHECK(Source.Contains(TEXT("uint BindlessUAV_MyBuffer;"), ESearchCase::CaseSensitive));
		CHECK(Source.Contains(TEXT("uint BindlessSampler_MySampler;"), ESearchCase::CaseSensitive));
		CHECK(Source.Contains(TEXT("SafeTypeMyTexture GetBindlessSRVMyTexture() { return (SafeTypeMyTexture)ResourceHeap[BindlessSRV_MyTexture]; }"), ESearchCase::CaseSensitive));
		CHECK(Source.Contains(TEXT("static const SafeTypeMyBuffer MyBuffer = GetBindlessUAVMyBuffer();"), ESearchCase::CaseSensitive));
		CHECK(Source.Contains(TEXT("(SafeTypeMySampler)SamplerHeap[BindlessSampler_MySampler]"), ESearchCase::CaseSensitive));

		// A resource with an explicit register keeps its binding, and loose data and function bodies are left alone.
		CHECK(Parser.FindParameterInfos(TEXT("MyFixedTexture")).BindlessConversionType == EBindlessConversionType::None);
		CHECK(Source.Contains(TEXT("Texture2D MyFixedTexture : register(t0);"), ESearchCase::CaseSensitive));
		CHECK(Source.Contains(TEXT("float MyScale;"), ESearchCase::CaseSensitive));
		CHECK(Source.Contains(TEXT("\treturn (MyTexture.Sample(MySampler, UV) + MyBuffer[0] + MyFixedTexture.Sample(MySampler, UV)) * MyScale;\n"), ESearchCase::CaseSensitive));
	}

	SECTION("Without bindless or root parameters the source is not touched")
	{
		FTestPlatformConfiguration PlatformConfiguration;
		FShaderParameterParser Parser(PlatformConfiguration);

		FShaderCompilerInput Input;
		Input.bBindlessEnabled = false;

		FString Source(TestShaderSource);
		TArray<FShaderCompilerError> Errors;
		REQUIRE(Parser.ParseAndModify(Input, Errors, Source));
		CHECK(Errors.IsEmpty());
		CHECK(!Parser.DidModifyShader());
		CHECK(Source.Equals(TestShaderSource, ESearchCase::CaseSensitive));
	}
}

#endif // WITH_LOW_LEVEL_TESTS
