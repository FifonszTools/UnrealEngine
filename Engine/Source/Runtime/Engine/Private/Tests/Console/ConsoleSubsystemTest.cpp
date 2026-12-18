// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Console/ConsoleSubsystem.h"

#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Blueprint/ScriptExceptionCapture.h"

namespace
{
	// The tools dispatch on the live engine subsystem, which exists in every non-Shipping editor.
	UConsoleSubsystem& Console()
	{
		UConsoleSubsystem* Subsystem = GEngine ? GEngine->GetEngineSubsystem<UConsoleSubsystem>() : nullptr;
		check(Subsystem);
		return *Subsystem;
	}

	TSharedPtr<FJsonObject> ParseJsonObject(const FString& JsonString)
	{
		TSharedPtr<FJsonObject> JsonObject;
		if (JsonString.IsEmpty())
		{
			return nullptr;
		}
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
		FJsonSerializer::Deserialize(Reader, JsonObject);
		return JsonObject;
	}

	template<typename CVarTypeT>
	struct FCVarTestFixture
	{
		FCVarTestFixture(const CVarTypeT& InitialValue) :
			CVarNamespace(TEXT("toolset.")),
			CVarName(FString::Printf(TEXT("%stest.Test%s"), *CVarNamespace, GetTypeSuffix())),
			CVar(*CVarName, InitialValue, TEXT("A test cvar."))
		{
			// TAutoConsoleVariable destruction leaves the object in the registry with
			// ECVF_Unregistered set, and re-registration of the same name/type keeps
			// the previous value (see FConsoleManager::AddConsoleObject). Force the
			// requested initial value so each test starts from a known state.
			CVar->AsVariable()->Set(*LexToString(InitialValue), ECVF_SetByConsole);
		}

		// Per-type suffix so fixtures of different types don't collide on the same name.
		// TAutoConsoleVariable's destructor leaves the object in the registry with
		// ECVF_Unregistered (bKeepCVarObject=true), and a same-name re-registration
		// with a different type returns the original — clobbering the new type.
		static const TCHAR* GetTypeSuffix()
		{
			if constexpr (std::is_same_v<CVarTypeT, bool>)    return TEXT("Bool");
			else if constexpr (std::is_same_v<CVarTypeT, int>)     return TEXT("Int");
			else if constexpr (std::is_same_v<CVarTypeT, float>)   return TEXT("Float");
			else if constexpr (std::is_same_v<CVarTypeT, FString>) return TEXT("String");
			else return TEXT("Other");
		}

		TSharedPtr<FJsonObject> FindCVarJsonData() const
		{
			TSharedPtr<FJsonObject> CVarJsonData =
				ParseJsonObject(Console().SearchCVars(CVarNamespace));
			if (!CVarJsonData)
			{
				return nullptr;
			}
			const TSharedPtr<FJsonObject>* CommandJson = nullptr;
			CVarJsonData->TryGetObjectField(CVarName, CommandJson);
			return CommandJson ? *CommandJson : nullptr;
		}

		FString CVarNamespace;
		FString CVarName;
		TAutoConsoleVariable<CVarTypeT> CVar;
	};

	// Registers a variable for one test and deletes it afterwards. TAutoConsoleVariable would leave it unregistered
	// with its value and set-by kept, so a rerun in the same session would not start from the constructor.
	struct FScopedListedCVar
	{
		template<typename ValueT>
		FScopedListedCVar(const TCHAR* InName, ValueT DefaultValue, uint32 Flags = ECVF_Default)
			: Name(InName)
			, Variable(IConsoleManager::Get().RegisterConsoleVariable(InName, DefaultValue, TEXT("A listed cvar."), Flags))
		{
		}

		~FScopedListedCVar()
		{
			IConsoleManager::Get().UnregisterConsoleObject(*Name, /*bKeepState=*/false);
		}

		FScopedListedCVar(const FScopedListedCVar&) = delete;
		FScopedListedCVar& operator=(const FScopedListedCVar&) = delete;

