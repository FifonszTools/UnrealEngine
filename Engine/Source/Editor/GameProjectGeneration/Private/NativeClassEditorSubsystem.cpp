// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NativeClassEditorSubsystem.h"

#include "AddToProjectConfig.h"
#include "Editor.h"
#include "Editor/EditorPerProjectUserSettings.h"
#include "Editor/UnrealEdEngine.h"
#include "Framework/Application/SlateApplication.h"
#include "GameProjectUtils.h"
#include "HAL/FileManager.h"
#include "ISourceControlModule.h"
#include "Interfaces/IProjectManager.h"
#include "Internationalization/Text.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/HotReloadInterface.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ModuleDescriptor.h"
#include "Modules/ModuleManager.h"
#include "Preferences/UnrealEdOptions.h"
#include "ProjectDescriptor.h"
#include "SourceCodeNavigation.h"
#include "ToolsetCore/ToolsetPermissionProvider.h"
#include "UObject/Class.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"
#include "UnrealEdGlobals.h"

#if WITH_LIVE_CODING
#include "ILiveCodingModule.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(NativeClassEditorSubsystem)

#define LOCTEXT_NAMESPACE "GameProjectGeneration"

namespace UE::GameProjectGeneration::Private
{
	// Hot Reload cannot run once the Live Coding agent has started, even after Live Coding is disabled for the session.
	bool IsLiveCodingRunning()
	{
#if WITH_LIVE_CODING
		const ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
		return LiveCoding && (LiveCoding->IsEnabledForSession() || LiveCoding->HasStarted());
#else
		return false;
#endif
	}

	/** The project's modules, then the modules of its plugins that this editor session knows; empty without a project. */
	TArray<FModuleContextInfo> GetSessionModules(int32& OutNumProjectModules)
	{
		TArray<FModuleContextInfo> Modules;
		OutNumProjectModules = 0;
		if (!IProjectManager::Get().GetCurrentProject())
		{
			return Modules;
		}

		Modules = GameProjectUtils::GetCurrentProjectModules();
		OutNumProjectModules = Modules.Num();
		FModuleStatus ModuleStatus;
		for (FModuleContextInfo& PluginModule : GameProjectUtils::GetCurrentProjectPluginModules())
		{
			// A disabled plugin's module is unknown to the module manager, so a class added to it could not load.
			if (FModuleManager::Get().QueryModule(FName(*PluginModule.ModuleName), ModuleStatus))
			{
				Modules.Add(MoveTemp(PluginModule));
			}
		}
		return Modules;
	}

	/** Whether AddCodeToProject would add ParentClass's module to the module's AdditionalDependencies in the .uproject. */
	bool NeedsProjectDependency(const UClass& ParentClass, const FString& ModuleName, FString& OutParentModuleName)
	{
		OutParentModuleName = FPackageName::GetShortName(ParentClass.GetOutermost());
		const FProjectDescriptor* Project = IProjectManager::Get().GetCurrentProject();
		if (!Project || OutParentModuleName == ModuleName)
		{
			return false;
		}
		const FModuleDescriptor* Module = Project->Modules.FindByPredicate([&ModuleName](const FModuleDescriptor& Descriptor)
		{
			return Descriptor.Name == FName(*ModuleName);
		});
		return Module && !Module->AdditionalDependencies.Contains(OutParentModuleName);
	}
}

TArray<FNativeClassModule> UNativeClassEditorSubsystem::GetNativeClassModules() const
{
	int32 NumProjectModules = 0;
	const TArray<FModuleContextInfo> ModuleInfos = UE::GameProjectGeneration::Private::GetSessionModules(NumProjectModules);

	TArray<FNativeClassModule> Modules;
	Modules.Reserve(ModuleInfos.Num());
	for (int32 Index = 0; Index < ModuleInfos.Num(); ++Index)
	{
		FNativeClassModule& Module = Modules.AddDefaulted_GetRef();
		Module.ModuleName = ModuleInfos[Index].ModuleName;
		Module.HostType = EHostType::ToString(ModuleInfos[Index].ModuleType);
		Module.SourcePath = FPaths::ConvertRelativePathToFull(ModuleInfos[Index].ModuleSourcePath);
		Module.bIsPluginModule = Index >= NumProjectModules;
	}
	return Modules;
}

