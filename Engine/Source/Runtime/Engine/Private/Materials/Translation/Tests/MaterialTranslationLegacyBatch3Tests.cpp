// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionActorPositionWS.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionCameraPositionWS.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionDeterminantSign.h"
#include "Materials/MaterialExpressionLocalPosition.h"
#include "Materials/MaterialExpressionObjectPositionWS.h"
#include "Materials/MaterialExpressionPixelDepth.h"
#include "Materials/MaterialExpressionPixelNormalWS.h"
#include "Materials/MaterialExpressionReflectionVectorWS.h"
#include "Materials/MaterialExpressionScreenPosition.h"
#include "Materials/MaterialExpressionTwoSidedSign.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "MaterialShared.h"
#include "Misc/ScopeExit.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace MaterialTranslationLegacyBatch3Tests
{
	template<typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& Material)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&Material);
		Material.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Material = &Material;
		return Expression;
	}

	// The component of a vector expression, as a scalar.
	static UMaterialExpressionComponentMask* AddComponent(UMaterial& Material, UMaterialExpression* Input, int32 Component, int32 OutputIndex = 0)
	{
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(Material);
		Mask->R = Component == 0;
		Mask->G = Component == 1;
		Mask->B = Component == 2;
		Mask->A = Component == 3;
		Mask->Input.Connect(OutputIndex, Input);
		return Mask;
	}

	static UMaterialExpression* AddSum(UMaterial& Material, const TArray<UMaterialExpression*>& Terms)
	{
		UMaterialExpression* Sum = Terms[0];
		for (int32 Index = 1; Index < Terms.Num(); ++Index)
		{
			UMaterialExpressionAdd* Add = AddExpression<UMaterialExpressionAdd>(Material);
			Add->A.Connect(0, Sum);
			Add->B.Connect(0, Terms[Index]);
			Sum = Add;
		}
		return Sum;
	}

	static TStrongObjectPtr<UMaterial> NewLegacyMaterial()
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = EMaterialTranslatorProfile::Legacy;
		return Material;
	}

	// Translates the material with the legacy translator, which runs the Compile of each expression through FHLSLMaterialTranslator,
	// and returns the generated Material.ush, or an empty string when the translation fails. The compile errors go to OutErrors, or
	// to the test when OutErrors is null.
	static FString TranslateLegacy(FAutomationTestBase& Test, UMaterial& Material, TArray<FString>* OutErrors = nullptr)
	{
		Material.UpdateCachedExpressionData();

		FMaterialResource Resource;
		Resource.SetMaterial(&Material, nullptr, GMaxRHIShaderPlatform, EMaterialQualityLevel::High);
		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);
		FStaticParameterSet StaticParameters;
		Resource.GetStaticParameterSet(StaticParameters);

		TArray<FString> CompileErrors;
		FTranslateMaterialParams Params;
		Params.Material = &Resource;
		Params.FeatureLevel = GetMaxSupportedFeatureLevel(Resource.GetShaderPlatform());
		Params.QualityLevel = Resource.GetQualityLevel();
		Params.StaticParameters = &StaticParameters;
		Params.ShaderMapId = &ShaderMapId;
		Params.OutCompileErrors = &CompileErrors;
		Params.bForceDisableTranslationDDC = true;

		FMaterialCompilationOutput CompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> Environment;
		const bool bTranslated = MaterialTranslation::TranslateMaterialToHLSL(Params, CompilationOutput, Environment);
		for (const FString& Error : Resource.GetCompileErrors())
		{
			CompileErrors.AddUnique(Error);
		}
		if (OutErrors)
		{
			*OutErrors = CompileErrors;
		}
		else
		{
			for (const FString& Error : CompileErrors)
			{
				Test.AddError(Error);
			}
		}
		if (ShaderMapId.bUsingNewHLSLGenerator)
		{
			Test.AddError(TEXT("The legacy translation of the test material ran the new translator."));
			return FString();
		}
		if (!bTranslated)
		{
			if (!OutErrors)
			{
				Test.AddError(TEXT("The legacy translation of the test material failed."));
			}
			return FString();
		}

		const FString* Source = Environment->IncludeVirtualPathToContentsMap.Find(TEXT("/Engine/Generated/Material.ush"));
		return Source ? *Source : FString();
	}
}

