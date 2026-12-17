// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "DataDrivenShaderPlatformInfo.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialBuildData.h"
#include "MaterialShared.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialAttributesAggregate.h"
#include "Materials/MaterialExpressionAggregate.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionBuildData.h"
#include "RHIShaderPlatform.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace MaterialFunctionAggregateTests
{
	/**
	 * Returns true when a transient material translates with the new translator alone. From mode 2 up,
	 * r.Material.Translator.EnforceLegacySupport translates every material with the legacy translator first, which rejects aggregates.
	 */
	static bool IsNewTranslatorAvailable()
	{
		const IConsoleVariable* EnforceLegacySupport = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Material.Translator.EnforceLegacySupport"));
		return !EnforceLegacySupport || EnforceLegacySupport->GetInt() < 2;
	}

	/** Creates a transient material forced onto the new or the legacy translator. */
	static TStrongObjectPtr<UMaterial> CreateMaterial(bool bInUseNewTranslator)
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = bInUseNewTranslator ? EMaterialTranslatorProfile::Compatibility : EMaterialTranslatorProfile::Legacy;
		return Material;
	}

	template <typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& InOutMaterial)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutMaterial);
		InOutMaterial.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Material = &InOutMaterial;
		return Expression;
	}

	template <typename ExpressionType>
	static ExpressionType* AddFunctionExpression(UMaterialFunction& InOutFunction)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutFunction);
		InOutFunction.GetPartial<FMaterialFunctionBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Function = &InOutFunction;
		return Expression;
	}

	/** Translates InMaterial and returns the generated Material.ush. Empty on failure, with the errors in OutErrors. */
	static FString TranslateMaterialSource(UMaterial& InMaterial, TArray<FString>& OutErrors)
	{
		FMaterialResource Resource;
		Resource.SetMaterial(&InMaterial, nullptr, GMaxRHIShaderPlatform, EMaterialQualityLevel::High);

		FStaticParameterSet StaticParameters;
		Resource.GetStaticParameterSet(StaticParameters);

		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);

		FTranslateMaterialParams Params;
		Params.Material = &Resource;
		Params.FeatureLevel = GetMaxSupportedFeatureLevel(Resource.GetShaderPlatform());
		Params.QualityLevel = Resource.GetQualityLevel();
		Params.StaticParameters = &StaticParameters;
		Params.ShaderMapId = &ShaderMapId;
		Params.OutCompileErrors = &OutErrors;
		Params.bForceDisableTranslationDDC = true;

		FMaterialCompilationOutput CompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> MaterialEnvironment;
		if (MaterialTranslation::TranslateMaterialToHLSL(Params, CompilationOutput, MaterialEnvironment) != MaterialTranslation::EMaterialTranslationResult::Succeeded || !MaterialEnvironment.IsValid())
		{
			// The legacy translator reports its errors on the material resource.
			for (FString const& Error : Resource.GetCompileErrors())
			{
				OutErrors.AddUnique(Error);
			}
			return FString();
		}

		const FString* Source = MaterialEnvironment->IncludeVirtualPathToContentsMap.Find(TEXT("/Engine/Generated/Material.ush"));
		return Source ? *Source : FString();
	}

	/** Returns the first line of InSource containing InFragment, without its line terminator, or empty when there is none. */
	static FString FindLineContaining(FString const& InSource, TCHAR const* InFragment)
	{
		const int32 Position = InSource.Find(InFragment, ESearchCase::CaseSensitive);
		if (Position == INDEX_NONE)
		{
			return FString();
		}
		const int32 LineStart = InSource.Find(TEXT("\n"), ESearchCase::CaseSensitive, ESearchDir::FromEnd, Position) + 1;
		int32 LineEnd = InSource.Find(TEXT("\n"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Position);
		if (LineEnd == INDEX_NONE)
		{
			LineEnd = InSource.Len();
		}
		return InSource.Mid(LineStart, LineEnd - LineStart).TrimEnd();
	}

	static FMaterialAggregateAttribute MakeAttribute(FName InName, EMaterialAggregateAttributeType InType, FVector4f const& InDefaultValue)
	{
		FMaterialAggregateAttribute Attribute;
		Attribute.Name = InName;
		Attribute.Type = InType;
		Attribute.DefaultValue = InDefaultValue;
		return Attribute;
	}

	/** AG_Test {Float3 Color, Float1 Rough}. */
	static TStrongObjectPtr<UMaterialAggregate> CreateTestAggregate(FVector4f const& InColorDefault = FVector4f(0.0f, 0.0f, 0.0f, 0.0f))
	{
		TStrongObjectPtr<UMaterialAggregate> Aggregate(NewObject<UMaterialAggregate>(GetTransientPackage(), TEXT("AG_Test"), RF_Transient));
		Aggregate->Attributes.Add(MakeAttribute(TEXT("Color"), EMaterialAggregateAttributeType::Float3, InColorDefault));
		Aggregate->Attributes.Add(MakeAttribute(TEXT("Rough"), EMaterialAggregateAttributeType::Float1, FVector4f(0.5f, 0.0f, 0.0f, 0.0f)));
		return Aggregate;
	}

	/** AG_Other {Float1 Mask}. */
	static TStrongObjectPtr<UMaterialAggregate> CreateOtherAggregate()
	{
		TStrongObjectPtr<UMaterialAggregate> Aggregate(NewObject<UMaterialAggregate>(GetTransientPackage(), TEXT("AG_Other"), RF_Transient));
		Aggregate->Attributes.Add(MakeAttribute(TEXT("Mask"), EMaterialAggregateAttributeType::Float1, FVector4f(1.0f, 0.0f, 0.0f, 0.0f)));
		return Aggregate;
	}

	/** A function with one input "Data" of InInputType, whose single output "Result" returns the input unchanged. */
	static TStrongObjectPtr<UMaterialFunction> CreatePassThroughFunction(EFunctionInputType InInputType, UMaterialAggregate* InInputAggregate, UMaterialAggregate* InOutputAggregate)
	{
		TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), TEXT("MF_AggregatePassThrough"), RF_Transient));

		UMaterialExpressionFunctionInput* Input = AddFunctionExpression<UMaterialExpressionFunctionInput>(*Function);
		Input->InputName = TEXT("Data");
		Input->InputType = InInputType;
		Input->InputAggregate = InInputAggregate;
		Input->ConditionallyGenerateId(true);

		UMaterialExpressionFunctionOutput* Output = AddFunctionExpression<UMaterialExpressionFunctionOutput>(*Function);
		Output->OutputName = TEXT("Result");
		Output->OutputAggregate = InOutputAggregate;
		Output->A.Connect(0, Input);
		Output->ConditionallyGenerateId(true);

		return Function;
	}

	/** Makes a user aggregate of InAggregate in InOutMaterial, assigning InValue to its first attribute. */
	static UMaterialExpressionAggregate* AddMakeAggregate(UMaterial& InOutMaterial, UMaterialAggregate* InAggregate, UMaterialExpression* InValue)
	{
		UMaterialExpressionAggregate* Make = AddExpression<UMaterialExpressionAggregate>(InOutMaterial);
		Make->Kind = EMaterialExpressionMakeAggregateKind::UserDefined;
		Make->UserAggregate = InAggregate;
		Make->AttributeNames.Add(InAggregate->Attributes[0].Name);
		FMaterialExpressionAggregateEntry& Entry = Make->Entries.AddDefaulted_GetRef();
		Entry.AttributeIndex = 0;
		Entry.Input.Connect(0, InValue);
		Make->Outputs.SetNum(2);
		return Make;
	}

	/** Breaks AG_Test Color out of InSource and wires it to BaseColor. */
	static void ConnectColorToBaseColor(UMaterial& InOutMaterial, UMaterialAggregate* InTestAggregate, UMaterialExpression* InSource)
	{
		UMaterialExpressionAggregate* Break = AddExpression<UMaterialExpressionAggregate>(InOutMaterial);
		Break->Kind = EMaterialExpressionMakeAggregateKind::UserDefined;
		Break->UserAggregate = InTestAggregate;
		Break->PrototypeInput.Connect(0, InSource);
		Break->AttributeNames.Add(TEXT("Color"));
		Break->Entries.AddDefaulted_GetRef().AttributeIndex = UE::MaterialAggregate::FindAttributeIndexByName(*InTestAggregate, TEXT("Color"));
		Break->Outputs.SetNum(2);

		InOutMaterial.GetEditorOnlyData()->BaseColor.Connect(1, Break);
	}

	/** Calls InFunction from InOutMaterial with InArgument on input 0. A null argument leaves the input unconnected. */
	static UMaterialExpressionMaterialFunctionCall* AddCall(UMaterial& InOutMaterial, UMaterialFunction& InFunction, UMaterialExpression* InArgument)
	{
		UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(InOutMaterial);
		Call->SetMaterialFunction(&InFunction);
		if (InArgument)
		{
			Call->FunctionInputs[0].Input.Connect(0, InArgument);
		}
		return Call;
	}

	static bool AnyErrorMentionsBoth(TArray<FString> const& InErrors, TCHAR const* InFirst, TCHAR const* InSecond)
	{
		for (FString const& Error : InErrors)
		{
			if (Error.Contains(InFirst) && Error.Contains(InSecond))
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * Returns true when an error reported on a node of class InNodeClass names both aggregates. A break node downstream
	 * of the function reports the same mismatch, so the node tells which check fired.
	 */
	static bool AnyMismatchErrorOnNode(TArray<FString> const& InErrors, TCHAR const* InNodeClass, TCHAR const* InExpected, TCHAR const* InActual)
	{
		const FString NodeTag = FString::Printf(TEXT("(Node %s)"), InNodeClass);
		for (FString const& Error : InErrors)
		{
			if (Error.Contains(NodeTag) && Error.Contains(InExpected) && Error.Contains(InActual))
			{
				return true;
			}
		}
		return false;
	}

	/** Returns true when InBaseColorLine assigns exactly the constant InColor. */
	static bool AssignsColor(FString const& InBaseColorLine, FLinearColor const& InColor)
	{
		const FString Expected = FString::Printf(TEXT("PixelMaterialInputs.BaseColor = float3(%.8ff, %.8ff, %.8ff);"), InColor.R, InColor.G, InColor.B);
		return InBaseColorLine.TrimStartAndEnd() == Expected;
	}

	/** Translates InMaterial expecting failure, and logs the errors as test info. */
	static TArray<FString> TranslateExpectingErrors(FAutomationTestBase& InOutTest, UMaterial& InMaterial)
	{
		InMaterial.UpdateCachedExpressionData();

		TArray<FString> Errors;
		const FString Source = TranslateMaterialSource(InMaterial, Errors);
		for (FString const& Error : Errors)
		{
			InOutTest.AddInfo(FString::Printf(TEXT("Translation error: %s"), *Error));
		}
		InOutTest.TestTrue(TEXT("Translation fails"), Source.IsEmpty());
		return Errors;
	}

	/** Translates InMaterial expecting success, and returns the generated line that assigns BaseColor. */
	static FString TranslateBaseColorLine(FAutomationTestBase& InOutTest, UMaterial& InMaterial)
	{
		InMaterial.UpdateCachedExpressionData();

		TArray<FString> Errors;
		const FString Source = TranslateMaterialSource(InMaterial, Errors);
		for (FString const& Error : Errors)
		{
			InOutTest.AddError(Error);
		}
		if (Source.IsEmpty())
		{
			InOutTest.AddError(TEXT("Translation failed."));
			return FString();
		}

		const FString BaseColorLine = FindLineContaining(Source, TEXT("PixelMaterialInputs.BaseColor ="));
		InOutTest.AddInfo(FString::Printf(TEXT("BaseColor: %s"), *BaseColorLine));
		return BaseColorLine;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialFunctionAggregateInputPassesThroughTest,
	"Engine.Materials.FunctionAggregate.InputPassesThrough",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialFunctionAggregateInputPassesThroughTest::RunTest(const FString& Parameters)
{
	using namespace MaterialFunctionAggregateTests;

	if (!IsNewTranslatorAvailable())
	{
		AddInfo(TEXT("Skipped: legacy support is enforced for every translation (r.Material.Translator.EnforceLegacySupport)."));
		return true;
	}

	TStrongObjectPtr<UMaterialAggregate> TestAggregate = CreateTestAggregate();
	TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Aggregate, TestAggregate.Get(), TestAggregate.Get());
	TStrongObjectPtr<UMaterial> Material = CreateMaterial(true);

	UMaterialExpressionConstant3Vector* Color = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Color->Constant = FLinearColor(0.125f, 0.375f, 0.625f);

	UMaterialExpressionAggregate* Make = AddMakeAggregate(*Material, TestAggregate.Get(), Color);
	UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, Make);
	ConnectColorToBaseColor(*Material, TestAggregate.Get(), Call);

	const FString BaseColorLine = TranslateBaseColorLine(*this, *Material);
	TestTrue(TEXT("BaseColor reads the Color passed through the function"), AssignsColor(BaseColorLine, Color->Constant));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialFunctionAggregateUnconnectedInputUsesDefaultsTest,
	"Engine.Materials.FunctionAggregate.UnconnectedInputUsesDefaults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialFunctionAggregateUnconnectedInputUsesDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace MaterialFunctionAggregateTests;

	if (!IsNewTranslatorAvailable())
	{
		AddInfo(TEXT("Skipped: legacy support is enforced for every translation (r.Material.Translator.EnforceLegacySupport)."));
		return true;
	}

	TStrongObjectPtr<UMaterialAggregate> TestAggregate = CreateTestAggregate(FVector4f(0.25f, 0.75f, 0.875f, 0.0f));
	TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Aggregate, TestAggregate.Get(), nullptr);
	TStrongObjectPtr<UMaterial> Material = CreateMaterial(true);

	UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, nullptr);
	ConnectColorToBaseColor(*Material, TestAggregate.Get(), Call);

	const FString BaseColorLine = TranslateBaseColorLine(*this, *Material);
	TestTrue(TEXT("BaseColor reads the default of the aggregate's Color attribute"), AssignsColor(BaseColorLine, FLinearColor(0.25f, 0.75f, 0.875f)));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialFunctionAggregateMismatchedAggregateErrorsTest,
	"Engine.Materials.FunctionAggregate.MismatchedAggregateErrors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialFunctionAggregateMismatchedAggregateErrorsTest::RunTest(const FString& Parameters)
{
	using namespace MaterialFunctionAggregateTests;

	if (!IsNewTranslatorAvailable())
	{
		AddInfo(TEXT("Skipped: legacy support is enforced for every translation (r.Material.Translator.EnforceLegacySupport)."));
		return true;
	}

	TStrongObjectPtr<UMaterialAggregate> TestAggregate = CreateTestAggregate();
	TStrongObjectPtr<UMaterialAggregate> OtherAggregate = CreateOtherAggregate();
	TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Aggregate, TestAggregate.Get(), nullptr);
	TStrongObjectPtr<UMaterial> Material = CreateMaterial(true);

	UMaterialExpressionConstant* Mask = AddExpression<UMaterialExpressionConstant>(*Material);
	Mask->R = 0.25f;

	UMaterialExpressionAggregate* Make = AddMakeAggregate(*Material, OtherAggregate.Get(), Mask);
	UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, Make);
	ConnectColorToBaseColor(*Material, TestAggregate.Get(), Call);

	const TArray<FString> Errors = TranslateExpectingErrors(*this, *Material);
	TestTrue(TEXT("The function input rejects AG_Other, naming both aggregates"), AnyMismatchErrorOnNode(Errors, TEXT("FunctionInput"), TEXT("AG_Test"), TEXT("AG_Other")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialFunctionAggregateOutputDeclaredTypeTest,
	"Engine.Materials.FunctionAggregate.OutputDeclaredType",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialFunctionAggregateOutputDeclaredTypeTest::RunTest(const FString& Parameters)
{
	using namespace MaterialFunctionAggregateTests;

	if (!IsNewTranslatorAvailable())
	{
		AddInfo(TEXT("Skipped: legacy support is enforced for every translation (r.Material.Translator.EnforceLegacySupport)."));
		return true;
	}

	TStrongObjectPtr<UMaterialAggregate> TestAggregate = CreateTestAggregate();
	TStrongObjectPtr<UMaterialAggregate> OtherAggregate = CreateOtherAggregate();
	// The input takes AG_Other, so the output is wired to an AG_Other value while it declares AG_Test.
	TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Aggregate, OtherAggregate.Get(), TestAggregate.Get());
	TStrongObjectPtr<UMaterial> Material = CreateMaterial(true);

	UMaterialExpressionConstant* Mask = AddExpression<UMaterialExpressionConstant>(*Material);
	Mask->R = 0.25f;

	UMaterialExpressionAggregate* Make = AddMakeAggregate(*Material, OtherAggregate.Get(), Mask);
	UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, Make);
	ConnectColorToBaseColor(*Material, TestAggregate.Get(), Call);

	const TArray<FString> Errors = TranslateExpectingErrors(*this, *Material);
	TestTrue(TEXT("The function output declaring AG_Test rejects AG_Other, naming both aggregates"), AnyMismatchErrorOnNode(Errors, TEXT("FunctionOutput"), TEXT("AG_Test"), TEXT("AG_Other")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialFunctionAggregateNullInputAggregateErrorsTest,
	"Engine.Materials.FunctionAggregate.NullInputAggregateErrors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialFunctionAggregateNullInputAggregateErrorsTest::RunTest(const FString& Parameters)
{
	using namespace MaterialFunctionAggregateTests;

	if (!IsNewTranslatorAvailable())
	{
		AddInfo(TEXT("Skipped: legacy support is enforced for every translation (r.Material.Translator.EnforceLegacySupport)."));
		return true;
	}

	TStrongObjectPtr<UMaterialAggregate> TestAggregate = CreateTestAggregate();
	TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Aggregate, nullptr, nullptr);
	TStrongObjectPtr<UMaterial> Material = CreateMaterial(true);

	UMaterialExpressionConstant3Vector* Color = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	UMaterialExpressionAggregate* Make = AddMakeAggregate(*Material, TestAggregate.Get(), Color);
	UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, Make);
	ConnectColorToBaseColor(*Material, TestAggregate.Get(), Call);

	const TArray<FString> Errors = TranslateExpectingErrors(*this, *Material);
	TestTrue(TEXT("An Aggregate input without an aggregate asset errors, naming the input"), AnyErrorMentionsBoth(Errors, TEXT("Data"), TEXT("no aggregate asset")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialFunctionAggregateStaleAggregateIgnoredTest,
	"Engine.Materials.FunctionAggregate.StaleAggregateIgnored",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialFunctionAggregateStaleAggregateIgnoredTest::RunTest(const FString& Parameters)
{
	using namespace MaterialFunctionAggregateTests;

	if (!IsNewTranslatorAvailable())
	{
		AddInfo(TEXT("Skipped: legacy support is enforced for every translation (r.Material.Translator.EnforceLegacySupport)."));
		return true;
	}

	// InputAggregate is kept when InputType changes away from Aggregate, and must then have no effect.
	TStrongObjectPtr<UMaterialAggregate> TestAggregate = CreateTestAggregate();
	TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Vector3, TestAggregate.Get(), nullptr);
	TStrongObjectPtr<UMaterial> Material = CreateMaterial(true);

	UMaterialExpressionConstant3Vector* Color = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Color->Constant = FLinearColor(0.125f, 0.375f, 0.625f);

	UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, Color);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Call);

	TestNull(TEXT("A Vector3 input reports no aggregate"), Call->FunctionInputs[0].ExpressionInput->GetInputAggregate());

	const FString BaseColorLine = TranslateBaseColorLine(*this, *Material);
	TestTrue(TEXT("BaseColor reads the vector passed through the function"), AssignsColor(BaseColorLine, Color->Constant));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialFunctionAggregateLegacyTranslatorErrorsTest,
	"Engine.Materials.FunctionAggregate.LegacyTranslatorErrors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialFunctionAggregateLegacyTranslatorErrorsTest::RunTest(const FString& Parameters)
{
	using namespace MaterialFunctionAggregateTests;

	TStrongObjectPtr<UMaterialAggregate> TestAggregate = CreateTestAggregate();

	// An Aggregate input, reached through the function's output.
	{
		TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Aggregate, TestAggregate.Get(), nullptr);
		TStrongObjectPtr<UMaterial> Material = CreateMaterial(false);

		UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, nullptr);
		Material->GetEditorOnlyData()->BaseColor.Connect(0, Call);

		const TArray<FString> Errors = TranslateExpectingErrors(*this, *Material);
		TestTrue(TEXT("The legacy translator rejects an Aggregate input, naming it"), AnyErrorMentionsBoth(Errors, TEXT("Data"), TEXT("requires the new material translator")));
	}

	// An output that declares an aggregate, on a function with an ordinary input.
	{
		TStrongObjectPtr<UMaterialFunction> Function = CreatePassThroughFunction(FunctionInput_Vector3, nullptr, TestAggregate.Get());
		TStrongObjectPtr<UMaterial> Material = CreateMaterial(false);

		UMaterialExpressionConstant3Vector* Color = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
		UMaterialExpressionMaterialFunctionCall* Call = AddCall(*Material, *Function, Color);
		Material->GetEditorOnlyData()->BaseColor.Connect(0, Call);

		const TArray<FString> Errors = TranslateExpectingErrors(*this, *Material);
		TestTrue(TEXT("The legacy translator rejects an output that declares an aggregate, naming it"), AnyErrorMentionsBoth(Errors, TEXT("Result"), TEXT("requires the new material translator")));
	}

	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
