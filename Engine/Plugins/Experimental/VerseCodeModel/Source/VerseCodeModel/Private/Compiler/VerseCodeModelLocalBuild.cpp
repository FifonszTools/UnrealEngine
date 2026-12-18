// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelLocalBuild.h"

#include "HAL/PlatformTLS.h"
#include "Misc/AssertionMacros.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Parser/ParserPass.h"
#include "uLang/SemanticAnalyzer/SemanticAnalyzerPass.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/Toolchain/Toolchain.h"

#include <atomic>

namespace UE::VerseCodeModel
{

namespace Private
{
	static std::atomic<uint32> LastLocalBuildFreeThreadId{ 0 };

	/** What CProgramBuildManager gave each of its programs: the symbol table and the core API. */
	static uLang::TSRef<uLang::CSemanticProgram> MakeSemanticProgram()
	{
		const uLang::TSRef<uLang::CSemanticProgram> Program = uLang::TSRef<uLang::CSemanticProgram>::New();
		Program->Initialize();
		Program->PopulateCoreAPI();
		return Program;
	}
}

FLocalBuild::FLocalBuild(uLang::TSRef<uLang::CSourceProject> InSourceProject)
	: SourceProject(MoveTemp(InSourceProject))
{
}

FLocalBuild::~FLocalBuild()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLocalBuild::Free);

	// In the order CProgramBuildManager::ReleaseCompilationArtifacts frees them: the program, whose tree nodes point
	// back at it, before the toolchain's project tree; the source project last, as its snippets hold the tree's children.
	ProgramContext.Reset();
	SemanticProgram.Reset();
	Diagnostics.Reset();
	Toolchain.Reset();
	SourceProject.Reset();

	Private::LastLocalBuildFreeThreadId.store(FPlatformTLS::GetCurrentThreadId());
}

void FLocalBuild::SetSourceProject(uLang::TSRef<uLang::CSourceProject> InSourceProject, bool bInOwnsSourceProject)
{
	check(!SemanticProgram.IsValid());
	SourceProject = MoveTemp(InSourceProject);
	bOwnsSourceProject = bInOwnsSourceProject;
}

uLang::SBuildResults FLocalBuild::Build(const uLang::SBuildParams& Params)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLocalBuild::Build);
	check(!SemanticProgram.IsValid());

	// Every slot left empty but the parser and the analyzer, which are this build's own: a slot filled from the
	// process-wide registry would hand the build the passes and injections Solaris shares, counted without atomics.
	// No IR generator: _bSemanticAnalysisOnly stops the build before IR generation.
	uLang::SToolchainParams ToolchainParams;
	ToolchainParams.Parser = uLang::TSRef<uLang::IParserPass>(uLang::TSRef<uLang::CParserPass>::New());
	ToolchainParams.SemanticAnalyzer = uLang::TSRef<uLang::ISemanticAnalyzerPass>(uLang::TSRef<uLang::CSemanticAnalyzerPass>::New());
	check(Params._bSemanticAnalysisOnly);

	CreatingThreadId = FPlatformTLS::GetCurrentThreadId();
	Toolchain = uLang::CreateToolchain(ToolchainParams);
	SemanticProgram = Private::MakeSemanticProgram();
	ProgramContext = MakeUnique<uLang::SProgramContext>(SemanticProgram.AsRef());
	Diagnostics = uLang::TSRef<uLang::CDiagnostics>::New();

	uLang::SBuildContext BuildContext(Diagnostics.AsRef());
	BuildContext._Params = Params;
	return Toolchain->BuildProject(*SourceProject, BuildContext, *ProgramContext);
}

void FLocalBuild::MakeUnbuiltProgram()
{
	check(!SemanticProgram.IsValid());
	CreatingThreadId = FPlatformTLS::GetCurrentThreadId();
	SemanticProgram = Private::MakeSemanticProgram();
	ProgramContext = MakeUnique<uLang::SProgramContext>(SemanticProgram.AsRef());
}

const uLang::CSemanticProgram& FLocalBuild::GetSemanticProgram() const
{
	check(SemanticProgram.IsValid());
	return *SemanticProgram;
}

const uLang::TSRef<uLang::CSourceProject>& FLocalBuild::GetSourceProject() const
{
	return SourceProject.AsRef();
}

uint32 FLocalBuild::GetLastFreeThreadId()
{
	return Private::LastLocalBuildFreeThreadId.load();
}

} // namespace UE::VerseCodeModel