		FString Name;
		IConsoleVariable* Variable;
	};

	const FConsoleVariableListEntry* FindListedEntry(const TArray<FConsoleVariableListEntry>& Entries, const FString& Name)
	{
		return Entries.FindByPredicate([&Name](const FConsoleVariableListEntry& Entry)
		{
			return Entry.Name == Name;
		});
	}
}

BEGIN_DEFINE_SPEC(FConsoleSubsystemSpec, "AIAssistant.Toolsets.ConsoleSubsystem",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FConsoleSubsystemSpec)

void FConsoleSubsystemSpec::Define()
{
	It(TEXT("Can find a bool cvar"), [this]()
	{
		FCVarTestFixture<bool> Fixture(true);
		TSharedPtr<FJsonObject> CommandJson = Fixture.FindCVarJsonData();
		TestTrue("CVar", CommandJson.IsValid());
		if (!CommandJson)
		{
			return;
		}
		TestEqual("CVar", CommandJson->GetStringField(
			FString(TEXT("help"))), Fixture.CVar->GetHelp());
		bool Value = false;
		TestTrue("CVar", CommandJson->TryGetBoolField(
			FString(TEXT("value")), Value));
		TestEqual("CVar", Value, Fixture.CVar->AsVariable()->GetBool());
	});

	It(TEXT("Can find an int cvar"), [this]()
	{
		FCVarTestFixture<int> Fixture(5);
		TSharedPtr<FJsonObject> CommandJson = Fixture.FindCVarJsonData();
		TestTrue("CVar", CommandJson.IsValid());
		if (!CommandJson)
		{
			return;
		}
		TestEqual("CVar", CommandJson->GetStringField(
			FString(TEXT("help"))), Fixture.CVar->GetHelp());
		int32 Value = 0;
		TestTrue("CVar", CommandJson->TryGetNumberField(FString(TEXT("value")), Value));
		TestEqual("CVar", Value, Fixture.CVar->AsVariable()->GetInt());
	});

	It(TEXT("Can find an float cvar"), [this]()
	{
		FCVarTestFixture<float> Fixture(5.0);
		TSharedPtr<FJsonObject> CommandJson = Fixture.FindCVarJsonData();
		TestTrue("CVar", CommandJson.IsValid());
		if (!CommandJson)
		{
			return;
		}
		TestEqual("CVar", CommandJson->GetStringField(
			FString(TEXT("help"))), Fixture.CVar->GetHelp());
		float Value = 0;
		TestTrue("CVar", CommandJson->TryGetNumberField(
			FString(TEXT("value")), Value));
		TestEqual("CVar", Value, Fixture.CVar->AsVariable()->GetFloat());
	});

	It(TEXT("Can find an string cvar"), [this]()
	{
		FCVarTestFixture<FString> Fixture(TEXT("testy"));
		TSharedPtr<FJsonObject> CommandJson = Fixture.FindCVarJsonData();
		TestTrue("CVar", CommandJson.IsValid());
		if (!CommandJson)
		{
			return;
		}
		TestEqual("CVar", CommandJson->GetStringField(
			FString(TEXT("help"))), Fixture.CVar->GetHelp());
		FString Value;
		TestTrue("CVar", CommandJson->TryGetStringField(
			FString(TEXT("value")), Value));
		TestEqual("CVar", Value, Fixture.CVar->AsVariable()->GetString());
	});

	It(TEXT("Can get default values from cvars"), [this]()
	{
		IConsoleManager& ConsoleManager = IConsoleManager::Get();
		FString CVarName(TEXT("toolset.test.TestBit"));
		static uint8 Force0Mask[1] = { 0 };
		static uint8 Force1Mask[1] = { 0 };
		const uint32 BitNumber = 0;
		IConsoleVariable* CVar = ConsoleManager.RegisterConsoleVariableBitRef(
			*CVarName, TEXT("MyFlag"), BitNumber, Force0Mask, Force1Mask, TEXT("Test"));
		TestTrue("CVar", !Console().SearchCVars(CVarName).IsEmpty());
		ConsoleManager.UnregisterConsoleObject(CVar);
	});


	It(TEXT("Skips disabled cvar"), [this]()
	{
		FString CVarName(TEXT("toolset.test.TestDisabled"));
		TAutoConsoleVariable<bool> CVar(*CVarName, true, TEXT("A disabled cvar."), ECVF_Unregistered);
		FString CVarJsonString = Console().SearchCVars(CVarName);
		TSharedPtr<FJsonObject> CVarJsonData = ParseJsonObject(CVarJsonString);
		TestTrue("CVar", CVarJsonData.IsValid());
		TestEqual("CVar", CVarJsonData->Values.Num(), 0);
	});

	It(TEXT("ListConsoleVariables lists variables with their name, help, value and type, sorted by name"), [this]()
	{
		FScopedListedCVar StringVar(TEXT("toolset.list.type.String"), TEXT("hello"));
		FScopedListedCVar IntVar(TEXT("toolset.list.type.Int"), 42);
		FScopedListedCVar FloatVar(TEXT("toolset.list.type.Float"), 1.5f);
		FScopedListedCVar BoolVar(TEXT("toolset.list.type.Bool"), true);

		const TArray<FConsoleVariableListEntry> Entries = Console().ListConsoleVariables(TEXT("toolset.list.type."));
		if (Entries.Num() != 4)
		{
			AddError(FString::Printf(TEXT("Expected 4 entries, got %d"), Entries.Num()));
			return;
		}

		const FString ExpectedNames[] = { BoolVar.Name, FloatVar.Name, IntVar.Name, StringVar.Name };
		const TCHAR* ExpectedValues[] = { TEXT("true"), TEXT("1.5"), TEXT("42"), TEXT("hello") };
		const EConsoleVariableValueType ExpectedTypes[] = {
			EConsoleVariableValueType::Bool, EConsoleVariableValueType::Float, EConsoleVariableValueType::Int, EConsoleVariableValueType::String };
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			const FConsoleVariableListEntry& Entry = Entries[Index];
			TestEqual(TEXT("Name (sorted)"), Entry.Name, ExpectedNames[Index]);
#if UE_WITH_CVAR_HELP_TEXT
			TestEqual(Entry.Name + TEXT(" help"), Entry.Help, FString(TEXT("A listed cvar.")));
#endif
			TestEqual(Entry.Name + TEXT(" value"), Entry.Value, FString(ExpectedValues[Index]));
			TestTrue(Entry.Name + TEXT(" type"), Entry.ValueType == ExpectedTypes[Index]);
			TestFalse(Entry.Name + TEXT(" read-only"), Entry.bReadOnly);
			TestFalse(Entry.Name + TEXT(" cheat"), Entry.bCheat);
			TestEqual(Entry.Name + TEXT(" set by"), Entry.SetBy, FString(TEXT("Constructor")));
		}
	});

	It(TEXT("ListConsoleVariables reports read-only and cheat variables"), [this]()
	{
		FScopedListedCVar ReadOnlyVar(TEXT("toolset.list.flags.ReadOnly"), 7, ECVF_ReadOnly);
		FScopedListedCVar CheatVar(TEXT("toolset.list.flags.Cheat"), 7, ECVF_Cheat);
		FScopedListedCVar PlainVar(TEXT("toolset.list.flags.Plain"), 7);

		const TArray<FConsoleVariableListEntry> Entries = Console().ListConsoleVariables(TEXT("toolset.list.flags."));

		const FConsoleVariableListEntry* ReadOnlyEntry = FindListedEntry(Entries, ReadOnlyVar.Name);
		if (ReadOnlyEntry == nullptr)
		{
			AddError(TEXT("The read-only variable is not listed"));
			return;
		}
		TestTrue(TEXT("Read-only variable is read-only"), ReadOnlyEntry->bReadOnly);
		TestFalse(TEXT("Read-only variable is not a cheat"), ReadOnlyEntry->bCheat);

		const FConsoleVariableListEntry* PlainEntry = FindListedEntry(Entries, PlainVar.Name);
		if (PlainEntry == nullptr)
		{
			AddError(TEXT("The plain variable is not listed"));
			return;
		}
		TestFalse(TEXT("Plain variable is not read-only"), PlainEntry->bReadOnly);
		TestFalse(TEXT("Plain variable is not a cheat"), PlainEntry->bCheat);

		const FConsoleVariableListEntry* CheatEntry = FindListedEntry(Entries, CheatVar.Name);
#if DISABLE_CHEAT_CVARS
		TestNull(TEXT("Cheat variables are hidden in this build"), CheatEntry);
#else
		if (CheatEntry == nullptr)
		{
			AddError(TEXT("The cheat variable is not listed"));
			return;
		}
		TestTrue(TEXT("Cheat variable is a cheat"), CheatEntry->bCheat);
		TestFalse(TEXT("Cheat variable is not read-only"), CheatEntry->bReadOnly);
#endif
	});

	It(TEXT("ListConsoleVariables reports who set the current value"), [this]()
	{
		FScopedListedCVar Var(TEXT("toolset.list.setby.Var"), 1);
		if (Var.Variable == nullptr)
		{
			AddError(TEXT("Could not register the test variable"));
			return;
		}

		Var.Variable->Set(TEXT("2"), ECVF_SetByCode);
		TArray<FConsoleVariableListEntry> Entries = Console().ListConsoleVariables(Var.Name);
		if (Entries.Num() != 1)
		{
			AddError(FString::Printf(TEXT("Expected 1 entry after the code set, got %d"), Entries.Num()));
			return;
		}
		TestEqual(TEXT("Set by code"), Entries[0].SetBy, FString(TEXT("Code")));
		TestEqual(TEXT("Value set by code"), Entries[0].Value, FString(TEXT("2")));

		Console().SetCVarValue(Var.Name, TEXT("3"));
		Entries = Console().ListConsoleVariables(Var.Name);
		if (Entries.Num() != 1)
		{
			AddError(FString::Printf(TEXT("Expected 1 entry after the console set, got %d"), Entries.Num()));
			return;
		}
		TestEqual(TEXT("Set by console"), Entries[0].SetBy, FString(TEXT("Console")));
		TestEqual(TEXT("Value set by console"), Entries[0].Value, FString(TEXT("3")));
	});

	It(TEXT("ListConsoleVariables returns an empty list for an unknown prefix"), [this]()
	{
		TArray<FConsoleVariableListEntry> Entries;
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([&Entries]
		{
			Entries = Console().ListConsoleVariables(TEXT("toolset.list.DoesNotExist."));
		});
		TestTrue(TEXT("No script error"), Handler.GetCapturedMessage().IsEmpty());
		TestEqual(TEXT("Entries"), Entries.Num(), 0);
	});

	It(TEXT("ListConsoleVariables matches the prefix case-insensitively and skips other names, commands and unregistered variables"), [this]()
	{
		FScopedListedCVar Inside(TEXT("toolset.list.match.Inside"), 1);
		FScopedListedCVar Outside(TEXT("toolset.list.matchOutside"), 1);
		FScopedListedCVar Unregistered(TEXT("toolset.list.match.Unregistered"), 1);
		IConsoleManager& ConsoleManager = IConsoleManager::Get();
		// Keeps the object with ECVF_Unregistered set, as unloading a module does; the fixture deletes it.
		ConsoleManager.UnregisterConsoleObject(*Unregistered.Name, /*bKeepState=*/true);
		IConsoleCommand* Command = ConsoleManager.RegisterConsoleCommand(TEXT("toolset.list.match.Command"), TEXT("A listed command."));

		const TArray<FConsoleVariableListEntry> Entries = Console().ListConsoleVariables(TEXT("TOOLSET.LIST.MATCH."));
		ConsoleManager.UnregisterConsoleObject(Command, /*bKeepState=*/false);

		if (Entries.Num() != 1)
		{
			AddError(FString::Printf(TEXT("Expected only %s, got %d entries"), *Inside.Name, Entries.Num()));
			return;
		}
		TestEqual(TEXT("Listed name"), Entries[0].Name, Inside.Name);
	});

	It(TEXT("ListConsoleVariables reports a bit-flag variable as Other"), [this]()
	{
		const FString CVarName(TEXT("toolset.list.bit.Flag"));
		static uint8 Force0Mask[1] = { 0 };
		static uint8 Force1Mask[1] = { 0 };
		IConsoleManager& ConsoleManager = IConsoleManager::Get();
		IConsoleVariable* CVar = ConsoleManager.RegisterConsoleVariableBitRef(*CVarName, TEXT("MyFlag"), 0, Force0Mask, Force1Mask, TEXT("Test"));

		const TArray<FConsoleVariableListEntry> Entries = Console().ListConsoleVariables(CVarName);
		ConsoleManager.UnregisterConsoleObject(CVar, /*bKeepState=*/false);

		if (Entries.Num() != 1)
		{
			AddError(FString::Printf(TEXT("Expected 1 entry, got %d"), Entries.Num()));
			return;
		}
		TestTrue(TEXT("Type"), Entries[0].ValueType == EConsoleVariableValueType::Other);
		TestEqual(TEXT("Value (not forced)"), Entries[0].Value, FString(TEXT("2")));
	});

