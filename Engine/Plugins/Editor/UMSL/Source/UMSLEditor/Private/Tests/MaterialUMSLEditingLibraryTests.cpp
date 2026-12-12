// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "MaterialUMSLEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionUMSL.h"
#include "Materials/Translation/MaterialTranslationTesting.h"
#include "Textures/TextureSamplerType.h"
#include "UObject/StrongObjectPtr.h"

// Tests of the edits of UMSL expressions (see UMaterialUMSLEditingLibrary), on an expression of a material no
// editor shows. The edits that fail are made through UE::MaterialUMSLEditing, which returns their error instead of
// raising it.
namespace UE::MaterialUMSLEditingLibraryTests
{
	using namespace UE::MaterialTranslationTests;
	using FParameter = FMaterialExpressionUMSLParameter;
	using EParameterType = EMaterialExpressionUMSLParameterType;

	static FParameter MakeParameter(const TCHAR* Name, EParameterType Type, FName Group = NAME_None)
	{
		FParameter Parameter;
		Parameter.Name = Name;
		Parameter.Type = Type;
		Parameter.Group = Group;
		return Parameter;
	}

	// The names of the parameters of UMSL, in order, separated by spaces.
	static FString GetParameterNames(const UMaterialExpressionUMSL& UMSL)
	{
		return FString::JoinBy(UMSL.Parameters, TEXT(" "), [](const FParameter& Parameter) { return Parameter.Name.ToString(); });
	}

