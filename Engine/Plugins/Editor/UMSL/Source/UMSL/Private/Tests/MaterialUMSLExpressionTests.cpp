// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "MaterialCache/MaterialCacheVirtualTextureTag.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionUMSL.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/Translation/MaterialTranslationTesting.h"
#include "Materials/UMSLCompiler.h"
#include "Textures/TextureSamplerType.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

// Tests of the UMSL material expression besides its language (see MaterialUMSLTests.cpp): its inputs, the names it
// declares, and its parameters as material instances see them.
namespace UE::MaterialUMSLTests
{
	using namespace UE::MaterialTranslationTests;
	using FParameter = FMaterialExpressionUMSLParameter;
	using EParameterType = EMaterialExpressionUMSLParameterType;

	// A material whose emissive color is the output of a new UMSL expression.
	static UMaterialExpressionUMSL* AddUMSL(UMaterial& Material, const TCHAR* Code)
	{
		UMaterialExpressionUMSL* UMSL = AddExpression<UMaterialExpressionUMSL>(Material);
		UMSL->UpdateMaterialExpressionGuid(true, false);
		UMSL->Code = Code;
		Material.GetEditorOnlyData()->EmissiveColor.Connect(0, UMSL);
		return UMSL;
	}

	static FParameter MakeParameter(const TCHAR* Name, EParameterType Type, FName Group = NAME_None)
	{
		FParameter Parameter;
		Parameter.Name = Name;
		Parameter.Id = FGuid::NewGuid();
		Parameter.Type = Type;
		Parameter.Group = Group;
		return Parameter;
	}

	// A scalar parameter of the enumeration of the sampler types, which the code reads as the enum EnumerationName.
	static FParameter MakeEnumeration(const TCHAR* Name, const TCHAR* EnumerationName)
	{
		FParameter Parameter = MakeParameter(Name, EParameterType::Float);
		Parameter.ControlType = EMaterialScalarParameterControlType::Enumeration;
		Parameter.Enumeration = StaticEnum<EMaterialSamplerType>();
		Parameter.EnumerationName = EnumerationName;
		return Parameter;
	}

	static FMaterialExpressionUMSLInput MakeInput(const TCHAR* Name)
	{
		FMaterialExpressionUMSLInput Input;
		Input.Name = Name;
		return Input;
	}

