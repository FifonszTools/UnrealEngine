// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_PYTHON && WITH_EDITOR

#include "Containers/UnrealString.h"
#include "IPythonScriptPlugin.h"
#include "PythonScriptTypes.h"

BEGIN_DEFINE_SPEC(
	FPythonEnumContainerSpec,
	"Python.EnumContainers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

	void RunPython(const TCHAR* What, const TCHAR* Body)
	{
		IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
		if (!TestTrue(TEXT("Python is initialized"), Python && Python->IsPythonInitialized()))
		{
			return;
		}
		FPythonCommandEx PythonCommand;
		PythonCommand.ExecutionMode = EPythonCommandExecutionMode::ExecuteFile;
		PythonCommand.Command = FString::Printf(TEXT(
			"exec('''\n"
			"import unreal\n"
			"E = unreal.PyTestUInt16Enum\n"
			"s = unreal.PyTestUInt16EnumContainerStruct()\n"
			"%s\n"
			"''', {})\n"), Body);
		if (!Python->ExecPythonCommandEx(PythonCommand))
		{
			AddError(FString::Printf(TEXT("%s: %s"), What, *PythonCommand.CommandResult));
		}
	}

END_DEFINE_SPEC(FPythonEnumContainerSpec)

void FPythonEnumContainerSpec::Define()
{
	It(TEXT("Keeps each element of an array of a uint16 enum"), [this]()
	{
		RunPython(TEXT("Array"), TEXT(
			"s.array = [E.ONE, E.WIDE, E.ONE]\n"
			"values = [v.value for v in s.array]\n"
			"if values != [1, 256, 1]:\n"
			"\traise AssertionError(values)"));
	});

	It(TEXT("Keeps each element of a set of a uint16 enum"), [this]()
	{
		RunPython(TEXT("Set"), TEXT(
			"s.set = {E.ONE, E.WIDE}\n"
			"values = sorted(v.value for v in s.set)\n"
			"if values != [1, 256]:\n"
			"\traise AssertionError(values)"));
	});

	It(TEXT("Keeps each key of a map keyed by a uint16 enum"), [this]()
	{
		RunPython(TEXT("Map"), TEXT(
			"s.map = {E.ONE: 10, E.WIDE: 20}\n"
			"values = sorted((k.value, v) for k, v in s.map.items())\n"
			"if values != [(1, 10), (256, 20)]:\n"
			"\traise AssertionError(values)"));
	});

	It(TEXT("Casting a native uint16 enum array to its own enum type keeps it"), [this]()
	{
		RunPython(TEXT("Cast"), TEXT(
			"s.array = [E.WIDE]\n"
			"cast = unreal.Array.cast(E, s.array)\n"
			"values = [v.value for v in cast]\n"
			"if values != [256]:\n"
			"\traise AssertionError(values)"));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_PYTHON && WITH_EDITOR
