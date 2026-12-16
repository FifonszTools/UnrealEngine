// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Editor-automation tests for the Material Parameter Validator using transient fixtures.

#include "MaterialDomain.h"
#include "Misc/AutomationTest.h"

#include "Animation/WidgetMaterialTrackUtilities.h"
#include "Bindings/ConversionLibraries/MVVMSlateBrushConversionLibrary.h"
#include "Bindings/MVVMConversionFunctionHelper.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Image.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Logging/TokenizedMessage.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "MVVMBlueprintView.h"
#include "MVVMBlueprintViewConversionFunction.h"
#include "MVVMDeveloperProjectSettings.h"
#include "MVVMWidgetBlueprintExtension_View.h"
#include "Styling/SlateBrush.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "Validation/MVVMMaterialParameterValidator.h"
#include "View/MVVMViewClass.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintExtension.h"
#include "WidgetBlueprintFactory.h"

#if WITH_AUTOMATION_WORKER

namespace UE::MVVM
{

namespace MaterialParameterValidatorTests
{
	static bool CompileAndCheck(FAutomationTestBase& Test, UWidgetBlueprint* Blueprint, int32 ExpectedErrors, int32 ExpectedWarnings, const FString& ExpectedDiagnostic)
	{
		FCompilerResultsLog Log;
		// Expected diagnostics stay local; every warning and error is checked below.
		Log.bSilentMode = true;
		FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave, &Log);

		bool bResult = Test.TestEqual(TEXT("Compile error count"), Log.NumErrors, ExpectedErrors);
		bResult &= Test.TestEqual(TEXT("Compile warning count"), Log.NumWarnings, ExpectedWarnings);
		const EMessageSeverity::Type ExpectedSeverity = ExpectedErrors > 0 ? EMessageSeverity::Error : EMessageSeverity::Warning;
		int32 DiagnosticCount = 0;
		for (const TSharedRef<FTokenizedMessage>& Message : Log.Messages)
		{
			if (Message->GetSeverity() <= EMessageSeverity::Warning)
			{
				++DiagnosticCount;
				const FString Text = Message->ToText().ToString();
				bResult &= Test.TestEqual(Text + TEXT(" severity"), Message->GetSeverity(), ExpectedSeverity);
				bResult &= Test.TestTrue(Text, !ExpectedDiagnostic.IsEmpty() && Text.Contains(ExpectedDiagnostic));
			}
		}
		bResult &= Test.TestEqual(TEXT("Captured diagnostic count"), DiagnosticCount, ExpectedErrors + ExpectedWarnings);
		return bResult;
	}

	static bool TestCompiledBinding(FAutomationTestBase& Test, UWidgetBlueprint* Blueprint)
	{
		UWidgetBlueprintGeneratedClass* GeneratedClass = Cast<UWidgetBlueprintGeneratedClass>(Blueprint->GeneratedClass);
		if (!Test.TestNotNull(TEXT("Widget Blueprint generated class"), GeneratedClass))
		{
			return false;
		}
		const UMVVMViewClass* ViewClass = GeneratedClass->GetExtension<UMVVMViewClass>();
		if (!Test.TestNotNull(TEXT("Compiled MVVM view"), ViewClass))
		{
			return false;
		}
		return Test.TestEqual(TEXT("Compiled MVVM binding count"), ViewClass->GetBindings().Num(), 1);
	}

	static bool TestBinding(FAutomationTestBase& Test, FName ParameterName, EMVVMMaterialParameterValidationMode ValidationMode, const FString& ExpectedDiagnostic)
	{
		const FName ScalarParameterName(TEXT("FixtureScalar"));
		const TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		UMaterialExpressionScalarParameter* Scalar = NewObject<UMaterialExpressionScalarParameter>(Material.Get(), NAME_None, RF_Transient);
		Scalar->Material = Material.Get();
		Scalar->ParameterName = ScalarParameterName;
		Scalar->ExpressionGUID = FGuid::NewGuid();
		Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Scalar);
		Material->UpdateCachedExpressionData();

