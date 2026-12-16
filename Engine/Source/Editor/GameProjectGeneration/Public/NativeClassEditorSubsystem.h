// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "EditorSubsystem.h"
#include "Templates/ValueOrError.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "NativeClassEditorSubsystem.generated.h"

#define UE_API GAMEPROJECTGENERATION_API

class FText;
class UClass;
struct FModuleContextInfo;
struct FNewClassInfo;

/** A project or project plugin module that CreateNativeClass can add a class to. */
USTRUCT(meta = (PythonType))
struct FNativeClassModule
{
	GENERATED_BODY()

	/** The name to pass as ModuleName. */
	UPROPERTY(meta = (PythonReadOnly))
	FString ModuleName;

	/** The module's host type, such as "Runtime" or "Editor". */
	UPROPERTY(meta = (PythonReadOnly))
	FString HostType;

	/** Absolute path of the module's source folder. */
	UPROPERTY(meta = (PythonReadOnly))
	FString SourcePath;

	/** True for a module of one of the project's plugins. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsPluginModule = false;
};

/** Where CreateNativeClass writes the class header. */
UENUM(meta = (PythonType))
enum class ENativeClassHeaderLocation : uint8
{
	/** The module's Public folder, with the source in Private: other modules can use the class. */
	Public,
	/** The module's Private folder, next to the source: only this module can use the class. */
	Private,
};

/** The first input of a new class that UNativeClassEditorSubsystem::ValidateNativeClass rejects. */
enum class ENativeClassInvalidInput : uint8
{
	None,
	ClassPath,
	ClassName,
	ParentClass,
};

/** A C++ class that CreateNativeClass added to a module and loaded. */
USTRUCT(meta = (PythonType))
struct FNativeClassCreation
{
	GENERATED_BODY()

	/** The new class, loaded in this editor session. */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UClass> Class = nullptr;

	/** The module the class was added to. */
	UPROPERTY(meta = (PythonReadOnly))
	FString ModuleName;

	/** Absolute path of the header file. */
	UPROPERTY(meta = (PythonReadOnly))
	FString HeaderFilePath;

	/** Absolute path of the source file. */
	UPROPERTY(meta = (PythonReadOnly))
	FString SourceFilePath;
};

/**
 * Adds C++ classes to the project's modules, writing the files the New C++ Class dialog writes, and compiles them into the
 * running editor with Hot Reload. GetNativeClassModules lists the modules a class can go into. Live Coding cannot compile
 * new source files, so CreateNativeClass needs an editor session in which Live Coding has not started.
 */
UCLASS(MinimalAPI)
class UNativeClassEditorSubsystem : public UEditorSubsystem, public IToolsetProvider
{
	GENERATED_BODY()

public:
	/** Lists the modules CreateNativeClass accepts as ModuleName: the project's modules, then its plugins' modules. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "NativeClass")
	UE_API TArray<FNativeClassModule> GetNativeClassModules() const;

	/**
	 * Adds a C++ class deriving from ParentClass to a project module, writing the files the New C++ Class dialog writes,
	 * compiles the module with Hot Reload and returns the loaded class. Blocks the editor for minutes, and Live Coding cannot
	 * start later in the session. Adds ParentClass's module to the module's AdditionalDependencies in the .uproject when
	 * missing, and marks the files for add when source control is on. Not undoable; build the editor target before the next
	 * editor start, or assets that use the class lose it.
	 * Raises before writing anything when C++ is disabled, ParentClass is missing, a Blueprint class, an interface or not API
	 * exported, the module is unknown, the name is invalid or taken, the project has no C++ yet, no compiler is available,
	 * Live Coding runs in this session (restart the editor and call this first), a Hot Reload compile is running, Hot Reload
	 * of new classes is off in Editor Preferences, or the .uproject must change and is read-only.
	 * @param ParentClass Native class to derive from, e.g. {"refPath": "/Script/UMG.UserWidget"}.
	 * @param ClassName Class name without its U or A prefix; also the file names.
	 * @param ModuleName One of the module names GetNativeClassModules returns.
	 * @param HeaderLocation Public puts the header in the module's Public folder and the source in Private; Private puts both in Private.
	 * @param bOpenInIDE Opens both files in the source code editor set in Editor Preferences.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Execute"), Category = "NativeClass")
	UE_API FNativeClassCreation CreateNativeClass(UClass* ParentClass, const FString& ClassName, const FString& ModuleName,
		ENativeClassHeaderLocation HeaderLocation = ENativeClassHeaderLocation::Public, bool bOpenInIDE = false);

	/** CreateNativeClass for C++ callers: returns the reason instead of raising it. */
	UE_API TValueOrError<FNativeClassCreation, FString> AddNativeClass(UClass* ParentClass, const FString& ClassName, const FString& ModuleName,
		ENativeClassHeaderLocation HeaderLocation, bool bOpenInIDE);

	/** The class /Script/<ModuleName>.<ClassName>, or why a class just added to that module is not loaded. */
	static UE_API TValueOrError<UClass*, FString> FindAddedNativeClass(const FString& ModuleName, const FString& ClassName);

	/** Checks a new class as the New C++ Class dialog does; sets the file paths even when a check fails. */
	static UE_API ENativeClassInvalidInput ValidateNativeClass(const FString& ClassName, const FString& ClassPath, const FModuleContextInfo& Module,
		const FNewClassInfo& ParentClassInfo, FString& OutHeaderFilePath, FString& OutSourceFilePath, FText& OutFailReason);

	/** ClassPath moved into the module's Public or Private folder, keeping its subfolders; a path outside the module becomes that folder. */
	static UE_API FString GetClassPathInLocation(const FString& ClassPath, const FModuleContextInfo& Module,
		ENativeClassHeaderLocation HeaderLocation);

	//~ Begin IToolsetProvider
	virtual bool UsesInstanceDispatch() const override { return true; }
	UE_API virtual UObject* ResolveToolDispatchTarget() const override;
	// Writing and compiling C++ is not offered to restricted hosts.
	UE_API virtual bool IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const override;
	//~ End IToolsetProvider
};

#undef UE_API
