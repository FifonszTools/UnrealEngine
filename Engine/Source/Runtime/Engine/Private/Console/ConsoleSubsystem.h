// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"

#include "Misc/Optional.h"
#include "Subsystems/EngineSubsystem.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "ToolsetCore/ToolsetRegistration.h"

#include "ConsoleSubsystem.generated.h"

class FJsonObject;
class IConsoleObject;
class IConsoleVariable;

/** Value type of a console variable. */
UENUM(BlueprintType)
enum class EConsoleVariableValueType : uint8
{
	Bool,
	Int,
	Float,
	/** Also covers FName variables. */
	String,
	/** A type the console manager does not report, e.g. a bit-flag variable such as ShowFlag.* (value "0", "1" or "2"). */
	Other,
};

/** One console variable as listed by UConsoleSubsystem::ListConsoleVariables. */
USTRUCT(BlueprintType)
struct FConsoleVariableListEntry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "ConsoleSubsystem")
	FString Name;

	/** Empty when the variable has no help or the build strips help text. */
	UPROPERTY(BlueprintReadOnly, Category = "ConsoleSubsystem")
	FString Help;

	/** Current value as text, in the form the console accepts (e.g. "true", "1.5"). */
	UPROPERTY(BlueprintReadOnly, Category = "ConsoleSubsystem")
	FString Value;

	UPROPERTY(BlueprintReadOnly, Category = "ConsoleSubsystem")
	EConsoleVariableValueType ValueType = EConsoleVariableValueType::Other;

	/** The console and SetCVarValue cannot change it; C++ and ini files still can. */
	UPROPERTY(BlueprintReadOnly, Category = "ConsoleSubsystem")
	bool bReadOnly = false;

	/** Builds that disable cheat variables (Shipping, and Test with ALLOW_CHEAT_CVARS_IN_TEST 0) neither list nor change it. */
	UPROPERTY(BlueprintReadOnly, Category = "ConsoleSubsystem")
	bool bCheat = false;

	/**
	 * Who set the current value, by the engine's name for it, e.g. "Constructor", "ProjectSetting", "DeviceProfile",
	 * "Commandline", "Code" or "Console". The sources are ranked (ENUMERATE_SET_BY in IConsoleManager.h), and a set
	 * from a lower-ranked source than this one is ignored.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "ConsoleSubsystem")
	FString SetBy;
};

/**
 * Drive engine console operations: read and write console variables (CVars), enumerate exec commands, dispatch exec commands.
 */
UCLASS()
class UConsoleSubsystem : public UEngineSubsystem, public IToolsetProvider
{
	GENERATED_BODY()

public:
	/*
	 * Finds all console variables that contain a given name.
	 * @param Name The partial or full name to search for.
	 * @return A JSON dict with info about matching cvars.
	 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"), Category = "ConsoleSubsystem")
	FString SearchCVars(const FString& Name);

	/*
	 * Returns exec commands whose name contains the search string (case-insensitive).
	 * @param Name Substring to match. Empty matches everything.
	 * @return Map from command name to its help text (may be empty).
	 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"), Category = "ConsoleSubsystem")
	TMap<FString, FString> SearchConsoleCommands(const FString& Name);

	/**
	 * Lists the console variables whose name starts with Prefix (case-insensitive), sorted by name.
	 * Console commands, unregistered variables, and values an ini file set before the variable was registered are not listed.
	 * @param Prefix Name prefix, e.g. "r.Shadow." An empty prefix lists every variable (thousands in an editor).
	 * @return The matching variables. Empty when none match.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "ConsoleSubsystem")
	TArray<FConsoleVariableListEntry> ListConsoleVariables(const FString& Prefix);

	/*
	 * Reads the current value of a console variable as its canonical string
	 * representation (e.g. "true"/"false" for bools, "1.5" for floats).
	 * @param Name The name of the console variable.
	 * @return The current value as a string.
	 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read", PythonCallable, ScriptName = "GetConsoleVariableValue"), Category = "ConsoleSubsystem")
	FString GetCVarValue(const FString& Name);

	/*
	 * Sets the value of a console variable. The value is parsed according to
	 * the variable's declared type.
	 * @param Name The name of the console variable.
	 * @param Value The new value as a string.
	 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write", PythonCallable, ScriptName = "SetConsoleVariableValue"), Category = "ConsoleSubsystem")
	void SetCVarValue(const FString& Name, const FString& Value);

	/*
	 * Executes an arbitrary UE exec command. Output is written to the session log.
	 * Python is refused: any command containing "py" as a whole word (the py command, including when wrapped by
	 * defer, redirecttofile, etc.) is rejected. Run Python with the Python scripting tool instead.
	 * @param Command The exec command line (as if typed at the console).
	 * @return Log category names that received output. An empty string in the list represents uncategorized output.
	 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Execute"), Category = "ConsoleSubsystem")
	TArray<FString> RunConsoleCommand(const FString& Command);

	//~ Begin IToolsetProvider Interface
	virtual bool IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const override;
	virtual bool UsesInstanceDispatch() const override;
	virtual UObject* ResolveToolDispatchTarget() const override;
	//~ End IToolsetProvider Interface

	//~ Begin USubsystem Interface
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	//~ End USubsystem Interface

private:
	static TSharedPtr<FJsonObject> CVarToJson(IConsoleObject* CVar);
	static EConsoleVariableValueType GetValueType(const IConsoleVariable& Variable);

	TOptional<UE::Toolset::FToolsetRegistration> ToolsetRegistration;
};