	// Whether Name is Expected in the same case, which FName equality ignores.
	static bool IsNamed(FName Name, const TCHAR* Expected)
	{
		return Name.IsEqual(FName(Expected), ENameCase::CaseSensitive);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialUMSLEditingLibraryTest,
	"System.Engine.Materials.UMSL.EditingLibrary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialUMSLEditingLibraryTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialUMSLEditingLibraryTests;
	namespace Editing = UE::MaterialUMSLEditing;
	using ULibrary = UMaterialUMSLEditingLibrary;

	TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
	UMaterialExpressionUMSL* UMSL = AddExpression<UMaterialExpressionUMSL>(*Material);
	UMSL->UpdateMaterialExpressionGuid(true, false);

	// The code is kept with its lines ended by a line feed, whatever the line terminator of what sets it.
	{
		UTEST_FALSE(TEXT("An edit of no expression fails"), Editing::SetCode(nullptr, TEXT("1.0")).IsEmpty());
		UTEST_TRUE(TEXT("The code is set"), ULibrary::SetCode(UMSL, TEXT("float A = 1.0;\r\nA")));
		UTEST_EQUAL_SENSITIVE(TEXT("Its lines end by a line feed"), ULibrary::GetCode(UMSL), FString(TEXT("float A = 1.0;\nA")));
		UMSL->Code = TEXT("float A = 1.0;\r\nA");
		UTEST_TRUE(TEXT("The same code is no edit"), ULibrary::SetCode(UMSL, TEXT("float A = 1.0;\nA")));
		UTEST_EQUAL_SENSITIVE(TEXT("The same code is kept as it was"), UMSL->Code, FString(TEXT("float A = 1.0;\r\nA")));

		UTEST_TRUE(TEXT("The code is hidden on the node"), ULibrary::SetCodeVisibleOnNode(UMSL, false) && !ULibrary::IsCodeVisibleOnNode(UMSL));
	}

	// Inputs are added, renamed, retyped and removed. Their names are validated.
	{
		UTEST_EQUAL(TEXT("The first input"), ULibrary::AddInput(UMSL, TEXT("A"), EMaterialExpressionUMSLType::Float3), 0);
		UTEST_EQUAL(TEXT("The second input"), ULibrary::AddInput(UMSL, TEXT("B"), EMaterialExpressionUMSLType::Unknown), 1);
		int32 Index = 5;
		UTEST_FALSE(TEXT("Two inputs can't have the same name"), Editing::AddInput(UMSL, TEXT("a"), EMaterialExpressionUMSLType::Unknown, &Index).IsEmpty());
		UTEST_TRUE(TEXT("A failed edit changes nothing"), UMSL->Inputs.Num() == 2 && Index == 5);

		UTEST_TRUE(TEXT("An input is renamed and retyped"), ULibrary::SetInput(UMSL, 1, TEXT("C"), EMaterialExpressionUMSLType::Float2));
		UTEST_TRUE(TEXT("The input has its new name and type"), IsNamed(UMSL->Inputs[1].Name, TEXT("C")) && UMSL->Inputs[1].Type == EMaterialExpressionUMSLType::Float2);
		UTEST_FALSE(TEXT("An input can't take the name of another"), Editing::SetInput(UMSL, 1, TEXT("A"), EMaterialExpressionUMSLType::Float2).IsEmpty());
		UTEST_FALSE(TEXT("An input out of range can't be set"), Editing::SetInput(UMSL, 7, TEXT("D"), EMaterialExpressionUMSLType::Float2).IsEmpty());

		UTEST_TRUE(TEXT("An input is removed"), ULibrary::RemoveInput(UMSL, 0));
		UTEST_TRUE(TEXT("The other input stays"), UMSL->Inputs.Num() == 1 && IsNamed(UMSL->Inputs[0].Name, TEXT("C")));
		UTEST_FALSE(TEXT("An input out of range can't be removed"), Editing::RemoveInput(UMSL, 3).IsEmpty());

		UTEST_TRUE(TEXT("The number of outputs is set"), ULibrary::SetNumOutputs(UMSL, 3));
		UTEST_TRUE(TEXT("The outputs are sized"), UMSL->NumOutputs == 3 && UMSL->Outputs.Num() == 3);
		UTEST_FALSE(TEXT("An expression has an output"), Editing::SetNumOutputs(UMSL, 0).IsEmpty());
	}

	// Parameters are added after those of their group, identified, and validated.
	{
		for (const FParameter& Parameter : { MakeParameter(TEXT("Scale"), EParameterType::Float), MakeParameter(TEXT("Tint"), EParameterType::Float3, TEXT("Look")),
			MakeParameter(TEXT("Speed"), EParameterType::Float), MakeParameter(TEXT("Gloss"), EParameterType::Float, TEXT("Look")) })
		{
			UTEST_TRUE(*FString::Printf(TEXT("%s is added"), *Parameter.Name.ToString()), ULibrary::AddParameter(UMSL, Parameter));
		}
		UTEST_EQUAL_SENSITIVE(TEXT("A parameter is added after those of its group"), GetParameterNames(*UMSL), FString(TEXT("Scale Tint Gloss Speed")));
		UTEST_TRUE(TEXT("Parameters get their ids"), UMSL->Parameters[0].Id.IsValid() && UMSL->Parameters[1].Id.IsValid() && UMSL->Parameters[0].Id != UMSL->Parameters[1].Id);
		UTEST_FALSE(TEXT("Two parameters can't have the same name"), Editing::AddParameter(UMSL, MakeParameter(TEXT("scale"), EParameterType::Float)).IsEmpty());
		UTEST_FALSE(TEXT("A parameter can't have the name of an input"), Editing::AddParameter(UMSL, MakeParameter(TEXT("C"), EParameterType::Float)).IsEmpty());
		UTEST_EQUAL(TEXT("A failed edit changes nothing"), UMSL->Parameters.Num(), 4);
	}

	// A parameter is replaced: renamed, it keeps its GUID; changing group, it joins the parameters of its new group.
	{
		const FGuid ScaleGuid = UMSL->GetParameterGuid(UMSL->Parameters[0]);
		FParameter Size = UMSL->Parameters[0];
		Size.Name = TEXT("Size");
		Size.Id.Invalidate();
		UTEST_TRUE(TEXT("A parameter is renamed"), ULibrary::SetParameter(UMSL, TEXT("Scale"), Size));
		UTEST_TRUE(TEXT("A renamed parameter keeps its GUID"), UMSL->FindParameterIndex(TEXT("Size")) == 0 && IsNamed(UMSL->Parameters[0].Name, TEXT("Size")) && UMSL->GetParameterGuid(UMSL->Parameters[0]) == ScaleGuid);
		UTEST_FALSE(TEXT("A parameter that isn't can't be replaced"), Editing::SetParameter(UMSL, TEXT("Scale"), Size).IsEmpty());

		Size.Group = TEXT("Look");
		UTEST_TRUE(TEXT("A parameter changes group"), ULibrary::SetParameter(UMSL, TEXT("Size"), Size));
		UTEST_EQUAL_SENSITIVE(TEXT("It joins the parameters of its new group"), GetParameterNames(*UMSL), FString(TEXT("Tint Gloss Size Speed")));
	}

	// Parameters and groups move, the parameters of a group staying contiguous.
	{
		UTEST_FALSE(TEXT("A parameter can't split a group"), Editing::MoveParameter(UMSL, TEXT("Speed"), 1).IsEmpty());
		UTEST_FALSE(TEXT("A parameter can't move out of range"), Editing::MoveParameter(UMSL, TEXT("Speed"), 4).IsEmpty());
		UTEST_TRUE(TEXT("A parameter moves between groups"), ULibrary::MoveParameter(UMSL, TEXT("Speed"), 0));
		UTEST_TRUE(TEXT("A parameter moves within its group"), ULibrary::MoveParameter(UMSL, TEXT("Tint"), 3));
		UTEST_EQUAL_SENSITIVE(TEXT("The parameters moved"), GetParameterNames(*UMSL), FString(TEXT("Speed Gloss Size Tint")));

		UTEST_TRUE(TEXT("A group is renamed"), ULibrary::RenameParameterGroup(UMSL, TEXT("Look"), TEXT("Surface")));
		UTEST_TRUE(TEXT("Its parameters are in the renamed group"), IsNamed(UMSL->Parameters[1].Group, TEXT("Surface")) && IsNamed(UMSL->Parameters[3].Group, TEXT("Surface")));
		UTEST_FALSE(TEXT("A group that isn't can't be renamed"), Editing::RenameParameterGroup(UMSL, TEXT("Look"), TEXT("Other")).IsEmpty());

		UTEST_TRUE(TEXT("Depth is added"), ULibrary::AddParameter(UMSL, MakeParameter(TEXT("Depth"), EParameterType::Float, TEXT("Other"))));
		UTEST_FALSE(TEXT("A group can't move inside another"), Editing::MoveParameterGroup(UMSL, TEXT("Other"), 2).IsEmpty());
		UTEST_TRUE(TEXT("A group moves between the others"), ULibrary::MoveParameterGroup(UMSL, TEXT("Other"), 0));
		UTEST_EQUAL_SENSITIVE(TEXT("The group moved"), GetParameterNames(*UMSL), FString(TEXT("Depth Speed Gloss Size Tint")));
		UTEST_TRUE(TEXT("A group merges with another"), ULibrary::RenameParameterGroup(UMSL, TEXT("Other"), TEXT("Surface")));
		UTEST_EQUAL_SENSITIVE(TEXT("The merged group is contiguous"), GetParameterNames(*UMSL), FString(TEXT("Depth Gloss Size Tint Speed")));

		UTEST_TRUE(TEXT("A parameter is removed"), ULibrary::RemoveParameter(UMSL, TEXT("Speed")));
		UTEST_FALSE(TEXT("A parameter that isn't can't be removed"), Editing::RemoveParameter(UMSL, TEXT("Speed")).IsEmpty());
		UTEST_EQUAL_SENSITIVE(TEXT("The parameter is removed"), GetParameterNames(*UMSL), FString(TEXT("Depth Gloss Size Tint")));
	}

	// A texture parameter takes a sampler type that suits its texture.
	{
		const EMaterialSamplerType SuitedSamplerType = UE::Textures::GetSamplerTypeForTexture(GEngine->DefaultTexture);
		FParameter Paint = MakeParameter(TEXT("Paint"), EParameterType::Texture2D);
		Paint.ObjectValue = GEngine->DefaultTexture;
		Paint.SamplerType = SuitedSamplerType == SAMPLERTYPE_Normal ? SAMPLERTYPE_Color : SAMPLERTYPE_Normal;
		UTEST_TRUE(TEXT("A texture parameter is added"), ULibrary::AddParameter(UMSL, Paint));
		const FParameter& AddedPaint = UMSL->Parameters[UMSL->FindParameterIndex(TEXT("Paint"))];
		UTEST_EQUAL(TEXT("It takes the sampler type of its texture"), (int32)AddedPaint.SamplerType, (int32)SuitedSamplerType);
	}

	// Material cache tags are set, renamed and removed. Their names are validated.
	{
		FMaterialExpressionUMSLMaterialCacheTag Tag;
		Tag.Name = TEXT("Surface");
		UTEST_TRUE(TEXT("A tag is added"), ULibrary::SetMaterialCacheTag(UMSL, Tag) && ULibrary::GetMaterialCacheTags(UMSL).Num() == 1);
		UTEST_TRUE(TEXT("A tag is replaced"), ULibrary::SetMaterialCacheTag(UMSL, Tag) && UMSL->MaterialCacheTags.Num() == 1);
		Tag.Name = TEXT("Size");
		UTEST_FALSE(TEXT("A tag can't have the name of a parameter"), Editing::SetMaterialCacheTag(UMSL, Tag).IsEmpty());
		UTEST_TRUE(TEXT("A tag is renamed"), ULibrary::RenameMaterialCacheTag(UMSL, TEXT("Surface"), TEXT("Ground")) && IsNamed(UMSL->MaterialCacheTags[0].Name, TEXT("Ground")));
		UTEST_FALSE(TEXT("A tag that isn't can't be renamed"), Editing::RenameMaterialCacheTag(UMSL, TEXT("Surface"), TEXT("Sky")).IsEmpty());
		UTEST_FALSE(TEXT("A tag can't take the name of an input"), Editing::RenameMaterialCacheTag(UMSL, TEXT("Ground"), TEXT("C")).IsEmpty());
		UTEST_TRUE(TEXT("A tag is removed"), ULibrary::RemoveMaterialCacheTag(UMSL, TEXT("Ground")) && UMSL->MaterialCacheTags.IsEmpty());
		UTEST_FALSE(TEXT("A tag that isn't can't be removed"), Editing::RemoveMaterialCacheTag(UMSL, TEXT("Ground")).IsEmpty());
	}

	// The parameters are parameters of the material: found by GUID and by name, and one with the parameters of the same name
	// and type of its other expressions, whose values they share.
	{
		UMaterialExpressionScalarParameter* Gloss = AddExpression<UMaterialExpressionScalarParameter>(*Material);
		Gloss->ParameterName = TEXT("Gloss");
		Gloss->UpdateParameterGuid(true, false);
		Material->GetPartial<FMaterialBuildEngineData>().BuildEditorParameterList();

		const FGuid GlossGuid = UMSL->GetParameterGuid(UMSL->Parameters[UMSL->FindParameterIndex(TEXT("Gloss"))]);
		TMap<FGuid, TObjectPtr<UMaterialExpression>> Guids;
		Material->GetPartial<FMaterialBuildEngineData>().BuildExpressionParametersGuidsMap(Guids);
		UTEST_TRUE(TEXT("A parameter is found by its GUID"), Material->GetPartial<FMaterialBuildEngineData>().FindExpressionByGUID<UMaterialExpression>(GlossGuid) == UMSL && Guids.FindRef(GlossGuid) == UMSL);
		FName FoundName;
		FMaterialParameterMetadata FoundMeta;
		UTEST_TRUE(TEXT("The expression gives the parameter of a GUID"), UMSL->GetInnerParameter(GlossGuid, &FoundName, &FoundMeta) && FoundName == TEXT("Gloss") && FoundMeta.ExpressionGuid == GlossGuid);
		const FGuid PaintGuid = UMSL->GetParameterGuid(UMSL->Parameters[UMSL->FindParameterIndex(TEXT("Paint"))]);
		UTEST_TRUE(TEXT("The metadata of a texture parameter has its sampler type"), UMSL->GetInnerParameter(PaintGuid, nullptr, &FoundMeta) && FoundMeta.SamplerType.Get(SAMPLERTYPE_MAX) == UMSL->Parameters[UMSL->FindParameterIndex(TEXT("Paint"))].SamplerType.GetValue());
		UTEST_FALSE(TEXT("No parameter has another GUID"), UMSL->GetInnerParameter(FGuid::NewGuid(), nullptr, nullptr));
		UTEST_TRUE(TEXT("A parameter is found by its name"), UMSL->MatchesSearchQuery(TEXT("Gloss")) && !UMSL->MatchesSearchQuery(TEXT("Shine")));
		UTEST_TRUE(TEXT("A parameter expression of the same name and type is a duplicate"), Material->GetPartial<FMaterialBuildEngineData>().HasDuplicateParameters(Gloss));

		FParameter Edited = UMSL->Parameters[UMSL->FindParameterIndex(TEXT("Gloss"))];
		Edited.ScalarValue = 0.8f;
		UTEST_TRUE(TEXT("The parameter is edited"), ULibrary::SetParameter(UMSL, TEXT("Gloss"), Edited));
		UTEST_EQUAL(TEXT("The parameter expression of the same name takes its value"), Gloss->DefaultValue, 0.8f);

		Gloss->DefaultValue = 0.3f;
		Material->GetPartial<FMaterialBuildEngineData>().PropagateExpressionParameterChanges(Gloss);
		UTEST_EQUAL(TEXT("It takes the value of the parameter expression of the same name"), UMSL->Parameters[UMSL->FindParameterIndex(TEXT("Gloss"))].ScalarValue, 0.3f);

		UTEST_TRUE(TEXT("A parameter is removed"), ULibrary::RemoveParameter(UMSL, TEXT("Gloss")));
		UTEST_FALSE(TEXT("The parameter expression is no longer a duplicate"), Material->GetPartial<FMaterialBuildEngineData>().HasDuplicateParameters(Gloss));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