FNativeClassCreation UNativeClassEditorSubsystem::CreateNativeClass(UClass* ParentClass, const FString& ClassName, const FString& ModuleName,
	ENativeClassHeaderLocation HeaderLocation, bool bOpenInIDE)
{
	TValueOrError<FNativeClassCreation, FString> Creation = AddNativeClass(ParentClass, ClassName, ModuleName, HeaderLocation, bOpenInIDE);
	if (Creation.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("CreateNativeClass: ") + Creation.GetError());
		return FNativeClassCreation();
	}
	return Creation.StealValue();
}

TValueOrError<FNativeClassCreation, FString> UNativeClassEditorSubsystem::AddNativeClass(UClass* ParentClass, const FString& ClassName,
	const FString& ModuleName, ENativeClassHeaderLocation HeaderLocation, bool bOpenInIDE)
{
	using namespace UE::GameProjectGeneration::Private;

	if (GUnrealEd && !GUnrealEd->GetUnrealEdOptions()->IsCPPAllowed())
	{
		return MakeError(TEXT("Creating C++ classes is disabled in this editor."));
	}
	// Hot Reload and the reparent compile would replace bytecode that the paused script frame still runs.
	if (FSlateApplication::IsInitialized() && FSlateApplication::Get().InKismetDebuggingMode())
	{
		return MakeError(TEXT("Not supported while Blueprint execution is paused at a breakpoint."));
	}
	if (!ParentClass)
	{
		return MakeError(TEXT("ParentClass is required."));
	}
	if (!ParentClass->HasAnyClassFlags(CLASS_Native))
	{
		return MakeError(FString::Printf(TEXT("ParentClass %s is a Blueprint class; a C++ class can only derive from a C++ class."),
			*ParentClass->GetName()));
	}
	if (!IProjectManager::Get().GetCurrentProject())
	{
		return MakeError(TEXT("No project is loaded."));
	}

	int32 NumProjectModules = 0;
	const TArray<FModuleContextInfo> Modules = GetSessionModules(NumProjectModules);
	const FModuleContextInfo* Module = Modules.FindByPredicate([&ModuleName](const FModuleContextInfo& ModuleInfo)
	{
		return ModuleInfo.ModuleName == ModuleName;
	});
	if (!Module)
	{
		constexpr int32 MaxModuleNamesInError = 40;
		TArray<FString> ModuleNames;
		for (int32 Index = 0; Index < FMath::Min(Modules.Num(), MaxModuleNamesInError); ++Index)
		{
			ModuleNames.Add(Modules[Index].ModuleName);
		}
		if (Modules.Num() > MaxModuleNamesInError)
		{
			ModuleNames.Add(FString::Printf(TEXT("... (%d more)"), Modules.Num() - MaxModuleNamesInError));
		}
		return MakeError(FString::Printf(TEXT("No project module is named '%s'. Modules: %s. GetNativeClassModules lists them."),
			*ModuleName, *FString::Join(ModuleNames, TEXT(", "))));
	}
	const FString ClassPath = GetClassPathInLocation(Module->ModuleSourcePath, *Module, HeaderLocation);
	const FNewClassInfo ParentClassInfo(ParentClass);
	FNativeClassCreation Creation;
	Creation.ModuleName = Module->ModuleName;
	FText FailReason;
	switch (ValidateNativeClass(ClassName, ClassPath, *Module, ParentClassInfo, Creation.HeaderFilePath, Creation.SourceFilePath, FailReason))
	{
	case ENativeClassInvalidInput::ClassPath:
		return MakeError(FString::Printf(TEXT("Cannot add a class to the %s module: %s"), *Module->ModuleName, *FailReason.ToString()));
	case ENativeClassInvalidInput::ClassName:
		return MakeError(FString::Printf(TEXT("Invalid ClassName '%s': %s"), *ClassName, *FailReason.ToString()));
	case ENativeClassInvalidInput::ParentClass:
		return MakeError(FString::Printf(
			TEXT("ParentClass %s cannot be used as a base class in the %s module: it is an interface or is not API exported."),
			*ParentClass->GetName(), *Module->ModuleName));
	case ENativeClassInvalidInput::None:
		break;
	}
	// IsValidClassNameForCreation only looks for an existing header; AddCodeToProject would overwrite the source.
	if (IFileManager::Get().FileExists(*Creation.SourceFilePath))
	{
		return MakeError(FString::Printf(TEXT("%s already exists."), *Creation.SourceFilePath));
	}
	// Without code, AddCodeToProject also generates the game module and asks the user to restart.
	if (!GameProjectUtils::ProjectHasCodeFiles())
	{
		return MakeError(TEXT("The project has no C++ code yet. Add its first class with the New C++ Class dialog, which also creates the game ")
			TEXT("module."));
	}
	if (!FSourceCodeNavigation::IsCompilerAvailable())
	{
		return MakeError(TEXT("No C++ compiler is available to this editor."));
	}
	// Live Coding cannot compile new source files, and Hot Reload refuses to run next to it.
	if (IsLiveCodingRunning())
	{
		return MakeError(TEXT("Live Coding is running in this editor session, and it cannot compile new source files. Restart the editor and ")
			TEXT("call this before Live Coding starts; the class then compiles with Hot Reload."));
	}
	// AddCodeToProject would write the files, then block the editor until the running compile ends and fail to load the class.
	const IHotReloadInterface* HotReload = IHotReloadInterface::GetPtr();
	if (HotReload && HotReload->IsCurrentlyCompiling())
	{
		return MakeError(TEXT("A Hot Reload compile is running. Call this again after it finishes."));
	}
	if (!GetDefault<UEditorPerProjectUserSettings>()->bAutomaticallyHotReloadNewClasses)
	{
		return MakeError(TEXT("Automatically Compile Newly Added C++ Classes is off in Editor Preferences, so the class would not load. ")
			TEXT("Turn it on first."));
	}

	// AddCodeToProject asks before it writes a read-only project file, even when no dependency needs adding.
	const FString ProjectFile = FPaths::GetProjectFilePath();
	const bool bProjectFileLocked = IFileManager::Get().IsReadOnly(*ProjectFile) && !ISourceControlModule::Get().IsEnabled();
	FString ParentModuleName;
	if (bProjectFileLocked && NeedsProjectDependency(*ParentClass, Module->ModuleName, ParentModuleName))
	{
		return MakeError(FString::Printf(
			TEXT("%s must list %s in the AdditionalDependencies of %s, and it is read-only. Make it writable or check it out first."),
			*FPaths::GetCleanFilename(ProjectFile), *ParentModuleName, *Module->ModuleName));
	}

	static const FName SuppressProjectFileWriteName("NativeClassEditorSubsystem");
	if (bProjectFileLocked)
	{
		IProjectManager::Get().AddSuppressProjectFileWrite(SuppressProjectFileWriteName);
	}
	ON_SCOPE_EXIT
	{
		if (bProjectFileLocked)
		{
			IProjectManager::Get().RemoveSuppressProjectFileWrite(SuppressProjectFileWriteName);
		}
	};

	// Its file path outputs stay empty when project file generation fails after the files are written.
	FString UnusedHeaderFilePath;
	FString UnusedSourceFilePath;
	GameProjectUtils::EReloadStatus ReloadStatus = GameProjectUtils::EReloadStatus::NotReloaded;
	const GameProjectUtils::EAddCodeToProjectResult AddResult = GameProjectUtils::AddCodeToProject(ClassName, ClassPath, *Module,
		ParentClassInfo, FSourceCodeNavigation::GetSourceFileDatabase().GetDisallowedHeaderNames(), UnusedHeaderFilePath, UnusedSourceFilePath,
		FailReason, ReloadStatus);
	if (AddResult != GameProjectUtils::EAddCodeToProjectResult::Succeeded
		&& AddResult != GameProjectUtils::EAddCodeToProjectResult::FailedToHotReload)
	{
		return MakeError(FString::Printf(TEXT("Could not add %s: %s"), *ClassName, *FailReason.ToString()));
	}

	if (bOpenInIDE)
	{
		FSourceCodeNavigation::OpenSourceFilesAsync({ Creation.HeaderFilePath, Creation.SourceFilePath });
	}
	if (AddResult == GameProjectUtils::EAddCodeToProjectResult::FailedToHotReload)
	{
		return MakeError(FString::Printf(TEXT("%s was written to %s and %s, but the module did not compile: %s See the Output Log."),
			*ClassName, *Creation.HeaderFilePath, *Creation.SourceFilePath, *FailReason.ToString()));
	}
	TValueOrError<UClass*, FString> NewClass = FindAddedNativeClass(Creation.ModuleName, ClassName);
	if (NewClass.HasError())
	{
		return MakeError(FString::Printf(TEXT("%s was written to %s and %s, but %s"),
			*ClassName, *Creation.HeaderFilePath, *Creation.SourceFilePath, *NewClass.GetError()));
	}
	Creation.Class = NewClass.GetValue();
	return MakeValue(MoveTemp(Creation));
}

