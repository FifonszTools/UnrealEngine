// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelProjectSourceState.h"

#include "Api/VerseCodeModelDebug.h"
#include "Containers/StringConv.h"
#include "HAL/PlatformTime.h"
#include "ISolarisIde.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ULangUEUtils.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelLog.h"

#include "uLang/SourceProject/SourceProject.h"

namespace UE::VerseCodeModel
{

TSharedRef<FVerseCodeModelProjectSource> FProjectSourceAccess::Make()
{
	return MakeShared<FVerseCodeModelProjectSource>(FVerseCodeModelProjectSource::FPrivateToken());
}

TSharedRef<FVerseCodeModelProjectSource> FProjectSourceAccess::MakeFromEditorBuild(const ISolIdeSourceProject& EditorProject)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FProjectSourceAccess::MakeFromEditorBuild);
	const double StartSeconds = FPlatformTime::Seconds();

	const TSharedRef<FVerseCodeModelProjectSource> ProjectSource = Make();
	FVerseCodeModelProjectSource::FState& State = GetState(*ProjectSource);
	const TSharedRef<const FPackageSources> PackageSources = MakePackageSources(EditorProject);
	State.PackageSources = PackageSources;

	int32 NumInMemory = 0;
	for (const TPair<FString, FPackageSource>& Source : *PackageSources)
	{
		NumInMemory += Source.Value.bInMemory ? 1 : 0;
	}
	UE_LOGF(LogVerseCodeModel, Log, "Took the project source of the local Verse compiles from the editor's Verse build in %.4f s: %d of %d package(s) have their source at hand, %d of them in memory.",
		FPlatformTime::Seconds() - StartSeconds, PackageSources->Num(), EditorProject.GetProject()->_Packages.Num(), NumInMemory);
	return ProjectSource;
}

FVerseCodeModelProjectSource::FState& FProjectSourceAccess::GetState(FVerseCodeModelProjectSource& ProjectSource)
{
	return *ProjectSource.State;
}

static void MeasureSourceSnippet(const uLang::ISourceSnippet& Snippet, FVerseCodeModelSourceProjectMemory& OutMemory)
{
	++OutMemory.FileNum;

	// Trap: GetText of a file on disk reads the file. Only a snippet that has nothing but its text is asked for it.
	if (!Snippet.IsInMemoryOnly())
	{
		return;
	}

	++OutMemory.InMemoryFileNum;
	uLang::TOptional<uLang::CUTF8String> Text = Snippet.GetText();
	if (Text)
	{
		OutMemory.TextSize += Text->ByteLen();
	}
}

static void MeasureSourceModule(const uLang::CSourceModule& Module, FVerseCodeModelSourceProjectMemory& OutMemory)
{
	for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
	{
		MeasureSourceSnippet(*Snippet, OutMemory);
	}

	for (const uLang::TSRef<uLang::CSourceModule>& Submodule : Module._Submodules)
	{
		MeasureSourceModule(*Submodule, OutMemory);
	}
}

FVerseCodeModelSourceProjectMemory MeasurePackageSources(const FPackageSources& PackageSources)
{
	FVerseCodeModelSourceProjectMemory Memory;
	for (const TPair<FString, FPackageSource>& Source : PackageSources)
	{
		++Memory.PackageNum;
		for (const FPackageSource::FSnippet& Snippet : Source.Value.Snippets)
		{
			++Memory.FileNum;
			++Memory.InMemoryFileNum;
			Memory.TextSize += FTCHARToUTF8(*Snippet.Text).Length();
		}
	}
	return Memory;
}

FVerseCodeModelSourceProjectMemory MeasureSourceProject(const uLang::CSourceProject& Project)
{
	FVerseCodeModelSourceProjectMemory Memory;
	for (const uLang::CSourceProject::SPackage& Entry : Project._Packages)
	{
		if (!Entry._Package.IsValid())
		{
			continue;
		}

		++Memory.PackageNum;
		MeasureSourceModule(*Entry._Package->_RootModule, Memory);
		if (Entry._Package->_Digest.IsSet())
		{
			MeasureSourceSnippet(*Entry._Package->_Digest->_Snippet, Memory);
		}
	}

	return Memory;
}

} // namespace UE::VerseCodeModel
