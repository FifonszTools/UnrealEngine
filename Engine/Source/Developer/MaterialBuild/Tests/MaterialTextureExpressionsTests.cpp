// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The texture coordinate and texture sample expressions, which a cooker without Engine loads and translates.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "MaterialBuildTestEngineHost.h"
#include "MaterialParameterExpressionTestTypes.h"
#include "MaterialTranslationTestHelpers.h"
#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/MaterialExpressionTextureBase.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Misc/ScopeExit.h"
#include "TestHarness.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	TStrongObjectPtr<UTexture2D> NewColorTexture()
	{
		TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
		Texture->SRGB = true;
		return Texture;
	}

	UMaterialExpressionTextureSample* AddSample(UMaterial& Material, UTexture* Texture)
	{
		UMaterialExpressionTextureSample* Sample = AddExpression<UMaterialExpressionTextureSample>(Material);
		Sample->Texture = Texture;
		Sample->SamplerType = SAMPLERTYPE_Color;
		return Sample;
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::TextureExpressions::The classes keep their Engine paths", "[MaterialBuild][TextureExpressions]")
{
	CHECK(UMaterialExpressionTextureBase::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTextureBase"));
	CHECK(UMaterialExpressionTextureSample::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTextureSample"));
	CHECK(UMaterialExpressionTextureCoordinate::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTextureCoordinate"));
	CHECK(UMaterialExpressionTextureSampleParameter::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTextureSampleParameter"));
}

TEST_CASE("MaterialBuild::TextureExpressions::A texture parameter is named after its parameter and sets only its own value", "[MaterialBuild][TextureExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialBuildTestTextureParameter* Parameter = AddExpression<UMaterialBuildTestTextureParameter>(*Material);
	Parameter->ParameterName = TEXT("Albedo");

	CHECK(Parameter->bIsParameterExpression);
	TArray<FString> Captions;
	Parameter->GetCaption(Captions);
	CHECK(Captions == TArray<FString>{ TEXT("Texture Param"), TEXT("'Albedo'") });
	CHECK(Parameter->GetEditableName() == TEXT("Albedo"));
	CHECK(Parameter->MatchesSearchQuery(TEXT("lbe")));
	Parameter->SetEditableName(TEXT("Detail"));
	CHECK(Parameter->ParameterName == FName(TEXT("Detail")));

	const TStrongObjectPtr<UTexture2D> Texture = NewColorTexture();
	CHECK_FALSE(Parameter->SetParameterValue(TEXT("Other"), Texture.Get(), EMaterialExpressionSetParameterValueFlags::None));
	CHECK(Parameter->Texture == nullptr);
	CHECK(Parameter->SetParameterValue(TEXT("Detail"), Texture.Get(), EMaterialExpressionSetParameterValueFlags::None));
	CHECK(Parameter->Texture == Texture.Get());

	// The base class takes no texture, and has no default texture to set.
	FString Message;
	CHECK_FALSE(Parameter->UMaterialExpressionTextureSampleParameter::TextureIsValid(Texture.Get(), Message));
	CHECK(Message == TEXT("Invalid texture type"));
	Parameter->Texture = nullptr;
	Parameter->SetDefaultTexture();
	CHECK(Parameter->Texture == nullptr);
}

TEST_CASE("MaterialBuild::TextureExpressions::A texture parameter reads its texture from the material's parameters", "[MaterialBuild][TextureExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;
	const TStrongObjectPtr<UTexture2D> Texture = NewColorTexture();

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialBuildTestTextureParameter* Parameter = AddExpression<UMaterialBuildTestTextureParameter>(*Material);
	Parameter->ParameterName = TEXT("Albedo");
	Parameter->Texture = Texture.Get();
	Parameter->SamplerType = SAMPLERTYPE_Color;
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Parameter);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	INFO(Translation.MaterialSource);
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.MaterialSource.Contains(TEXT("Texture2DSampleBias(__Material_UB__.Texture2D_0, __Material_UB__.Texture2D_0Sampler, _0, View.MaterialTextureMipBias)")));
	const auto& Entries = Translation.UniformTable.TextureParameters[(uint32)EMaterialTextureParameterType::Standard2D];
	REQUIRE(Entries.Num() == 1);
	CHECK(Entries[0].ParameterInfo.GetName() == FName(TEXT("Albedo")));

	// A connected coordinate replaces the constant channel.
	UMaterialExpressionTextureCoordinate* Coordinate = AddExpression<UMaterialExpressionTextureCoordinate>(*Material);
	Coordinate->CoordinateIndex = 2;
	Parameter->Coordinates.Connect(0, Coordinate);
	const FTranslation Connected = Translate(*Material);
	INFO(Connected.AllErrors());
	REQUIRE(Connected.bSucceeded);
	// The material template reads channel 2 elsewhere, so the sample shows as more reads of it: the coordinates and, for the
	// manipulated coordinates of a parameter, their derivatives.
	auto CountChannel2Reads = [](const FString& Source)
	{
		int32 Count = 0;
		for (int32 Index = Source.Find(TEXT("Parameters.TexCoords[2]")); Index != INDEX_NONE; Index = Source.Find(TEXT("Parameters.TexCoords[2]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
		{
			++Count;
		}
		return Count;
	};
	CHECK(CountChannel2Reads(Connected.MaterialSource) > CountChannel2Reads(Translation.MaterialSource));

	// A texture the subclass rejects fails with the subclass's message.
	const TStrongObjectPtr<UTextureCube> Cube(NewObject<UTextureCube>(GetTransientPackage(), NAME_None, RF_Transient));
	Parameter->Texture = Cube.Get();
	const FTranslation Mismatched = Translate(*Material);
	CHECK_FALSE(Mismatched.bSucceeded);
	INFO(Mismatched.AllErrors());
	CHECK(Mismatched.HasError(TEXT("Test parameter requires Texture2D")));
}

TEST_CASE("MaterialBuild::TextureExpressions::A legacy sampler type follows the texture's compression settings and sRGB flag", "[MaterialBuild][TextureExpressions]")
{
	struct FCase
	{
		TextureCompressionSettings Compression;
		bool bSRGB;
		EMaterialSamplerType Expected;
	};
	// The default case stands for every compression setting the fixup has no case for, the virtual ones included.
	const FCase Cases[] = {
		{ TC_Normalmap, true, SAMPLERTYPE_Normal },
		{ TC_Normalmap, false, SAMPLERTYPE_Normal },
		{ TC_Grayscale, true, SAMPLERTYPE_Grayscale },
		{ TC_Grayscale, false, SAMPLERTYPE_LinearGrayscale },
		{ TC_Masks, true, SAMPLERTYPE_Masks },
		{ TC_Masks, false, SAMPLERTYPE_Masks },
		{ TC_Alpha, true, SAMPLERTYPE_Alpha },
		{ TC_Alpha, false, SAMPLERTYPE_Alpha },
		{ TC_Default, true, SAMPLERTYPE_Color },
		{ TC_Default, false, SAMPLERTYPE_LinearColor },
		{ TC_HDR, false, SAMPLERTYPE_LinearColor },
	};

	const TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
	const TStrongObjectPtr<UMaterialExpressionTextureSample> Sample(NewObject<UMaterialExpressionTextureSample>(GetTransientPackage(), NAME_None, RF_Transient));
	for (const FCase& Case : Cases)
	{
		Texture->CompressionSettings = Case.Compression;
		Texture->SRGB = Case.bSRGB;
		Sample->Texture = Texture.Get();
		Sample->SamplerType = SAMPLERTYPE_External;
		Sample->FixLegacySamplerType();
		INFO("Compression " << int32(Case.Compression) << ", sRGB " << Case.bSRGB);
		CHECK(Sample->SamplerType == Case.Expected);
	}

	// With no texture the sampler type stays.
	Sample->Texture = nullptr;
	Sample->SamplerType = SAMPLERTYPE_External;
	Sample->FixLegacySamplerType();
	CHECK(Sample->SamplerType == SAMPLERTYPE_External);
}

TEST_CASE("MaterialBuild::TextureExpressions::A texture coordinate reads its channel, tiled", "[MaterialBuild][TextureExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionTextureCoordinate* Coordinate = AddExpression<UMaterialExpressionTextureCoordinate>(*Material);
	Coordinate->CoordinateIndex = 1;
	Material->GetEditorOnlyData()->Normal.Connect(0, Coordinate);

	const FTranslation Plain = Translate(*Material);
	INFO(Plain.AllErrors());
	REQUIRE(Plain.bSucceeded);
	CHECK(Plain.MaterialSource.Contains(TEXT("= (Parameters.TexCoords[1]);")));
	CHECK(!Plain.MaterialSource.Contains(TEXT("= (Parameters.TexCoords[0]);")));

	// Different U and V tiling multiply by both, as a vector.
	Coordinate->UTiling = 2.f;
	Coordinate->VTiling = 3.f;
	const FTranslation Tiled = Translate(*Material);
	REQUIRE(Tiled.bSucceeded);
	CHECK(Tiled.MaterialSource.Contains(TEXT("Parameters.TexCoords[1]")));
	CHECK(Tiled.MaterialSource.Contains(TEXT("float2(2.0000000f, 3.0000000f)")));
}

TEST_CASE("MaterialBuild::TextureExpressions::Unmirroring a texture coordinate reads the mirroring sign", "[MaterialBuild][TextureExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionTextureCoordinate* Coordinate = AddExpression<UMaterialExpressionTextureCoordinate>(*Material);
	Material->GetEditorOnlyData()->Normal.Connect(0, Coordinate);

	const FTranslation Plain = Translate(*Material);
	REQUIRE(Plain.bSucceeded);
	CHECK(!Plain.MaterialSource.Contains(TEXT("(Parameters.UnMirrored * 0.50000000f)")));

	Coordinate->UnMirrorU = true;
	const FTranslation UnMirrored = Translate(*Material);
	INFO(UnMirrored.AllErrors());
	REQUIRE(UnMirrored.bSucceeded);
	// U is scaled by half the sign and offset by a half; V is left alone.
	CHECK(UnMirrored.MaterialSource.Contains(TEXT("(Parameters.UnMirrored * 0.50000000f)")));
	CHECK(UnMirrored.MaterialSource.Contains(TEXT("(_0.x * _1)")));
	CHECK(!UnMirrored.MaterialSource.Contains(TEXT("(_0.y * _1)")));
}

TEST_CASE("MaterialBuild::TextureExpressions::A texture sample reads its texture at its coordinates", "[MaterialBuild][TextureExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;
	const TStrongObjectPtr<UTexture2D> Texture = NewColorTexture();

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionTextureSample* Sample = AddSample(*Material, Texture.Get());
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Sample);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	// The texture is a uniform of the material, read with the view's mip bias at the constant UV channel.
	CHECK(Translation.MaterialSource.Contains(TEXT("_0 = Parameters.TexCoords[0];")));
	CHECK(Translation.MaterialSource.Contains(TEXT("Texture2DSampleBias(__Material_UB__.Texture2D_0, __Material_UB__.Texture2D_0Sampler, _0, View.MaterialTextureMipBias)")));
	CHECK(Translation.MaterialSource.Contains(TEXT("_2 = _1.xyz;")));
	CHECK(Translation.MaterialSource.Contains(TEXT("PixelMaterialInputs.BaseColor = _2;")));

	// A connected coordinate replaces the constant channel.
	UMaterialExpressionTextureCoordinate* Coordinate = AddExpression<UMaterialExpressionTextureCoordinate>(*Material);
	Coordinate->CoordinateIndex = 2;
	Sample->Coordinates.Connect(0, Coordinate);
	const FTranslation Connected = Translate(*Material);
	INFO(Connected.AllErrors());
	REQUIRE(Connected.bSucceeded);
	CHECK(Connected.MaterialSource.Contains(TEXT("_0 = (Parameters.TexCoords[2]);")));
	CHECK(!Connected.MaterialSource.Contains(TEXT("_0 = Parameters.TexCoords[0];")));
}

TEST_CASE("MaterialBuild::TextureExpressions::A texture sample without a texture fails", "[MaterialBuild][TextureExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->BaseColor.Connect(0, AddSample(*Material, nullptr));

	const FTranslation Translation = Translate(*Material);
	CHECK_FALSE(Translation.bSucceeded);
	INFO(Translation.AllErrors());
	CHECK(Translation.HasError(TEXT("No texture specified for this expression.")));
}

TEST_CASE("MaterialBuild::TextureExpressions::A texture sample reads the mip level it is given", "[MaterialBuild][TextureExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;
	const TStrongObjectPtr<UTexture2D> Texture = NewColorTexture();

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionTextureSample* Sample = AddSample(*Material, Texture.Get());
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Sample);

	const FTranslation Default = Translate(*Material);
	REQUIRE(Default.bSucceeded);

	Sample->MipValueMode = TMVM_MipLevel;
	Sample->ConstMipValue = 7;
	const FTranslation MipLevel = Translate(*Material);
	INFO(MipLevel.AllErrors());
	REQUIRE(MipLevel.bSucceeded);
	// The level is the constant plus the view's mip bias, which the sample applies by default.
	CHECK(MipLevel.MaterialSource.Contains(TEXT("_1 = (7.0000000f + View.MaterialTextureMipBias);")));
	CHECK(MipLevel.MaterialSource.Contains(TEXT("Texture2DSampleLevel(__Material_UB__.Texture2D_0, __Material_UB__.Texture2D_0Sampler, _0, _1)")));
	CHECK(!MipLevel.MaterialSource.Contains(TEXT("Texture2DSampleBias(")));
	CHECK(Default.MaterialSource.Contains(TEXT("Texture2DSampleBias(__Material_UB__.Texture2D_0, __Material_UB__.Texture2D_0Sampler, _0, View.MaterialTextureMipBias)")));
	CHECK(!Default.MaterialSource.Contains(TEXT("7.0000000f")));
}

TEST_CASE("MaterialBuild::TextureExpressions::A normal sampler unpacks its normal map", "[MaterialBuild][TextureExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;
	const TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
	Texture->SRGB = false;
	Texture->CompressionSettings = TC_Normalmap;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionTextureSample* Sample = AddSample(*Material, Texture.Get());
	Sample->SamplerType = SAMPLERTYPE_Normal;
	Material->GetEditorOnlyData()->Normal.Connect(0, Sample);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	INFO(Translation.MaterialSource);
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.MaterialSource.Contains(TEXT("UnpackNormalMap(")));

	// A color sampler on a normal map is an error.
	Sample->SamplerType = SAMPLERTYPE_Color;
	const FTranslation Mismatched = Translate(*Material);
	CHECK_FALSE(Mismatched.bSucceeded);
}

// Only one texture expression of a material is its mesh paint default: setting it on one clears it on the others, and the
// engine host tells the user.
TEST_CASE("MaterialBuild::TextureExpressions::A new mesh paint default clears the previous one", "[MaterialBuild][TextureExpressions]")
{
	FRecordingHost Recording;
	SetEngineHost(&Recording);
	ON_SCOPE_EXIT { SetEngineHost(nullptr); };

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionTextureSample* Previous = AddSample(*Material, nullptr);
	UMaterialExpressionTextureSample* Other = AddSample(*Material, nullptr);
	UMaterialExpressionTextureSample* Next = AddSample(*Material, nullptr);
	Previous->IsDefaultMeshpaintTexture = true;
	Next->IsDefaultMeshpaintTexture = true;

	FProperty* Property = FindFProperty<FProperty>(UMaterialExpressionTextureBase::StaticClass(), GET_MEMBER_NAME_CHECKED(UMaterialExpressionTextureBase, IsDefaultMeshpaintTexture));
	REQUIRE(Property);
	FPropertyChangedEvent Event(Property);
	Next->PostEditChangeProperty(Event);

	CHECK(Next->IsDefaultMeshpaintTexture);
	CHECK_FALSE(Previous->IsDefaultMeshpaintTexture);
	CHECK_FALSE(Other->IsDefaultMeshpaintTexture);
	CHECK(Recording.ClearedMeshPaintDefaults == TArray<const UMaterialExpressionTextureBase*>{ Previous });

	// Clearing the flag clears no other expression.
	Previous->IsDefaultMeshpaintTexture = true;
	Next->IsDefaultMeshpaintTexture = false;
	Next->PostEditChangeProperty(Event);
	CHECK(Previous->IsDefaultMeshpaintTexture);
	CHECK(Recording.ClearedMeshPaintDefaults.Num() == 1);
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