TValueOrError<UClass*, FString> UNativeClassEditorSubsystem::FindAddedNativeClass(const FString& ModuleName, const FString& ClassName)
{
	if (UClass* Class = FindObject<UClass>(FTopLevelAssetPath(*(TEXT("/Script/") + ModuleName), *ClassName)))
	{
		return MakeValue(Class);
	}
	if (UE::GameProjectGeneration::Private::IsLiveCodingRunning())
	{
		return MakeError(FString::Printf(
			TEXT("%s is not loaded: Live Coding cannot compile new source files. Build the editor target and restart the editor to load it."),
			*ClassName));
	}
	return MakeError(FString::Printf(
		TEXT("%s is not loaded: the %s module has not been compiled with it. Build the editor target and restart the editor to load it."),
		*ClassName, *ModuleName));
}

ENativeClassInvalidInput UNativeClassEditorSubsystem::ValidateNativeClass(const FString& ClassName, const FString& ClassPath,
	const FModuleContextInfo& Module, const FNewClassInfo& ParentClassInfo, FString& OutHeaderFilePath, FString& OutSourceFilePath,
	FText& OutFailReason)
{
	const bool bIsClassPathValid = GameProjectUtils::CalculateSourcePaths(ClassPath, Module, OutHeaderFilePath, OutSourceFilePath, &OutFailReason);
	OutHeaderFilePath /= ParentClassInfo.GetHeaderFilename(ClassName);
	OutSourceFilePath /= ParentClassInfo.GetSourceFilename(ClassName);
	if (!bIsClassPathValid)
	{
		return ENativeClassInvalidInput::ClassPath;
	}

	const TSet<FString>& DisallowedHeaderNames = FSourceCodeNavigation::GetSourceFileDatabase().GetDisallowedHeaderNames();
	if (!GameProjectUtils::IsValidClassNameForCreation(ClassName, Module, DisallowedHeaderNames, OutFailReason))
	{
		return ENativeClassInvalidInput::ClassName;
	}

	if (ParentClassInfo.BaseClass && !GameProjectUtils::IsValidBaseClassForCreation(ParentClassInfo.BaseClass, Module))
	{
		OutFailReason = FText::Format(LOCTEXT("NewClassError_InvalidBaseClassForModule",
				"{0} cannot be used as a base class in the {1} module. Please make sure that {0} is API exported."),
			FText::FromString(ParentClassInfo.BaseClass->GetName()),
			FText::FromString(Module.ModuleName));
		return ENativeClassInvalidInput::ParentClass;
	}
	return ENativeClassInvalidInput::None;
}

