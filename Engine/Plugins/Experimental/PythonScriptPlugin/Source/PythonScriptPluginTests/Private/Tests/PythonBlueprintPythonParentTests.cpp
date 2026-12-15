// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "IPythonScriptPlugin.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "PythonScriptTypes.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_AUTOMATION_TESTS

namespace UE::PythonScriptPlugin::Tests::BlueprintPythonParent
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Defines the Python parent class and returns it, or null (and why) when Python can't run. */
	static UClass* DefinePythonParent(FAutomationTestBase& Test)
	{
		IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
		if (Python == nullptr || !Python->IsPythonAvailable())
		{
			Test.AddInfo(TEXT("Python is not available."));
			return nullptr;
		}

		FPythonCommandEx Command;
		Command.ExecutionMode = EPythonCommandExecutionMode::ExecuteFile;
		Command.Command = TEXT(
			"import unreal\n"
			"@unreal.uclass()\n"
			"class PyBlueprintParentTestActor(unreal.Actor):\n"
			"    pass\n");
		if (!Test.TestTrue(FString::Printf(TEXT("The Python parent is defined [%s]"), *Command.CommandResult), Python->ExecPythonCommandEx(Command)))
		{
			return nullptr;
		}
		UClass* PythonParent = FindFirstObject<UClass>(TEXT("PyBlueprintParentTestActor"), EFindFirstObjectOptions::None);
		Test.TestNotNull(TEXT("The Python parent class is found"), PythonParent);
		return PythonParent;
	}

	static UBlueprint* CreateBlueprint(UClass* InParentClass, const TCHAR* InName)
	{
		UPackage* Package = CreatePackage(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), *FString::Printf(TEXT("/Temp/%s"), InName)).ToString());
		Package->SetFlags(RF_Transient);
		return FKismetEditorUtilities::CreateBlueprint(InParentClass, Package, InName, BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
	}

	/** Returns the Python type name of the class default object of the given class, as seen from Python. */
	static FString GetPythonTypeNameOfDefaultObject(FAutomationTestBase& Test, const UClass* InClass)
	{
		FPythonCommandEx Command;
		Command.ExecutionMode = EPythonCommandExecutionMode::EvaluateStatement;
		Command.Command = FString::Printf(TEXT("type(unreal.get_default_object(unreal.load_object(None, '%s'))).__name__"), *InClass->GetPathName());
		Test.TestTrue(FString::Printf(TEXT("Python wraps the class default object [%s]"), *Command.CommandResult), IPythonScriptPlugin::Get()->ExecPythonCommandEx(Command));
		return Command.CommandResult;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPythonBlueprintPythonParentTest, "System.Plugins.PythonScriptPlugin.BlueprintPythonParent.UsesParentType", UE::PythonScriptPlugin::Tests::BlueprintPythonParent::TestFlags)
bool FPythonBlueprintPythonParentTest::RunTest(const FString& Parameters)
{
	using namespace UE::PythonScriptPlugin::Tests::BlueprintPythonParent;

	UClass* PythonParent = DefinePythonParent(*this);
	if (PythonParent == nullptr)
	{
		return true;
	}

	UBlueprint* Blueprint = CreateBlueprint(PythonParent, TEXT("PyBlueprintParentTestChild"));
	if (!TestNotNull(TEXT("The Blueprint is created and compiled"), Blueprint ? Blueprint->GeneratedClass.Get() : nullptr))
	{
		return false;
	}

	// Python can't build a type for a class whose parent was defined in Python, so the Blueprint must use its parent's type, not fail
	TestEqual(TEXT("A Blueprint with a Python parent uses its parent's type"), GetPythonTypeNameOfDefaultObject(*this, Blueprint->GeneratedClass), FString(TEXT("'PyBlueprintParentTestActor'")));

	Blueprint->MarkAsGarbage();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPythonBlueprintReparentOntoPythonTest, "System.Plugins.PythonScriptPlugin.BlueprintPythonParent.ReparentDropsOldType", UE::PythonScriptPlugin::Tests::BlueprintPythonParent::TestFlags)
bool FPythonBlueprintReparentOntoPythonTest::RunTest(const FString& Parameters)
{
	using namespace UE::PythonScriptPlugin::Tests::BlueprintPythonParent;

	// With on-demand wrapping off a Blueprint never gets its own type, so there is nothing to drop
	const IConsoleVariable* WrapOnDemand = IConsoleManager::Get().FindConsoleVariable(TEXT("Engine.Python.WrapBlueprintClassesOnDemand"));
	if (WrapOnDemand == nullptr || !WrapOnDemand->GetBool())
	{
		AddInfo(TEXT("Engine.Python.WrapBlueprintClassesOnDemand is off."));
		return true;
	}

	UClass* PythonParent = DefinePythonParent(*this);
	if (PythonParent == nullptr)
	{
		return true;
	}

	UBlueprint* Blueprint = CreateBlueprint(AActor::StaticClass(), TEXT("PyBlueprintReparentTest"));
	if (!TestNotNull(TEXT("The Blueprint is created and compiled"), Blueprint ? Blueprint->GeneratedClass.Get() : nullptr))
	{
		return false;
	}

	TestEqual(TEXT("Before the reparent the Blueprint has its own type"), GetPythonTypeNameOfDefaultObject(*this, Blueprint->GeneratedClass), FString(TEXT("'PyBlueprintReparentTest_C'")));

	Blueprint->ParentClass = PythonParent;
	FKismetEditorUtilities::CompileBlueprint(Blueprint);

	// The type built before the reparent must not stay registered, or Python would keep using it
	TestEqual(TEXT("After the reparent onto a Python class it uses the Python parent's type"), GetPythonTypeNameOfDefaultObject(*this, Blueprint->GeneratedClass), FString(TEXT("'PyBlueprintParentTestActor'")));

	Blueprint->MarkAsGarbage();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
