// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#include "MVVMBlueprintView.h"
#include "MVVMBlueprintViewBinding.h"
#include "MVVMBlueprintViewModelContext.h"
#include "MVVMEditorSubsystem.h"
#include "Tests/MVVMTestBlueprintFixture.h"
#include "Tests/MVVMViewBlueprintPreCompileTest.h"
#include "Types/MVVMExecutionMode.h"
#include "UObject/UObjectGlobals.h"
#include "View/MVVMView.h"
#include "View/MVVMViewClass.h"

#if WITH_AUTOMATION_WORKER

/**
 * A binding disabled in the editor is compiled but must not execute at runtime:
 * neither when the ViewModel is assigned manually nor when the ViewModel broadcasts a FieldNotify.
 * The enabled case is the control: the same setup propagates the value.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMVVMDisabledBindingTest, "System.Plugins.MVVM.View.DisabledBinding", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMVVMDisabledBindingTest::RunTest(const FString& Parameters)
{
	for (const bool bEnabled : { true, false })
	{
		const FString Context = bEnabled ? TEXT("Enabled binding") : TEXT("Disabled binding");

		UE::MVVM::Private::FTransientMVVMBlueprintFixture Fixture;
		if (!Fixture.TryInitialize(*this, TEXT("MVVMDisabledBindingTest")))
		{
			return false;
		}
		Fixture.ViewModelContext->CreationType = EMVVMBlueprintViewModelContextCreationType::Manual;
		const FName ViewModelName = Fixture.ViewModelContext->GetViewModelName();
		if (!Fixture.TryAddValueBinding(*this))
		{
			return false;
		}

		TArrayView<FMVVMBlueprintViewBinding> Bindings = Fixture.BlueprintView->GetBindings();
		if (!TestEqual(*FString::Printf(TEXT("%s: the widget has one binding"), *Context), Bindings.Num(), 1))
		{
			return false;
		}
		Fixture.EditorSubsystem->SetEnabledForBinding(Fixture.WidgetBlueprint, Bindings[0], bEnabled);
		// The preview widget is not design time: without an override, the project default execution mode could delay the binding.
		Fixture.EditorSubsystem->OverrideExecutionModeForBinding(Fixture.WidgetBlueprint, Bindings[0], EMVVMExecutionMode::Immediate);

		UE::MVVM::Private::FScopedConstructedView ScopedView;
		if (!ScopedView.TryConstruct(*this, Fixture.CompileWidget(*this), TEXT("MVVMDisabledBindingTestWidgetInstance")))
		{
			return false;
		}

		const TArrayView<const FMVVMViewClass_Binding> ClassBindings = ScopedView.ViewClass->GetBindings();
		if (!TestEqual(*FString::Printf(TEXT("%s: the binding is compiled"), *Context), ClassBindings.Num(), 1))
		{
			return false;
		}
		TestEqual(*FString::Printf(TEXT("%s: the compiled binding keeps the enabled state"), *Context), ClassBindings[0].IsEnabledByDefault(), bEnabled);

		UMVVMViewBlueprintPreCompileTestWidget* Widget = Cast<UMVVMViewBlueprintPreCompileTestWidget>(ScopedView.Widget);
		if (!TestNotNull(*FString::Printf(TEXT("%s: the widget is of the test widget class"), *Context), Widget))
		{
			return false;
		}

		UMVVMViewBlueprintPreCompileTestViewModel* ViewModel = NewObject<UMVVMViewBlueprintPreCompileTestViewModel>(GetTransientPackage(), Fixture.ViewModelClass);
		ViewModel->Value = 7;
		if (!TestTrue(*FString::Printf(TEXT("%s: the ViewModel is assigned manually"), *Context), ScopedView.View->SetViewModel(ViewModelName, ViewModel)))
		{
			return false;
		}
		TestEqual(*FString::Printf(TEXT("%s: assigning the ViewModel executes the binding"), *Context), Widget->Value, bEnabled ? 7 : 0);

		ViewModel->SetValue(9);
		TestEqual(*FString::Printf(TEXT("%s: a FieldNotify broadcast executes the binding"), *Context), Widget->Value, bEnabled ? 9 : 0);
	}
	return true;
}

#endif // WITH_AUTOMATION_WORKER