	// The names of the parameters of UMSL, in order, separated by spaces.
	static FString GetParameterNames(const UMaterialExpressionUMSL& UMSL)
	{
		return FString::JoinBy(UMSL.Parameters, TEXT(" "), [](const FParameter& Parameter) { return Parameter.Name.ToString(); });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialUMSLInputsTest,
	"System.Engine.Materials.UMSL.Inputs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialUMSLInputsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialUMSLTests;

	// An input declared of a bool vector type, which has no material value type, is read as it.
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);
		UMaterialExpressionUMSL* UMSL = AddUMSL(*Material, TEXT("out = float3(Flags) * 0.5;"));
		UMaterialExpressionConstant3Vector* Constant = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
		Constant->Constant = FLinearColor(1.0f, 0.0f, 2.0f);
		FMaterialExpressionUMSLInput& Flags = UMSL->Inputs.Add_GetRef(MakeInput(TEXT("Flags")));
		Flags.Type = EMaterialExpressionUMSLType::Bool3;
		Flags.Input.Connect(0, Constant);
		Material->UpdateCachedExpressionData();
		UTEST_TRUE(TEXT("A bool3 input translates"), FTranslation().TranslateOrError(*this, *Material));
	}

	// The names of the inputs, the parameters, their enums and the material cache tags share one namespace, with the
	// keywords and the types of the language.
	TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);
	UMaterialExpressionUMSL* UMSL = AddUMSL(*Material, TEXT("1.0"));
	UMSL->Inputs.Add(MakeInput(TEXT("A")));
	UMSL->Inputs.Add(MakeInput(TEXT("B")));
	UMSL->Parameters.Add(MakeParameter(TEXT("Scale"), EParameterType::Float));
	UMSL->Parameters.Add(MakeEnumeration(TEXT("Weather"), TEXT("EWeather")));
	UMSL->MaterialCacheTags.AddDefaulted_GetRef().Name = TEXT("Surface");

	UTEST_TRUE(TEXT("An input may have no name"), UMSL->ValidateInput(FMaterialExpressionUMSLInput()).IsEmpty());
	UTEST_TRUE(TEXT("An input is named by an identifier"), UMSL->ValidateInput(MakeInput(TEXT("Mask_2"))).IsEmpty());
	UTEST_TRUE(TEXT("An input replaces the one of its name"), UMSL->ValidateInput(MakeInput(TEXT("A")), 0).IsEmpty());
	for (const TCHAR* Name : { TEXT("if"), TEXT("float3"), TEXT("sin"), TEXT("Surface"), TEXT("surface"), TEXT("Scale"), TEXT("EWeather"), TEXT("B"), TEXT("2nd"), TEXT("Base Color") })
	{
		UTEST_FALSE(*FString::Printf(TEXT("An input can't be named '%s'"), Name), UMSL->ValidateInput(MakeInput(Name)).IsEmpty());
	}
	const FString AggregateTypeName = FUMSLCompiler::GetAggregateTypeName(UMaterialExpressionUMSL::GetCodeAggregates()[0]->GetFName());
	UTEST_FALSE(TEXT("An input can't be named like a type of the code"), UMSL->ValidateInput(MakeInput(*AggregateTypeName)).IsEmpty());
	UTEST_FALSE(TEXT("A parameter can't be named like the enum of another"), UMSL->ValidateParameter(MakeParameter(TEXT("EWeather"), EParameterType::Float)).IsEmpty());
	FMaterialExpressionUMSLMaterialCacheTag EnumNamedTag;
	EnumNamedTag.Name = TEXT("EWeather");
	UTEST_FALSE(TEXT("A tag can't be named like the enum of a parameter"), UMSL->ValidateMaterialCacheTag(EnumNamedTag).IsEmpty());

	// The enums of two parameters differ by more than case, or are the same enum of the same enumeration.
	FParameter OtherWeather = MakeEnumeration(TEXT("OtherWeather"), TEXT("EWeather"));
	UTEST_TRUE(*FString::Printf(TEXT("Parameters share an enum (%s)"), *UMSL->ValidateParameter(OtherWeather)), UMSL->ValidateParameter(OtherWeather).IsEmpty());
	OtherWeather.EnumerationName = TEXT("eweather");
	UTEST_FALSE(TEXT("Enums can't differ only by case"), UMSL->ValidateParameter(OtherWeather).IsEmpty());

	// Removing an input keeps the others.
	UMSL->RemoveInput(0);
	UTEST_TRUE(TEXT("The input is removed"), UMSL->Inputs.Num() == 1 && UMSL->Inputs[0].Name == TEXT("B"));
	UMSL->RemoveInput(5);
	UTEST_EQUAL(TEXT("Removing an input out of range does nothing"), UMSL->Inputs.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialUMSLParametersTest,
	"System.Engine.Materials.UMSL.Parameters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialUMSLParametersTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialUMSLTests;

	TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);
	UMaterialExpressionUMSL* UMSL = AddUMSL(*Material, TEXT("1.0"));

	// A parameter without an id, e.g. saved before parameters had one, is identified by its name.
	{
		FParameter First = MakeParameter(TEXT("First"), EParameterType::Float);
		FParameter Second = MakeParameter(TEXT("Second"), EParameterType::Float);
		First.Id.Invalidate();
		Second.Id.Invalidate();
		UTEST_TRUE(TEXT("A parameter without an id has a GUID"), UMSL->GetParameterGuid(First).IsValid());
		UTEST_TRUE(TEXT("Parameters without an id have their own GUIDs"), UMSL->GetParameterGuid(First) != UMSL->GetParameterGuid(Second));
		FParameter SameName = First;
		SameName.Name = TEXT("FIRST");
		UTEST_TRUE(TEXT("Names differing by case are the same name"), UMSL->GetParameterGuid(First) == UMSL->GetParameterGuid(SameName));

		// Renamed through an edit, it keeps its GUID, like one with an id.
		UMSL->Parameters = { First };
		FParameter Renamed = First;
		Renamed.Name = TEXT("Renamed");
		const FParameter Completed = UMSL->CompleteParameter(Renamed, 0);
		UTEST_TRUE(TEXT("A renamed parameter gets an id"), Completed.Id.IsValid());
		UTEST_TRUE(TEXT("A renamed parameter keeps its GUID"), UMSL->GetParameterGuid(Completed) == UMSL->GetParameterGuid(First));
		UTEST_TRUE(TEXT("A new parameter gets a new id"), UMSL->CompleteParameter(First).Id.IsValid() && UMSL->GetParameterGuid(UMSL->CompleteParameter(First)) != UMSL->GetParameterGuid(First));
	}

	// A copy of the expression keeps the ids of its parameters, which get other GUIDs once it has its own GUID.
	{
		UMSL->Parameters = { MakeParameter(TEXT("Scale"), EParameterType::Float) };
		UMaterialExpressionUMSL* Copy = DuplicateObject<UMaterialExpressionUMSL>(UMSL, Material.Get());
		UTEST_TRUE(TEXT("A copy keeps the ids of the parameters"), Copy->Parameters.Num() == 1 && Copy->Parameters[0].Id == UMSL->Parameters[0].Id);
		UTEST_TRUE(TEXT("The same expression gives the same GUID"), Copy->GetParameterGuid(Copy->Parameters[0]) == UMSL->GetParameterGuid(UMSL->Parameters[0]));
		Copy->UpdateMaterialExpressionGuid(true, false);
		UTEST_TRUE(TEXT("A pasted copy gives its parameters other GUIDs"), Copy->GetParameterGuid(Copy->Parameters[0]) != UMSL->GetParameterGuid(UMSL->Parameters[0]));
	}

	// A parameter is completed the same whatever it replaces: a sampler type that doesn't suit the texture is replaced by
	// the one of the texture.
	{
		const EMaterialSamplerType SuitedSamplerType = UE::Textures::GetSamplerTypeForTexture(GEngine->DefaultTexture);
		const EMaterialSamplerType OtherSamplerType = SuitedSamplerType == SAMPLERTYPE_Normal ? SAMPLERTYPE_Color : SAMPLERTYPE_Normal;
		FParameter Texture = MakeParameter(TEXT("Texture"), EParameterType::Texture2D);
		Texture.ObjectValue = GEngine->DefaultTexture;
		Texture.SamplerType = OtherSamplerType;
		UMSL->Parameters = { Texture };
		UTEST_EQUAL(TEXT("A sampler type that doesn't suit the texture is replaced"), (int32)UMSL->CompleteParameter(Texture).SamplerType, (int32)SuitedSamplerType);
		UTEST_EQUAL(TEXT("Also when the texture didn't change"), (int32)UMSL->CompleteParameter(Texture, 0).SamplerType, (int32)SuitedSamplerType);
	}

	// Material instances and functions set the values of the parameters: a texture of the type, and a group, which the
	// parameter joins.
	{
		FParameter Texture = MakeParameter(TEXT("Texture"), EParameterType::Texture2D);
		Texture.ObjectValue = GEngine->DefaultTexture;
		UMSL->Parameters = { MakeParameter(TEXT("A"), EParameterType::Float, TEXT("G")), MakeParameter(TEXT("B"), EParameterType::Float), MakeParameter(TEXT("C"), EParameterType::Float), Texture };

		TStrongObjectPtr<UTextureCube> Cube(NewObject<UTextureCube>(GetTransientPackage(), NAME_None, RF_Transient));
		FMaterialParameterMetadata Meta;
		Meta.Value = static_cast<UTexture*>(Cube.Get());
		UTEST_FALSE(TEXT("A Texture2D parameter doesn't take a cube texture"), UMSL->SetParameterValue(TEXT("Texture"), Meta, EMaterialExpressionSetParameterValueFlags::None));
		UTEST_TRUE(TEXT("The texture is kept"), UMSL->Parameters[3].ObjectValue.Get() == GEngine->DefaultTexture.Get());

		Meta.Value = 2.0f;
		Meta.Group = TEXT("G");
		UTEST_TRUE(TEXT("A scalar takes a scalar and a group"), UMSL->SetParameterValue(TEXT("C"), Meta, EMaterialExpressionSetParameterValueFlags::AssignGroupAndSortPriority));
		UTEST_EQUAL(TEXT("The parameters of a group stay contiguous"), GetParameterNames(*UMSL), FString(TEXT("A C B Texture")));
	}

	// What the translation bakes of the assets of the parameters is in the hash that recompiles the material: the entries
	// of the enumerations the code reads as enums. Nothing to bake is no hash.
	{
		UMSL->Parameters = { MakeParameter(TEXT("Weather"), EParameterType::Float) };
		UTEST_TRUE(TEXT("Parameters without assets have no hash"), UMSL->GetTexturesForceMaterialRecompileHash() == 0);
		FParameter& Weather = UMSL->Parameters[0];
		Weather.ControlType = EMaterialScalarParameterControlType::Enumeration;
		Weather.Enumeration = StaticEnum<EMaterialSamplerType>();
		const uint64 SamplerTypeHash = UMSL->GetTexturesForceMaterialRecompileHash();
		UTEST_TRUE(TEXT("The entries of an enumeration are hashed"), SamplerTypeHash != 0);
		Weather.Enumeration = StaticEnum<EMaterialScalarParameterControlType>();
		UTEST_TRUE(TEXT("Other entries are another hash"), UMSL->GetTexturesForceMaterialRecompileHash() != SamplerTypeHash && UMSL->GetTexturesForceMaterialRecompileHash() != 0);
		Weather.ControlType = EMaterialScalarParameterControlType::Numeric;
		UTEST_TRUE(TEXT("An enumeration the code doesn't read isn't hashed"), UMSL->GetTexturesForceMaterialRecompileHash() == 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