#if WITH_METADATA
	It(TEXT("ListConsoleVariables, GetCVarValue and SetCVarValue are Python callable and not Blueprint callable"), [this]()
	{
		for (const TCHAR* FunctionName : { TEXT("ListConsoleVariables"), TEXT("GetCVarValue"), TEXT("SetCVarValue") })
		{
			const UFunction* Function = UConsoleSubsystem::StaticClass()->FindFunctionByName(FunctionName);
			if (Function == nullptr)
			{
				AddError(FString::Printf(TEXT("%s not found"), FunctionName));
				continue;
			}
			TestTrue(FString::Printf(TEXT("%s is Python callable"), FunctionName), Function->HasMetaData(TEXT("PythonCallable")));
			TestFalse(FString::Printf(TEXT("%s is not Blueprint callable"), FunctionName), Function->HasAnyFunctionFlags(FUNC_BlueprintCallable));
		}
	});

	It(TEXT("GetCVarValue and SetCVarValue have Python names that match ListConsoleVariables"), [this]()
	{
		// Python splits "CVar" into "c_var", so without a ScriptName they would be get_c_var_value and set_c_var_value.
		struct FExpectedScriptName
		{
			const TCHAR* FunctionName;
			const TCHAR* ScriptName;
		};
		const FExpectedScriptName ExpectedScriptNames[] = {
			{ TEXT("GetCVarValue"), TEXT("GetConsoleVariableValue") },
			{ TEXT("SetCVarValue"), TEXT("SetConsoleVariableValue") } };
		for (const FExpectedScriptName& Expected : ExpectedScriptNames)
		{
			const UFunction* Function = UConsoleSubsystem::StaticClass()->FindFunctionByName(Expected.FunctionName);
			if (Function == nullptr)
			{
				AddError(FString::Printf(TEXT("%s not found"), Expected.FunctionName));
				continue;
			}
			TestEqual(FString::Printf(TEXT("%s script name"), Expected.FunctionName), Function->GetMetaData(TEXT("ScriptName")), FString(Expected.ScriptName));
		}
	});