		const UFunction* Function = UMVVMSlateBrushConversionLibrary::StaticClass()->FindFunctionByName(
			GET_FUNCTION_NAME_CHECKED(UMVVMSlateBrushConversionLibrary, Conv_SetScalarParameter));
		if (!Test.TestNotNull(TEXT("Scalar brush conversion function"), Function))
		{
			return false;
		}
		TArray<FName> Names;
		MaterialParameterValidator::EnumerateParameters(Material.Get(), Function, Names);
		if (!Test.TestEqual(TEXT("Fixture scalar count"), Names.Num(), 1)
			|| !Test.TestTrue(TEXT("Fixture contains the expected scalar"), Names.Contains(ScalarParameterName)))
		{
			return false;
		}

		const FString PackageName = TEXT("/Temp/MVVMValidatorFixture_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*PackageName);
		Package->SetFlags(RF_Transient);
		UWidgetBlueprintFactory* Factory = NewObject<UWidgetBlueprintFactory>();
		Factory->ParentClass = UUserWidget::StaticClass();
		const TStrongObjectPtr<UWidgetBlueprint> Blueprint(Cast<UWidgetBlueprint>(Factory->FactoryCreateNew(
			UWidgetBlueprint::StaticClass(), Package, *FPaths::GetBaseFilename(PackageName), RF_Transient | RF_Public, nullptr, GWarn)));
		if (!Test.TestNotNull(TEXT("Fixture Widget Blueprint"), Blueprint.Get()))
		{
			return false;
		}
		Blueprint->SetFlags(RF_Transient);
		ON_SCOPE_EXIT
		{
			// The factory creates the Blueprint as a standalone asset, which keeps it loaded after the test and lists it in the PIE compile errors.
			Blueprint->ClearFlags(RF_Public | RF_Standalone);
			Blueprint->MarkAsGarbage();
		};
		UImage* Image = Blueprint->WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("Img"));
		Blueprint->WidgetTree->RootWidget = Image;
		Image->bIsVariable = true;
		FSlateBrush Brush;
		Brush.SetResourceObject(Material.Get());
		Image->SetBrush(Brush);

		if (!CompileAndCheck(Test, Blueprint.Get(), 0, 0, FString()))
		{
			return false;
		}

		UMVVMWidgetBlueprintExtension_View* Extension = UWidgetBlueprintExtension::RequestExtension<UMVVMWidgetBlueprintExtension_View>(Blueprint.Get());
		Extension->CreateBlueprintViewInstance();
		UMVVMBlueprintView* View = Extension->GetBlueprintView();
		FMVVMBlueprintViewBinding& Binding = View->AddDefaultBinding();
		const FGuid BindingId = Binding.BindingId;
		Binding.BindingType = EMVVMBindingMode::OneTimeToDestination;
		Binding.DestinationPath.SetWidgetName(TEXT("Img"));
		const FProperty* BrushProperty = FindFProperty<FProperty>(UImage::StaticClass(), TEXT("Brush"));
		if (!Test.TestNotNull(TEXT("Image brush property"), BrushProperty))
		{
			return false;
		}
		Binding.DestinationPath.AppendPropertyPath(Blueprint.Get(), FMVVMConstFieldVariant(BrushProperty));

		UMVVMBlueprintViewConversionFunction* Conversion = NewObject<UMVVMBlueprintViewConversionFunction>(Blueprint.Get(), NAME_None, RF_Transient);
		Binding.Conversion.SourceToDestinationConversion = Conversion;
		Conversion->InitializeFromFunction(Blueprint.Get(), ConversionFunctionHelper::CreateWrapperName(Binding, true), Function);
		const FMVVMBlueprintPinId BrushPinId(TArray<FName>{ TEXT("Brush") });
		if (!Test.TestNotNull(TEXT("Conversion brush input"), Conversion->GetOrCreateGraphPin(Blueprint.Get(), BrushPinId)))
		{
			return false;
		}
		Conversion->SetGraphPin(Blueprint.Get(), BrushPinId, Binding.DestinationPath);
		const UEdGraphPin* BrushPin = Conversion->GetOrCreateGraphPin(Blueprint.Get(), BrushPinId);
		if (!Test.TestEqual(TEXT("Brush input is bound to the destination"), BrushPin->LinkedTo.Num(), 1))
		{
			return false;
		}

