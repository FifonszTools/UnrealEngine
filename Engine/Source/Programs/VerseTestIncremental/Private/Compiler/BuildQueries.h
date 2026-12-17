// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/GlitchRecord.h"
#include "Compiler/ULangNessBindings.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

class IConsoleVariable;

#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"
#include "Compiler/Legacy/Diagnostics/Diagnostics.h"
#include "Compiler/Legacy/SourceProject/IFileSystem.h"
#include "Compiler/Legacy/SourceProject/SourceFileProject.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/Toolchain/ProgramBuildManager.h"

struct FBuildRecord
{
	static constexpr bool bUsesPackedSerializer = true;

	bool bSucceeded = false;
	int32 NumErrors = 0;
	int32 NumWarnings = 0;
	int32 NumPackages = 0;
	int32 NumSnippets = 0;

	// Everything the build reported, in the order it was reported
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FBuildRecord, void, bSucceeded, NumErrors, NumWarnings, NumPackages, NumSnippets, Glitches);

// The build-wide inputs of a build. Per-package settings are read from the project.
struct FBuildSettings
{
	static constexpr bool bUsesPackedSerializer = true;

	bool bTargetVerseVM = true;

	// What verse.EnableUnions is, which the legacy compiler reads (AreVerseUnionsGloballyEnabled). Only on is supported.
	bool bEnableUnions = false;

	// What verse.EnableReactiveProgramming is (IsReactiveProgrammingGloballyEnabled). Only on is supported.
	bool bEnableReactiveProgramming = false;

	// What verse.EnableMapRemoval is (IsMapRemovalEnabled). Only on is supported.
	bool bEnableMapRemoval = false;

	bool bUObjectLeniency = false;
	bool bQualifyIdentifiers = false;
	uint32 UploadedAtFNVersion = VerseLegacy::VerseFN::UploadedAtFNVersion::Latest;

	// As SBuildParams::_CurrentFNVersion
	uint32 CurrentFNVersion = VerseLegacy::VerseFN::UploadedAtFNVersion::Latest;

	VerseLegacy::EVerseDialect Dialect = VerseLegacy::EVerseDialect::Standard;
};
NESS_REFLECT_STRUCT(, FBuildSettings, void, bTargetVerseVM, bEnableUnions, bEnableReactiveProgramming, bEnableMapRemoval, bUObjectLeniency, bQualifyIdentifiers, UploadedAtFNVersion, CurrentFNVersion,
	Dialect);

// The console variable verse.EnableUnions. Registered if the program has none.
IConsoleVariable& GetEnableUnionsVariable();

// The console variable verse.EnableReactiveProgramming. Registered if the program has none.
IConsoleVariable& GetEnableReactiveProgrammingVariable();

// The console variable verse.EnableMapRemoval. Registered if the program has none.
IConsoleVariable& GetEnableMapRemovalVariable();

// What BuildQuery uses that is not a query input.
struct FBuildHost
{
	// What the toolchain reads files through
	uLang::TSRef<VerseLegacy::IFileSystem> FileSystem;

	uLang::TSRef<VerseLegacy::CProgramBuildManager> BuildManager;

	// The source project of the last build, null if it had none
	uLang::TSPtr<VerseLegacy::CSourceFileProject> LastProject;

	// Of the -dialect switch
	VerseLegacy::EVerseDialect Dialect = VerseLegacy::EVerseDialect::Standard;
};

// Reached through a global, as a pointer cannot be part of a query's identity.
extern FBuildHost* GCurrentBuildHost;

// The settings of a build now: the host's dialect, and what the console variable is. Needs GCurrentBuildHost.
FBuildSettings MakeBuildSettings();

// The settings of every build. They are the data of its registration, MakeBuildSettings when the session began,
// so it runs again only when they change.
void BuildSettingsQuery(IQueryContext& Context, TOutputHandle<FBuildSettings> OutHandle);

// Compiles the project at ProjectPath, front end only. Needs GCurrentBuildHost.
void BuildQuery(IQueryContext& Context, TOutputHandle<FBuildRecord> OutHandle, uLang::CUTF8String ProjectPath);

/** The source project of the project layout query's packages, or null if the project file could not be used */
uLang::TSPtr<VerseLegacy::CSourceFileProject> MakeProject(IQueryContext& Context, const uLang::CUTF8String& ProjectPath, VerseLegacy::CDiagnostics& Diagnostics);
