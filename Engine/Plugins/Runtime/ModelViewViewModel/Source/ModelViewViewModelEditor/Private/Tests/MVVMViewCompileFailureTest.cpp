// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Components/Widget.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MVVMBlueprintPin.h"
#include "MVVMBlueprintViewCondition.h"
#include "MVVMBlueprintViewEvent.h"
#include "MVVMDeveloperProjectSettings.h"
#include "Tests/MVVMTestBlueprintFixture.h"

#if WITH_AUTOMATION_WORKER

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMVVMOrphanedEventPinFailsCompileTest,
	"System.Plugins.MVVM.Compiler.OrphanedEventPinFailsCompile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMVVMOrphanedEventPinFailsCompileTest::RunTest(const FString& Parameters)
{
	using namespace UE::MVVM::Private;

	FTransientMVVMBlueprintFixture Fixture;
	if (!Fixture.TryInitialize(*this, TEXT("MVVMOrphanedEventPin")) || !Fixture.TryAddValueBinding(*this))
	{
		return false;
	}

	const auto CompileSilently = [&Fixture](FCompilerResultsLog& OutLog) -> UMVVMViewClass*
	{
		OutLog.bSilentMode = true;
		FKismetEditorUtilities::CompileBlueprint(Fixture.WidgetBlueprint, EBlueprintCompileOptions::SkipSave, &OutLog);
		UWidgetBlueprintGeneratedClass* WidgetClass = Cast<UWidgetBlueprintGeneratedClass>(Fixture.WidgetBlueprint->GeneratedClass);
		return WidgetClass ? WidgetClass->GetExtension<UMVVMViewClass>(false) : nullptr;
	};

	TestTrue(TEXT("A newly created view reports generation failures as errors"), Fixture.BlueprintView->ShouldReportGenerationFailuresAsErrors());

	UMVVMBlueprintViewEvent* Event = Fixture.EditorSubsystem->AddEvent(Fixture.WidgetBlueprint);
	if (!TestNotNull(TEXT("The event was added"), Event))
	{
		return false;
	}
	FString PathError;
	Fixture.EditorSubsystem->SetEventPath(Event, Fixture.EditorSubsystem->ResolvePropertyPath(Fixture.WidgetBlueprint, nullptr, TEXT("OnVisibilityChanged"), PathError), false);
	Fixture.EditorSubsystem->SetEventDestinationPath(Event, Fixture.EditorSubsystem->ResolvePropertyPath(Fixture.WidgetBlueprint, nullptr, TEXT("SetRenderOpacity"), PathError));
	if (!TestNotNull(TEXT("The event has a wrapper graph: ") + PathError, Event->GetOrCreateWrapperGraph()))
	{
		return false;
	}

	{
		FCompilerResultsLog Log;
		const UMVVMViewClass* ViewClass = CompileSilently(Log);
		TestEqual(TEXT("A widget with a valid binding and a valid event compiles without errors"), Log.NumErrors, 0);
		if (!TestNotNull(TEXT("A widget with a valid binding and a valid event has a compiled view"), ViewClass))
		{
			return false;
		}
	}

	// A saved argument whose pin no longer exists on the destination, as after the destination's parameter was renamed.
	FProperty* ViewModelValueProperty = Fixture.ViewModelClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMVVMViewBlueprintPreCompileTestViewModel, Value));
	if (!TestNotNull(TEXT("The ViewModel value property exists"), ViewModelValueProperty))
	{
		return false;
	}
	FMVVMBlueprintPropertyPath ArgumentPath;
	ArgumentPath.SetViewModelId(Fixture.ViewModelId);
	ArgumentPath.SetPropertyPath(Fixture.WidgetBlueprint, UE::MVVM::FMVVMConstFieldVariant(ViewModelValueProperty));
	Event->RemoveWrapperGraph(UMVVMBlueprintViewEvent::LeaveConversionFunctionCurrentValues);
	Event->SetPinPathNoGraphGeneration(FMVVMBlueprintPinId(TArray<FName>{ TEXT("RenamedParameter") }), ArgumentPath);

	{
		FCompilerResultsLog Log;
		const UMVVMViewClass* ViewClass = CompileSilently(Log);
		TestTrue(TEXT("The event has an orphaned pin"), Event->HasOrphanedPin());
		TestNull(TEXT("The view is not compiled while the event has an orphaned pin"), ViewClass);
		TestTrue(TEXT("An orphaned event pin is a compile error, since it drops the whole view"), Log.NumErrors > 0);
		TestEqual(TEXT("The Widget Blueprint is in an error state"), Fixture.WidgetBlueprint->Status.GetValue(), EBlueprintStatus::BS_Error);
		TestTrue(TEXT("The event reports an error"), Event->GetCompilationMessages(UMVVMBlueprintViewEvent::EMessageType::Error).Num() > 0);
	}

	// Views loaded from packages saved before the flag existed keep the legacy warning so existing content still cooks.
	Fixture.BlueprintView->SetReportGenerationFailuresAsErrors(false);
	{
		FCompilerResultsLog Log;
		const UMVVMViewClass* ViewClass = CompileSilently(Log);
		TestNull(TEXT("A legacy view is still not compiled while the event has an orphaned pin"), ViewClass);
		TestEqual(TEXT("An orphaned event pin in a legacy view is not a compile error"), Log.NumErrors, 0);
		TestTrue(TEXT("An orphaned event pin in a legacy view is a compile warning"), Log.NumWarnings > 0);
		TestNotEqual(TEXT("A legacy Widget Blueprint is not in an error state"), Fixture.WidgetBlueprint->Status.GetValue(), EBlueprintStatus::BS_Error);
		TestTrue(TEXT("The event in a legacy view reports a warning"), Event->GetCompilationMessages(UMVVMBlueprintViewEvent::EMessageType::Warning).Num() > 0);
	}
	Fixture.BlueprintView->SetReportGenerationFailuresAsErrors(true);

	// Disabling the row is the way to keep the rest of the view while the event is broken.
	Event->bCompile = false;
	{
		FCompilerResultsLog Log;
		const UMVVMViewClass* ViewClass = CompileSilently(Log);
		TestEqual(TEXT("The widget compiles without errors once the event is disabled"), Log.NumErrors, 0);
		TestNotNull(TEXT("The view is compiled again once the event is disabled"), ViewClass);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMVVMDisallowedConditionDestinationFailsCompileTest,
	"System.Plugins.MVVM.Compiler.DisallowedConditionDestinationFailsCompile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMVVMDisallowedConditionDestinationFailsCompileTest::RunTest(const FString& Parameters)
{
	using namespace UE::MVVM::Private;

	FTransientMVVMBlueprintFixture Fixture;
	if (!Fixture.TryInitialize(*this, TEXT("MVVMDisallowedConditionDestination")))
	{
		return false;
	}

	// With condition bindings off, AddCondition adds nothing and the compiler skips conditions.
	UMVVMDeveloperProjectSettings* Settings = GetMutableDefault<UMVVMDeveloperProjectSettings>();
	const bool bAllowConditionBindingBefore = Settings->bAllowConditionBinding;
	Settings->bAllowConditionBinding = true;
	ON_SCOPE_EXIT
	{
		Settings->bAllowConditionBinding = bAllowConditionBindingBefore;
	};

	FProperty* ViewModelValueProperty = Fixture.ViewModelClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMVVMViewBlueprintPreCompileTestViewModel, Value));
	UMVVMBlueprintViewCondition* Condition = Fixture.EditorSubsystem->AddCondition(Fixture.WidgetBlueprint);
	if (!TestNotNull(TEXT("The ViewModel value property exists"), ViewModelValueProperty) || !TestNotNull(TEXT("The condition was added"), Condition))
	{
		return false;
	}
	FMVVMBlueprintPropertyPath ConditionPath;
	ConditionPath.SetViewModelId(Fixture.ViewModelId);
	ConditionPath.SetPropertyPath(Fixture.WidgetBlueprint, UE::MVVM::FMVVMConstFieldVariant(ViewModelValueProperty));
	Fixture.EditorSubsystem->SetConditionPath(Condition, ConditionPath, false);
	FString PathError;
	Fixture.EditorSubsystem->SetConditionDestinationPath(Condition, Fixture.EditorSubsystem->ResolvePropertyPath(Fixture.WidgetBlueprint, nullptr, TEXT("SetRenderOpacity"), PathError));
	if (!TestNotNull(TEXT("The condition has a wrapper graph: ") + PathError, Condition->GetOrCreateWrapperGraph()))
	{
		return false;
	}

	const auto CompileSilently = [&Fixture](FCompilerResultsLog& OutLog)
	{
		OutLog.bSilentMode = true;
		FKismetEditorUtilities::CompileBlueprint(Fixture.WidgetBlueprint, EBlueprintCompileOptions::SkipSave, &OutLog);
	};

	{
		FCompilerResultsLog Log;
		CompileSilently(Log);
		TestEqual(TEXT("A condition calling an allowed function compiles without errors"), Log.NumErrors, 0);
	}

	// The picker hides a function the project does not allow, but a condition saved with one, or made by a script, keeps it.
	FMapProperty* PermissionsProperty = FindFProperty<FMapProperty>(UMVVMDeveloperProjectSettings::StaticClass(), TEXT("FieldSelectorPermissions"));
	if (!TestNotNull(TEXT("UMVVMDeveloperProjectSettings has FieldSelectorPermissions"), PermissionsProperty))
	{
		return false;
	}
	TMap<FSoftClassPath, FMVVMDeveloperProjectWidgetSettings>& Permissions =
		*PermissionsProperty->ContainerPtrToValuePtr<TMap<FSoftClassPath, FMVVMDeveloperProjectWidgetSettings>>(Settings);
	const TMap<FSoftClassPath, FMVVMDeveloperProjectWidgetSettings> PermissionsBefore = Permissions;
	ON_SCOPE_EXIT
	{
		Permissions = PermissionsBefore;
	};
	Permissions.FindOrAdd(FSoftClassPath(UWidget::StaticClass())).DisallowedFieldNames.Add(TEXT("SetRenderOpacity"));

	{
		FCompilerResultsLog Log;
		CompileSilently(Log);
		TestTrue(TEXT("A condition calling a function the project does not allow is a compile error"), Log.NumErrors > 0);
		TestTrue(TEXT("The condition reports an error"), Condition->GetCompilationMessages(UMVVMBlueprintViewCondition::EMessageType::Error).Num() > 0);
	}

	// A view saved before the check keeps its condition with a warning so existing content still cooks.
	Fixture.BlueprintView->SetReportGenerationFailuresAsErrors(false);
	{
		FCompilerResultsLog Log;
		CompileSilently(Log);
		TestEqual(TEXT("A disallowed condition destination in a legacy view is not a compile error"), Log.NumErrors, 0);
		TestNotEqual(TEXT("A legacy Widget Blueprint is not in an error state"), Fixture.WidgetBlueprint->Status.GetValue(), EBlueprintStatus::BS_Error);
		TestTrue(TEXT("The condition in a legacy view reports a warning"), Condition->GetCompilationMessages(UMVVMBlueprintViewCondition::EMessageType::Warning).Num() > 0);
	}
	Fixture.BlueprintView->SetReportGenerationFailuresAsErrors(true);

	return true;
}

#endif // WITH_AUTOMATION_WORKER