		UEdGraphPin* NamePin = Conversion->GetOrCreateGraphPin(Blueprint.Get(), FMVVMBlueprintPinId(TArray<FName>{ TEXT("ParameterName") }));
		UEdGraphPin* ValuePin = Conversion->GetOrCreateGraphPin(Blueprint.Get(), FMVVMBlueprintPinId(TArray<FName>{ TEXT("Value") }));
		if (!Test.TestNotNull(TEXT("Conversion parameter-name input"), NamePin)
			|| !Test.TestNotNull(TEXT("Conversion value input"), ValuePin))
		{
			return false;
		}
		NamePin->GetSchema()->TrySetDefaultValue(*NamePin, ParameterName.ToString());
		ValuePin->GetSchema()->TrySetDefaultValue(*ValuePin, TEXT("1.0"));
		Conversion->SavePinValues(Blueprint.Get());
		if (!Test.TestEqual(TEXT("Literal parameter name"), FName(*NamePin->DefaultValue), ParameterName)
			|| !Test.TestEqual(TEXT("Parameter name is not bound"), NamePin->LinkedTo.Num(), 0)
			|| !Test.TestEqual(TEXT("Literal scalar value"), ValuePin->DefaultValue, FString(TEXT("1.0")))
			|| !Test.TestEqual(TEXT("Scalar value is not bound"), ValuePin->LinkedTo.Num(), 0))
		{
			return false;
		}

		const UMaterialInterface* ResolvedMaterial = nullptr;
		MaterialParameterValidator::EEdgeCaseScenario Scenario;
		MaterialParameterValidator::ResolveMaterialForBinding(Function, Binding.DestinationPath, nullptr,
			Blueprint->WidgetTree, Blueprint->SkeletonGeneratedClass, Blueprint.Get(), ResolvedMaterial, Scenario);
		if (!Test.TestTrue(TEXT("Binding resolves the fixture material"), ResolvedMaterial == Material.Get()))
		{
			return false;
		}

		const TGuardValue<EMVVMMaterialParameterValidationMode> Mode(
			GetMutableDefault<UMVVMDeveloperProjectSettings>()->MaterialParameterValidationMode, ValidationMode);
		const int32 ExpectedErrors = !ExpectedDiagnostic.IsEmpty() && ValidationMode == EMVVMMaterialParameterValidationMode::Error ? 1 : 0;
		const int32 ExpectedWarnings = !ExpectedDiagnostic.IsEmpty() && ValidationMode == EMVVMMaterialParameterValidationMode::Warn ? 1 : 0;
		bool bResult = CompileAndCheck(Test, Blueprint.Get(), ExpectedErrors, ExpectedWarnings, ExpectedDiagnostic);
		bResult &= Test.TestEqual(TEXT("Binding error count"), View->GetBindingMessages(BindingId, EBindingMessageType::Error).Num(), ExpectedErrors);
		bResult &= Test.TestEqual(TEXT("Binding warning count"), View->GetBindingMessages(BindingId, EBindingMessageType::Warning).Num(), ExpectedWarnings);
		if (ExpectedErrors == 0)
		{
			bResult &= TestCompiledBinding(Test, Blueprint.Get());
		}
		return bResult;
	}
}

// Valid binding compiles clean.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidatorValidBindingTest,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.ValidBinding",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidatorValidBindingTest::RunTest(const FString& /*Parameters*/)
{
	return MaterialParameterValidatorTests::TestBinding(*this, TEXT("FixtureScalar"), EMVVMMaterialParameterValidationMode::Error, FString());
}