FString UNativeClassEditorSubsystem::GetClassPathInLocation(const FString& ClassPath, const FModuleContextInfo& Module,
	ENativeClassHeaderLocation HeaderLocation)
{
	const FString AbsoluteClassPath = FPaths::ConvertRelativePathToFull(ClassPath) / ""; // Ensure trailing /
	const FString& RootPath = Module.ModuleSourcePath;
	const FString PublicPath = RootPath / "Public" / "";		// Ensure trailing /
	const FString PrivatePath = RootPath / "Private" / "";		// Ensure trailing /
	const bool bIsPublic = HeaderLocation == ENativeClassHeaderLocation::Public;
	const FString& NewLocationPath = bIsPublic ? PublicPath : PrivatePath;
	const FString& OtherLocationPath = bIsPublic ? PrivatePath : PublicPath;

	if (AbsoluteClassPath.StartsWith(OtherLocationPath))
	{
		return AbsoluteClassPath.Replace(*OtherLocationPath, *NewLocationPath);
	}
	if (AbsoluteClassPath.StartsWith(RootPath))
	{
		return AbsoluteClassPath.Replace(*RootPath, *NewLocationPath);
	}
	return NewLocationPath;
}

UObject* UNativeClassEditorSubsystem::ResolveToolDispatchTarget() const
{
	return GEditor ? GEditor->GetEditorSubsystem<UNativeClassEditorSubsystem>() : nullptr;
}

bool UNativeClassEditorSubsystem::IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const
{
	return Provider->IsRestricted();
}

#undef LOCTEXT_NAMESPACE