#endif

	It(TEXT("GetCVarValue returns the value of a bool cvar"), [this]()
	{
		FCVarTestFixture<bool> Fixture(true);
		TestEqual("Value", Console().GetCVarValue(Fixture.CVarName), FString(TEXT("true")));
	});

	It(TEXT("GetCVarValue returns the value of an int cvar"), [this]()
	{
		FCVarTestFixture<int> Fixture(42);
		TestEqual("Value", Console().GetCVarValue(Fixture.CVarName), FString(TEXT("42")));
	});

	It(TEXT("GetCVarValue returns the value of a float cvar"), [this]()
	{
		FCVarTestFixture<float> Fixture(1.5f);
		TestEqual("Value", Console().GetCVarValue(Fixture.CVarName), FString(TEXT("1.5")));
	});

	It(TEXT("GetCVarValue returns the value of a string cvar"), [this]()
	{
		FCVarTestFixture<FString> Fixture(TEXT("hello"));
		TestEqual("Value", Console().GetCVarValue(Fixture.CVarName), FString(TEXT("hello")));
	});

	It(TEXT("GetCVarValue raises a script error for a non-existent cvar"), [this]()
	{
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([]
		{
			Console().GetCVarValue(TEXT("toolset.test.DoesNotExist"));
		});
		TestTrue("Script error raised", Handler.GetCapturedMessage().Contains(TEXT("not found")));
	});

	It(TEXT("SetCVarValue updates a bool cvar"), [this]()
	{
		FCVarTestFixture<bool> Fixture(false);
		Console().SetCVarValue(Fixture.CVarName, TEXT("true"));
		TestEqual("Value", Fixture.CVar->AsVariable()->GetBool(), true);
	});

	It(TEXT("SetCVarValue updates an int cvar"), [this]()
	{
		FCVarTestFixture<int> Fixture(0);
		Console().SetCVarValue(Fixture.CVarName, TEXT("123"));
		TestEqual("Value", Fixture.CVar->AsVariable()->GetInt(), 123);
	});

	It(TEXT("SetCVarValue updates an int cvar with a negative value"), [this]()
	{
		FCVarTestFixture<int> Fixture(0);
		Console().SetCVarValue(Fixture.CVarName, TEXT("-7"));
		TestEqual("Value", Fixture.CVar->AsVariable()->GetInt(), -7);
	});

	It(TEXT("SetCVarValue raises a script error for hex or octal text on an int cvar"), [this]()
	{
		FCVarTestFixture<int> Fixture(5);
		for (const TCHAR* Text : { TEXT("0x10"), TEXT("010") })
		{
			FScopedScriptExceptionCapture Handler;
			Handler.CallWithinScriptContext([&Fixture, Text]
			{
				Console().SetCVarValue(Fixture.CVarName, Text);
			});
			TestTrue(FString::Printf(TEXT("Script error raised for %s"), Text), Handler.GetCapturedMessage().Contains(TEXT("Expected int")));
			TestEqual(FString::Printf(TEXT("Value unchanged for %s"), Text), Fixture.CVar->AsVariable()->GetInt(), 5);
		}
	});

	It(TEXT("SetCVarValue updates a float cvar"), [this]()
	{
		FCVarTestFixture<float> Fixture(0.f);
		Console().SetCVarValue(Fixture.CVarName, TEXT("2.5"));
		TestEqual("Value", Fixture.CVar->AsVariable()->GetFloat(), 2.5f);
	});

	It(TEXT("SetCVarValue updates a string cvar"), [this]()
	{
		FCVarTestFixture<FString> Fixture(TEXT("before"));
		Console().SetCVarValue(Fixture.CVarName, TEXT("after"));
		TestEqual("Value", Fixture.CVar->AsVariable()->GetString(), FString(TEXT("after")));
	});

	It(TEXT("SetCVarValue raises a script error for a non-existent cvar"), [this]()
	{
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([]
		{
			Console().SetCVarValue(TEXT("toolset.test.DoesNotExist"), TEXT("1"));
		});
		TestTrue("Script error raised", Handler.GetCapturedMessage().Contains(TEXT("not found")));
	});

	It(TEXT("SetCVarValue raises a script error for a read-only cvar"), [this]()
	{
		FString CVarName(TEXT("toolset.test.TestReadOnly"));
		TAutoConsoleVariable<int> CVar(*CVarName, 7, TEXT("A read-only cvar."), ECVF_ReadOnly);
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([&CVarName]
		{
			Console().SetCVarValue(CVarName, TEXT("9"));
		});
		TestTrue("Script error raised", Handler.GetCapturedMessage().Contains(TEXT("read-only")));
		// Underlying value is unchanged.
		TestEqual("Value", CVar->AsVariable()->GetInt(), 7);
	});

	It(TEXT("SetCVarValue rejects non-bool input for a bool cvar"), [this]()
	{
		FCVarTestFixture<bool> Fixture(true);
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([&Fixture]
		{
			Console().SetCVarValue(Fixture.CVarName, TEXT("yes"));
		});
		TestTrue("Script error mentions bool", Handler.GetCapturedMessage().Contains(TEXT("bool")));
		// Underlying value is unchanged.
		TestEqual("Value", Fixture.CVar->AsVariable()->GetBool(), true);
	});

	It(TEXT("SetCVarValue accepts numeric forms for a bool cvar"), [this]()
	{
		FCVarTestFixture<bool> Fixture(true);
		Console().SetCVarValue(Fixture.CVarName, TEXT("0"));
		TestEqual("0 sets false", Fixture.CVar->AsVariable()->GetBool(), false);
		Console().SetCVarValue(Fixture.CVarName, TEXT("1"));
		TestEqual("1 sets true", Fixture.CVar->AsVariable()->GetBool(), true);
	});

	It(TEXT("SetCVarValue rejects non-int input for an int cvar"), [this]()
	{
		FCVarTestFixture<int> Fixture(42);
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([&Fixture]
		{
			Console().SetCVarValue(Fixture.CVarName, TEXT("abc"));
		});
		TestTrue("Script error mentions int", Handler.GetCapturedMessage().Contains(TEXT("int")));
		// Underlying value is unchanged (would silently coerce to 0 without validation).
		TestEqual("Value", Fixture.CVar->AsVariable()->GetInt(), 42);
	});

	It(TEXT("SetCVarValue rejects non-float input for a float cvar"), [this]()
	{
		FCVarTestFixture<float> Fixture(1.5f);
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([&Fixture]
		{
			Console().SetCVarValue(Fixture.CVarName, TEXT("abc"));
		});
		TestTrue("Script error mentions float", Handler.GetCapturedMessage().Contains(TEXT("float")));
		// Underlying value is unchanged.
		TestEqual("Value", Fixture.CVar->AsVariable()->GetFloat(), 1.5f);
	});

	It(TEXT("RunConsoleCommand runs a console command"), [this]()
	{
		FCVarTestFixture<int> Fixture(1);
		FScopedScriptExceptionCapture Handler;
		Handler.CallWithinScriptContext([&Fixture]
		{
			Console().RunConsoleCommand(FString::Printf(TEXT("%s 7"), *Fixture.CVarName));
		});
		TestTrue("No script error", Handler.GetCapturedMessage().IsEmpty());
		TestEqual("Value", Fixture.CVar->AsVariable()->GetInt(), 7);
	});

	It(TEXT("RunConsoleCommand refuses Python, in any command of the line"), [this]()
	{
		FCVarTestFixture<int> Fixture(1);
		const FString SetCVar = FString::Printf(TEXT("%s 7"), *Fixture.CVarName);
		const FString Commands[] = {
			TEXT("py print('x')"),
			TEXT("PY print('x')"),
			TEXT("  py print('x')"),
			TEXT("py \"C:/script.py\""),
			SetCVar + TEXT(" | py print('x')"),
			SetCVar + TEXT("\npy print('x')"),
			// Commands that wrap another command must not smuggle Python past the check.
			TEXT("py"),
			SetCVar + TEXT(" script.py"),
			SetCVar + TEXT("|py print('x')"),
			TEXT("ke * py print('x')"),
			SetCVar + TEXT(" \"quoted py here\""),
			TEXT("defer py print('x')"),
			TEXT("DEFER   PY print('x')"),
			TEXT("defer defer py print('x')"),
			SetCVar + TEXT(" | defer py print('x')"),
			TEXT("redirecttofile out.txt py print('x')"),
			TEXT("RedirectToFile \"out dir/out.txt\" py print('x')"),
			TEXT("redirecttofile out.txt defer py print('x')"),
		};
		for (const FString& Command : Commands)
		{
			FScopedScriptExceptionCapture Handler;
			Handler.CallWithinScriptContext([&Command]
			{
				Console().RunConsoleCommand(Command);
			});
			TestTrue(*FString::Printf(TEXT("Refused: %s"), *Command), Handler.GetCapturedMessage().Contains(TEXT("Python scripting tool")));
		}
		// A refused line runs none of its commands.
		TestEqual("Value", Fixture.CVar->AsVariable()->GetInt(), 1);
	});

	It(TEXT("RunConsoleCommand doesn't refuse a command that only contains py as part of another word"), [this]()
	{
		FCVarTestFixture<FString> Fixture(TEXT(""));
		const FString Values[] = {
			TEXT("copy"),
			TEXT("py2"),
		};
		for (const FString& Value : Values)
		{
			FScopedScriptExceptionCapture Handler;
			Handler.CallWithinScriptContext([&Fixture, &Value]
			{
				Console().RunConsoleCommand(FString::Printf(TEXT("%s %s"), *Fixture.CVarName, *Value));
			});
			TestTrue(*FString::Printf(TEXT("No script error: %s"), *Value), Handler.GetCapturedMessage().IsEmpty());
			TestEqual(*FString::Printf(TEXT("Value set: %s"), *Value), Fixture.CVar->AsVariable()->GetString(), Value);
		}
	});

	It(TEXT("RunConsoleCommand refuses EXEC, in any command of the line"), [this]()
	{
		FCVarTestFixture<int> Fixture(1);
		const FString SetCVar = FString::Printf(TEXT("%s 7"), *Fixture.CVarName);
		const FString Commands[] = {
			TEXT("exec script.txt"),
			TEXT("EXEC script.txt"),
			TEXT("  exec script.txt"),
			TEXT("exec"),
			SetCVar + TEXT(" | exec script.txt"),
			SetCVar + TEXT("\nexec script.txt"),
			TEXT("defer exec script.txt"),
			TEXT("redirecttofile out.txt exec script.txt"),
		};
		for (const FString& Command : Commands)
		{
			FScopedScriptExceptionCapture Handler;
			Handler.CallWithinScriptContext([&Command]
			{
				Console().RunConsoleCommand(Command);
			});
			TestTrue(*FString::Printf(TEXT("Refused: %s"), *Command), Handler.GetCapturedMessage().Contains(TEXT("EXEC isn't supported")));
		}
		// A refused line runs none of its commands.
		TestEqual("Value", Fixture.CVar->AsVariable()->GetInt(), 1);
	});

	It(TEXT("RunConsoleCommand doesn't refuse a command that only contains exec as part of another word"), [this]()
	{
		FCVarTestFixture<FString> Fixture(TEXT(""));
		const FString Values[] = {
			TEXT("executor"),
			TEXT("exec2"),
		};
		for (const FString& Value : Values)
		{
			FScopedScriptExceptionCapture Handler;
			Handler.CallWithinScriptContext([&Fixture, &Value]
			{
				Console().RunConsoleCommand(FString::Printf(TEXT("%s %s"), *Fixture.CVarName, *Value));
			});
			TestTrue(*FString::Printf(TEXT("No script error: %s"), *Value), Handler.GetCapturedMessage().IsEmpty());
			TestEqual(*FString::Printf(TEXT("Value set: %s"), *Value), Fixture.CVar->AsVariable()->GetString(), Value);
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