// Typo'd ParameterName fails compile in Error mode.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidatorTypoTest,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.Typo",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidatorTypoTest::RunTest(const FString& /*Parameters*/)
{
	return MaterialParameterValidatorTests::TestBinding(*this, TEXT("FixtureScalra"), EMVVMMaterialParameterValidationMode::Error,
		TEXT("Material parameter 'FixtureScalra' not found"));
}


// Off mode emits no diagnostics for a typo.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidatorOffModeTest,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.OffMode",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidatorOffModeTest::RunTest(const FString& /*Parameters*/)
{
	return MaterialParameterValidatorTests::TestBinding(*this, TEXT("FixtureScalra"), EMVVMMaterialParameterValidationMode::Off, FString());
}


// Warn mode demotes a typo error to a warning.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidatorWarnModeDemoteTest,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.WarnModeDemote",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidatorWarnModeDemoteTest::RunTest(const FString& /*Parameters*/)
{
	return MaterialParameterValidatorTests::TestBinding(*this, TEXT("FixtureScalra"), EMVVMMaterialParameterValidationMode::Warn,
		TEXT("Material parameter 'FixtureScalra' not found"));
}


// An unset ParameterName on a resolved material fails compilation in Error mode.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidatorUnsetNameErrorTest,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.UnsetNameError",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidatorUnsetNameErrorTest::RunTest(const FString& /*Parameters*/)
{
	return MaterialParameterValidatorTests::TestBinding(*this, NAME_None, EMVVMMaterialParameterValidationMode::Error,
		TEXT("Material parameter name is not set"));
}


// Warn mode demotes an unset-name error to a warning.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidatorUnsetNameWarnTest,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.UnsetNameWarn",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidatorUnsetNameWarnTest::RunTest(const FString& /*Parameters*/)
{
	return MaterialParameterValidatorTests::TestBinding(*this, NAME_None, EMVVMMaterialParameterValidationMode::Warn,
		TEXT("Material parameter name is not set"));
}


// Off mode emits no diagnostics for an unset name.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidatorUnsetNameOffTest,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.UnsetNameOff",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidatorUnsetNameOffTest::RunTest(const FString& /*Parameters*/)
{
	return MaterialParameterValidatorTests::TestBinding(*this, NAME_None, EMVVMMaterialParameterValidationMode::Off, FString());
}