// The legacy translator runs the Compile of the position and camera expressions, which moved to translation partials. An expression
// left out of the translation, or compiled to another HLSL function, drops its code from the source. The generated source also holds
// the whole material template, so each check looks for the assignment an expression emits into the material body.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationLegacyBatch3Test,
	"System.Engine.Materials.Translation.Legacy.Batch3Expressions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationLegacyBatch3Test::RunTest(const FString& Parameters)
{
	using namespace MaterialTranslationLegacyBatch3Tests;

	const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();

	UMaterialExpressionPixelNormalWS* Normal = AddExpression<UMaterialExpressionPixelNormalWS>(*Material);

	TArray<UMaterialExpression*> Terms;

	Terms.Add(AddComponent(*Material, AddExpression<UMaterialExpressionCameraPositionWS>(*Material), 0));

	UMaterialExpressionWorldPosition* AbsoluteWorld = AddExpression<UMaterialExpressionWorldPosition>(*Material);
	AbsoluteWorld->WorldPositionShaderOffset = WPT_Default;
	Terms.Add(AddComponent(*Material, AbsoluteWorld, 1, 0));
	UMaterialExpressionWorldPosition* RelativeWorld = AddExpression<UMaterialExpressionWorldPosition>(*Material);
	RelativeWorld->WorldPositionShaderOffset = WPT_CameraRelativeNoOffsets;
	Terms.Add(AddComponent(*Material, RelativeWorld, 2, 0));

	UMaterialExpressionLocalPosition* LocalPosition = AddExpression<UMaterialExpressionLocalPosition>(*Material);
	LocalPosition->IncludedOffsets = EPositionIncludedOffsets::ExcludeOffsets;
	LocalPosition->LocalOrigin = ELocalPositionOrigin::Primitive;
	Terms.Add(AddComponent(*Material, LocalPosition, 0));

	UMaterialExpressionActorPositionWS* ActorPosition = AddExpression<UMaterialExpressionActorPositionWS>(*Material);
	ActorPosition->OriginType = EPositionOrigin::CameraRelative;
	Terms.Add(AddComponent(*Material, ActorPosition, 1));

	UMaterialExpressionObjectPositionWS* ObjectPosition = AddExpression<UMaterialExpressionObjectPositionWS>(*Material);
	ObjectPosition->OriginType = EPositionOrigin::Absolute;
	Terms.Add(AddComponent(*Material, ObjectPosition, 2));

	UMaterialExpressionScreenPosition* ScreenPosition = AddExpression<UMaterialExpressionScreenPosition>(*Material);
	Terms.Add(AddComponent(*Material, ScreenPosition, 0, 0));
	Terms.Add(AddComponent(*Material, ScreenPosition, 1, 1));

	Terms.Add(AddExpression<UMaterialExpressionPixelDepth>(*Material));

	Terms.Add(AddComponent(*Material, AddExpression<UMaterialExpressionReflectionVectorWS>(*Material), 0));
	UMaterialExpressionReflectionVectorWS* CustomReflection = AddExpression<UMaterialExpressionReflectionVectorWS>(*Material);
	CustomReflection->CustomWorldNormal.Connect(0, Normal);
	CustomReflection->bNormalizeCustomWorldNormal = true;
	Terms.Add(AddComponent(*Material, CustomReflection, 1));

	Terms.Add(AddExpression<UMaterialExpressionTwoSidedSign>(*Material));
	Terms.Add(AddExpression<UMaterialExpressionDeterminantSign>(*Material));

	Material->GetEditorOnlyData()->Roughness.Connect(0, AddSum(*Material, Terms));

	struct FExpectation
	{
		const TCHAR* Description;
		const TCHAR* Fragment;
	};
	// The fragments name the function each expression calls and leave out the code around the call, which depends on whether analytic
	// derivatives and the other translation options are on.
	const FExpectation Expectations[] =
	{
		{ TEXT("CameraPositionWS reads the world camera origin"), TEXT("= GetWorldCameraOrigin(Parameters);") },
		{ TEXT("WorldPosition with default offsets reads the absolute world position"), TEXT("GetWorldPosition(Parameters)") },
		{ TEXT("WorldPosition camera relative without offsets reads the translated position"), TEXT("GetTranslatedWorldPosition_NoMaterialOffsets(Parameters)") },
		{ TEXT("LocalPosition of the primitive without offsets"), TEXT("GetPositionPrimitiveSpace_NoMaterialOffsets(Parameters)") },
		{ TEXT("ActorPositionWS camera relative reads the translated actor position"), TEXT("GetActorTranslatedWorldPosition(Parameters).g") },
		{ TEXT("ObjectPositionWS absolute reads the object world position"), TEXT("GetObjectWorldPosition(Parameters)") },
		{ TEXT("ScreenPosition output 0 is the viewport UV"), TEXT("= GetViewportUV(Parameters);") },
		{ TEXT("ScreenPosition output 1 is the pixel position"), TEXT("= GetPixelPosition(Parameters);") },
		{ TEXT("PixelDepth reads the pixel depth"), TEXT("GetPixelDepth(Parameters)") },
		{ TEXT("ReflectionVectorWS without a normal reads the reflection vector"), TEXT("Parameters.ReflectionVector.r") },
		{ TEXT("ReflectionVectorWS with a normal reflects about it and passes the normalize flag"), TEXT("= ReflectionAboutCustomWorldNormal(Parameters, Parameters.WorldNormal, true);") },
		{ TEXT("TwoSidedSign reads the two sided sign"), TEXT("Parameters.TwoSidedSign);") },
		{ TEXT("DeterminantSign reads the sign of the primitive flags"), TEXT("= GetPrimitive_DeterminantSign_FromFlags(GetPrimitiveData(Parameters).Flags);") },
	};

	// The material template contains some of the fragments itself, so a fragment counts only when the material with the expressions has
	// more of it than a material without any of them.
	const auto CountOf = [](const FString& Source, const TCHAR* Fragment)
	{
		int32 Count = 0;
		for (int32 Position = Source.Find(Fragment, ESearchCase::CaseSensitive); Position != INDEX_NONE; Position = Source.Find(Fragment, ESearchCase::CaseSensitive, ESearchDir::FromStart, Position + 1))
		{
			++Count;
		}
		return Count;
	};

	// The code around the calls changes with the analytic derivative and the LWC settings, so the calls are checked with each on and off.
	IConsoleVariable* AnalyticDeriv = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MaterialEditor.AnalyticDeriv"));
	IConsoleVariable* LWCEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MaterialEditor.LWCEnabled"));
	UTEST_NOT_NULL(TEXT("The analytic derivative console variable exists"), AnalyticDeriv);
	UTEST_NOT_NULL(TEXT("The LWC console variable exists"), LWCEnabled);
	const int32 PreviousAnalyticDeriv = AnalyticDeriv->GetInt();
	const int32 PreviousLWCEnabled = LWCEnabled->GetInt();
	ON_SCOPE_EXIT
	{
		AnalyticDeriv->Set(PreviousAnalyticDeriv, ECVF_SetByCode);
		LWCEnabled->Set(PreviousLWCEnabled, ECVF_SetByCode);
	};

	// The translated source of a material whose roughness is the given expression output, or of the empty material.
	const auto TranslateOutput = [this](UMaterialExpression* (*MakeExpression)(UMaterial&), int32 OutputIndex)
	{
		const TStrongObjectPtr<UMaterial> OutputMaterial = NewLegacyMaterial();
		if (MakeExpression)
		{
			OutputMaterial->GetEditorOnlyData()->Roughness.Connect(0, AddComponent(*OutputMaterial, MakeExpression(*OutputMaterial), 0, OutputIndex));
		}
		return TranslateLegacy(*this, *OutputMaterial);
	};

	for (const int32 LWCValue : { 1, 0 })
	{
		for (const int32 AnalyticDerivValue : { 1, 0 })
		{
			LWCEnabled->Set(LWCValue, ECVF_SetByCode);
			AnalyticDeriv->Set(AnalyticDerivValue, ECVF_SetByCode);
			// A console variable set from a higher priority source ignores the Set, which would run the same mode twice.
			UTEST_EQUAL(TEXT("The analytic derivative setting took effect"), AnalyticDeriv->GetInt(), AnalyticDerivValue);
			UTEST_EQUAL(TEXT("The LWC setting took effect"), LWCEnabled->GetInt(), LWCValue);
			const FString Setting = FString::Printf(TEXT("LWC %d, analytic derivatives %d"), LWCValue, AnalyticDerivValue);

			// The material template contains some of the fragments itself, so a fragment counts only when the material with the expressions has
			// more of it than a material without any of them.
			const FString EmptySource = TranslateOutput(nullptr, 0);
			UTEST_FALSE(*FString::Printf(TEXT("The legacy translation of the empty material produced source (%s)"), *Setting), EmptySource.IsEmpty());

			const FString Source = TranslateLegacy(*this, *Material);
			UTEST_FALSE(*FString::Printf(TEXT("The legacy translation produced source (%s)"), *Setting), Source.IsEmpty());
			for (const FExpectation& Expectation : Expectations)
			{
				UTEST_TRUE(*FString::Printf(TEXT("%s (%s)"), Expectation.Description, *Setting), CountOf(Source, Expectation.Fragment) > CountOf(EmptySource, Expectation.Fragment));
			}

			// The camera relative actor position does not read the absolute actor position.
			UTEST_FALSE(*FString::Printf(TEXT("ActorPositionWS camera relative does not read the absolute actor position (%s)"), *Setting), Source.Contains(TEXT("= GetActorWorldPosition(Parameters)"), ESearchCase::CaseSensitive));

			// Each output of ScreenPosition reads its own value.
			for (const int32 OutputIndex : { 0, 1 })
			{
				const FString ScreenSource = TranslateOutput([](UMaterial& Owner) -> UMaterialExpression* { return AddExpression<UMaterialExpressionScreenPosition>(Owner); }, OutputIndex);
				const bool bReadsViewportUV = CountOf(ScreenSource, TEXT("= GetViewportUV(Parameters);")) > CountOf(EmptySource, TEXT("= GetViewportUV(Parameters);"));
				const bool bReadsPixelPosition = CountOf(ScreenSource, TEXT("= GetPixelPosition(Parameters);")) > CountOf(EmptySource, TEXT("= GetPixelPosition(Parameters);"));
				UTEST_EQUAL(*FString::Printf(TEXT("ScreenPosition output reads the viewport UV only for output 0 (%s)"), *Setting), bReadsViewportUV, OutputIndex == 0);
				UTEST_EQUAL(*FString::Printf(TEXT("ScreenPosition output reads the pixel position only for output 1 (%s)"), *Setting), bReadsPixelPosition, OutputIndex == 1);
			}

			// WorldPosition reads the translated position only when it is camera relative, and the absolute position only when it is not.
			const FString AbsoluteSource = TranslateOutput([](UMaterial& Owner) -> UMaterialExpression*
			{
				UMaterialExpressionWorldPosition* World = AddExpression<UMaterialExpressionWorldPosition>(Owner);
				World->WorldPositionShaderOffset = WPT_Default;
				return World;
			}, 0);
			const FString RelativeSource = TranslateOutput([](UMaterial& Owner) -> UMaterialExpression*
			{
				UMaterialExpressionWorldPosition* World = AddExpression<UMaterialExpressionWorldPosition>(Owner);
				World->WorldPositionShaderOffset = WPT_CameraRelativeNoOffsets;
				return World;
			}, 0);
			const TCHAR* Translated = TEXT("GetTranslatedWorldPosition_NoMaterialOffsets(Parameters)");
			const TCHAR* Absolute = TEXT("GetWorldPosition(Parameters)");
			UTEST_TRUE(*FString::Printf(TEXT("A camera relative WorldPosition reads the translated position (%s)"), *Setting), CountOf(RelativeSource, Translated) > CountOf(EmptySource, Translated));
			UTEST_TRUE(*FString::Printf(TEXT("A default offsets WorldPosition does not read the translated position (%s)"), *Setting), CountOf(AbsoluteSource, Translated) == CountOf(EmptySource, Translated));
			UTEST_TRUE(*FString::Printf(TEXT("A default offsets WorldPosition reads the absolute position (%s)"), *Setting), CountOf(AbsoluteSource, Absolute) > CountOf(EmptySource, Absolute));
			UTEST_TRUE(*FString::Printf(TEXT("A camera relative WorldPosition does not read the absolute position (%s)"), *Setting), CountOf(RelativeSource, Absolute) == CountOf(EmptySource, Absolute));
		}
	}

	// ActorPositionWS reports an error outside the surface, deferred decal and volume domains.
	{
		const TStrongObjectPtr<UMaterial> PostProcessMaterial = NewLegacyMaterial();
		PostProcessMaterial->MaterialDomain = MD_PostProcess;
		UMaterialExpressionActorPositionWS* PostProcessActor = AddExpression<UMaterialExpressionActorPositionWS>(*PostProcessMaterial);
		PostProcessMaterial->GetEditorOnlyData()->EmissiveColor.Connect(0, PostProcessActor);
		TArray<FString> Errors;
		TranslateLegacy(*this, *PostProcessMaterial, &Errors);
		UTEST_TRUE(TEXT("ActorPositionWS reports that it is only available in the surface and deferred decal domains"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("Expression only available in the Surface and Deferred Decal material domains.")); }));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
