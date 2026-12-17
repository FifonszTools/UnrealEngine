// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/BuildQueries.h"

#include "Compiler/ProjectQueries.h"
#include "Compiler/SemanticQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "HAL/IConsoleManager.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/FilePathUtils.h"
#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/Diagnostics/Diagnostics.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"

// 1 - initial version
// 2 - takes FBuildSettings, and gives the toolchain Vsts from the parse and filter queries
// 3 - reports the glitches of the parse and filter queries, and does not compile after a syntax error
// 4 - FBuildRecord carries every glitch of the build
// 5 - makes the source project from the project layout query
// 7 - reads a package's settings and files from their own handles
// 8 - takes no settings: SemanticBuildQuery reads them from BuildSettingsQuery
static constexpr uint32 GBuildQueryVersion = 8;

// 1 - initial version
// 2 - has the build's current version
// 3 - FBuildSettings has bEnableReactiveProgramming, which must be on
// 4 - FBuildSettings has bEnableMapRemoval, which must be on
static constexpr uint32 GBuildSettingsQueryVersion = 4;

static void RegisterBuildQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&BuildQuery, "BuildQuery")
		.AddVersion(GBuildQueryVersion);

	Session.RegisterQuery(&BuildSettingsQuery, "BuildSettingsQuery")
		.AddVersion(GBuildSettingsQueryVersion)
		.AddData(MakeBuildSettings());
}
static const FQueryRegistrar GBuildQueriesRegistrar(&RegisterBuildQueries);

FBuildHost* GCurrentBuildHost = nullptr;

// The source project of the project layout query's packages, which name their files, so nothing is scanned.
// Null if the project file could not be used.
uLang::TSPtr<VerseLegacy::CSourceFileProject> MakeProject(IQueryContext& Context, const uLang::CUTF8String& ProjectPath, VerseLegacy::CDiagnostics& Diagnostics)
{
	const FProjectLayout* Layout = Context.Execute(ProjectLayoutQuery, ProjectPath).Get();
	for (const FGlitchRecord& Glitch : Layout->Glitches)
	{
		Diagnostics.AppendGlitch(MakeGlitch(Glitch));
	}
	if (Diagnostics.HasErrors())
	{
		return nullptr;
	}

	uLang::TArray<VerseLegacy::SPackageDesc> PackageDescs;
	TArray<bool> PackagesReadOnly;
	for (const FProjectPackage& Package : Layout->Packages)
	{
		const FPackageSettings* PackageSettings = Package.Settings.Get();
		PackageDescs.Add(MakePackageDesc(*PackageSettings, *Package.Files.Get()));
		PackagesReadOnly.Add(PackageSettings->bReadOnly);
	}

	const uLang::TSRef<VerseLegacy::CDiagnostics> ProjectDiagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();
	const uLang::TSRef<VerseLegacy::CSourceFileProject> Project = uLang::TSRef<VerseLegacy::CSourceFileProject>::New(
		uLang::FilePathUtils::GetNameFromFileOrDir(ProjectPath), GCurrentBuildHost->FileSystem, PackageDescs, ProjectDiagnostics, /*bValkyrieSource =*/false);
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : ProjectDiagnostics->GetGlitches())
	{
		Diagnostics.AppendGlitch(Glitch);
	}

	for (int32 Index = 0; Index < PackagesReadOnly.Num(); ++Index)
	{
		Project->_Packages[Index]._bReadonly = PackagesReadOnly[Index];
	}
	return Project;
}

IConsoleVariable& GetEnableUnionsVariable()
{
	IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.EnableUnions"));
	if (Variable == nullptr)
	{
		Variable = IConsoleManager::Get().RegisterConsoleVariable(
			TEXT("verse.EnableUnions"), false, TEXT("Whether the union macro is available to every Verse program."));
	}
	return *Variable;
}

IConsoleVariable& GetEnableReactiveProgrammingVariable()
{
	IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.EnableReactiveProgramming"));
	if (Variable == nullptr)
	{
		Variable = IConsoleManager::Get().RegisterConsoleVariable(
			TEXT("verse.EnableReactiveProgramming"), false, TEXT("Whether reactive programming is available to every Verse program."));
	}
	return *Variable;
}

IConsoleVariable& GetEnableMapRemovalVariable()
{
	IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.EnableMapRemoval"));
	if (Variable == nullptr)
	{
		Variable = IConsoleManager::Get().RegisterConsoleVariable(TEXT("verse.EnableMapRemoval"), false, TEXT("Whether `set M[K] : false` removes a key from a map."));
	}
	return *Variable;
}

FBuildSettings MakeBuildSettings()
{
	check(GCurrentBuildHost != nullptr);

	FBuildSettings Settings;
	Settings.bEnableUnions = GetEnableUnionsVariable().GetBool();
	Settings.bEnableReactiveProgramming = GetEnableReactiveProgrammingVariable().GetBool();
	Settings.bEnableMapRemoval = GetEnableMapRemovalVariable().GetBool();
	Settings.Dialect = GCurrentBuildHost->Dialect;
	return Settings;
}

void BuildSettingsQuery(IQueryContext& Context, TOutputHandle<FBuildSettings> OutHandle)
{
	FBuildSettings Settings = *Context.GetQueryData<FBuildSettings>();
	checkf(Settings.bEnableUnions, TEXT("Compiling with verse.EnableUnions off is unsupported."));
	checkf(Settings.bEnableReactiveProgramming, TEXT("Compiling with verse.EnableReactiveProgramming off is unsupported."));
	checkf(Settings.bEnableMapRemoval, TEXT("Compiling with verse.EnableMapRemoval off is unsupported."));

	OutHandle.Finalize(MoveTemp(Settings));
}

void BuildQuery(IQueryContext& Context, TOutputHandle<FBuildRecord> OutHandle, uLang::CUTF8String ProjectPath)
{
	check(GCurrentBuildHost != nullptr);

	FBuildRecord Record;
	uLang::TSRef<VerseLegacy::CDiagnostics> Diagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();

	const uLang::TSPtr<VerseLegacy::CSourceFileProject> Project = MakeProject(Context, ProjectPath, *Diagnostics);
	if (Project)
	{
		Record.NumPackages = Project->_Packages.Num();
		Record.NumSnippets = Project->GetNumSnippets();
	}

	bool bCompiled = false;
	if (Project && !Diagnostics->HasErrors())
	{
		// Semantic root
		if (const FSemanticRecord* Semantic = Context.Execute(SemanticBuildQuery, ProjectPath).Get())
		{
			for (const FGlitchRecord& Glitch : Semantic->Glitches)
			{
				Diagnostics->AppendGlitch(MakeGlitch(Glitch));
			}
			bCompiled = Semantic->bSucceeded;
		}
	}

	Record.NumErrors = Diagnostics->GetErrorNum();
	Record.NumWarnings = Diagnostics->GetWarningNum();
	Record.bSucceeded = bCompiled && Record.NumErrors == 0;
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics->GetGlitches())
	{
		Record.Glitches.Add(MakeGlitchRecord(*Glitch));
	}

	GCurrentBuildHost->LastProject = Project;

	OutHandle.Finalize(MoveTemp(Record));
}