// Regression: GetMaterialHandle must resolve a 3-segment path that crosses a
// nested UserWidget boundary (Outer.Inner.Brush) at design/compile time.  The
// outer widget's FObjectProperty pointing at the inner UserWidget is null on
// PreCompile template instances because Initialize() has not run.  Without the
// WITH_EDITOR archetype-tree fallback in GetPropertyValueByPath, any valid MVVM
// binding of this form silently emits a "no resolvable design-time material"
// false-positive at compile time.
//
// Fixture topology: inner WBP (UImage "Img", bIsVariable) nested inside outer
// WBP as child widget "Inner" (bIsVariable).  Path: ["Inner", "Img", "Brush"].
//
// Precondition B (Inner null on uninitialized outer template) is asserted:
// if it fails the fixture doesn't reproduce the regression and a PASS means nothing.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMMaterialParameterValidator_NestedUserWidgetPath,
	"System.Plugins.MVVM.MaterialParameterPicker.Validator.NestedUserWidgetPath",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMVVMMaterialParameterValidator_NestedUserWidgetPath::RunTest(const FString& /*Parameters*/)
{
	auto MakeTransientWBP = [&](const FString& Suffix) -> UWidgetBlueprint*
	{
		const FString PkgName = FString::Printf(TEXT("/Temp/MVVMNestedPathFixture_%s_%s"),
			*Suffix, *FGuid::NewGuid().ToString(EGuidFormats::Digits));

		UWidgetBlueprintFactory* Factory = NewObject<UWidgetBlueprintFactory>();
		Factory->ParentClass               = UUserWidget::StaticClass();

		UPackage* Pkg = CreatePackage(*PkgName);
		Pkg->SetFlags(RF_Transient);

		return Cast<UWidgetBlueprint>(Factory->FactoryCreateNew(
			UWidgetBlueprint::StaticClass(), Pkg,
			*FPaths::GetBaseFilename(PkgName),
			RF_Transient | RF_Public, nullptr, GWarn));
	};

	// --- Inner widget: UImage "Img" (bIsVariable, material on brush) ----------
	UWidgetBlueprint* InnerWBP = MakeTransientWBP(TEXT("Inner"));
	if (!TestNotNull(TEXT("Inner WBP created"), InnerWBP))
	{
		return false;
	}

	UImage* Img = InnerWBP->WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("Img"));
	InnerWBP->WidgetTree->RootWidget = Img;
	Img->bIsVariable = true;

	// Material on the archetype brush for the 3-segment fallback path.
	FSlateBrush Brush;
	Brush.SetResourceObject(UMaterial::GetDefaultMaterial(MD_Surface));
	Img->SetBrush(Brush);

	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(InnerWBP);
	FKismetEditorUtilities::CompileBlueprint(InnerWBP, EBlueprintCompileOptions::SkipGarbageCollection);

	UWidgetBlueprintGeneratedClass* InnerGenClass =
		Cast<UWidgetBlueprintGeneratedClass>(InnerWBP->GeneratedClass);
	if (!TestNotNull(TEXT("Inner Blueprint compiled"), InnerGenClass))
	{
		return false;
	}

	// --- Outer widget: hosts Inner as a named child widget "Inner" (bIsVariable) --
	UWidgetBlueprint* OuterWBP = MakeTransientWBP(TEXT("Outer"));
	if (!TestNotNull(TEXT("Outer WBP created"), OuterWBP))
	{
		return false;
	}

	// bIsVariable=true: the compiler emits an FObjectProperty "Inner" on the
	// outer generated class; Initialize() wires it at runtime, but the
	// uninitialized template leaves it null.
	UUserWidget* InnerSlot = OuterWBP->WidgetTree->ConstructWidget<UUserWidget>(
		InnerGenClass, TEXT("Inner"));
	OuterWBP->WidgetTree->RootWidget = InnerSlot;
	InnerSlot->bIsVariable = true;

	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(OuterWBP);
	FKismetEditorUtilities::CompileBlueprint(OuterWBP, EBlueprintCompileOptions::SkipGarbageCollection);

	UWidgetBlueprintGeneratedClass* OuterGenClass =
		Cast<UWidgetBlueprintGeneratedClass>(OuterWBP->GeneratedClass);
	if (!TestNotNull(TEXT("Outer Blueprint compiled"), OuterGenClass))
	{
		return false;
	}

	// Uninitialized outer template: simulates the design-time PreCompile state.
	UUserWidget* Template = NewObject<UUserWidget>(
		GetTransientPackage(), OuterGenClass, NAME_None, RF_Transient);

	// Precondition A: "Inner" FObjectProperty exists on the outer generated class.
	const FObjectProperty* InnerProp = FindFProperty<FObjectProperty>(OuterGenClass, TEXT("Inner"));
	if (!TestNotNull(TEXT("'Inner' FObjectProperty exists on outer generated class"), InnerProp))
	{
		return false;
	}

	// Precondition B: "Inner" is null on the uninitialized template.
	// If this fails, the fixture doesn't reproduce the regression and a PASS means nothing.
	if (!TestNull(
		TEXT("'Inner' is null on uninitialized outer template (regression precondition)"),
		Cast<UUserWidget>(InnerProp->GetObjectPropertyValue_InContainer(Template))))
	{
		return false;
	}

	// 3-segment path crosses the widget boundary via the archetype-tree fallback.
	const TArray<FName> Path = { TEXT("Inner"), TEXT("Img"), TEXT("Brush") };
	const FWidgetMaterialHandle Handle =
		WidgetMaterialTrackUtilities::GetMaterialHandleWithWidgetTraversal(Template, Path);

	TestTrue(
		TEXT("Handle resolves cross-boundary path via archetype-tree fallback"),
		Handle.IsValid());

	return true;
}

} // namespace UE::MVVM

#endif // WITH_AUTOMATION_WORKER
