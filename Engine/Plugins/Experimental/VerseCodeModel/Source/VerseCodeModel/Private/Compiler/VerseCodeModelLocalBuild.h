// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "HAL/Platform.h"
#include "Templates/UniquePtr.h"

#include "uLang/Common/Containers/SharedPointer.h"

namespace uLang
{
class CDiagnostics;
class CSemanticProgram;
class CSourceProject;
class CToolchain;
struct SBuildParams;
struct SBuildResults;
struct SProgramContext;
}

namespace UE::VerseCodeModel
{

/**
 * The unit of one local compile: its source project, the toolchain that builds it with the syntax tree it keeps, the
 * semantic program and the diagnostics, whose glitches hold counted references into the tree. uLang counts references
 * without atomics and the build writes across all of them, so only one thread touches a unit at a time and the unit
 * shares no object with another or with Solaris. It changes thread only when a thread is joined or a task is launched,
 * and is freed whole.
 */
class FLocalBuild final : public FProgramBuild
{
public:
	explicit FLocalBuild(uLang::TSRef<uLang::CSourceProject> InSourceProject);

	virtual ~FLocalBuild() override;

	UE_NONCOPYABLE(FLocalBuild);

	/**
	 * The project to build, which the unit holds from then on. Before Build only. bInOwnsSourceProject tells that the
	 * unit made it for itself, rather than taking one Solaris made, for the memory report.
	 */
	void SetSourceProject(uLang::TSRef<uLang::CSourceProject> InSourceProject, bool bInOwnsSourceProject = false);

	/**
	 * Makes the passes, the toolchain and the semantic program on the calling thread, then builds the source project.
	 * Once only, and not for a build that ended before it began (MakeUnbuiltProgram).
	 */
	uLang::SBuildResults Build(const uLang::SBuildParams& Params);

	/** For a compile that is settled before it builds: an empty program, so that its readers find one. */
	void MakeUnbuiltProgram();

	/** Null until Build or MakeUnbuiltProgram. */
	const uLang::TSPtr<uLang::CDiagnostics>& GetBuildDiagnostics() const
	{
		return Diagnostics;
	}

	//~ Begin FProgramBuild interface
	virtual const uLang::CSemanticProgram& GetSemanticProgram() const override;
	virtual const uLang::TSRef<uLang::CSourceProject>& GetSourceProject() const override;
	virtual bool OwnsSourceProject() const override
	{
		return bOwnsSourceProject;
	}
	//~ End FProgramBuild interface

	/** The thread that made the toolchain and the semantic program; zero before. */
	uint32 GetCreatingThreadId() const
	{
		return CreatingThreadId;
	}

	/** The thread the last FLocalBuild was freed on, zero before the first; for the tests that check where units go. */
	static uint32 GetLastFreeThreadId();

private:
	uint32 CreatingThreadId = 0;

	bool bOwnsSourceProject = false;

	/** Null only once freed. */
	uLang::TSPtr<uLang::CSourceProject> SourceProject;

	uLang::TSPtr<uLang::CToolchain> Toolchain;

	uLang::TSPtr<uLang::CSemanticProgram> SemanticProgram;

	TUniquePtr<uLang::SProgramContext> ProgramContext;

	uLang::TSPtr<uLang::CDiagnostics> Diagnostics;
};

} // namespace UE::VerseCodeModel
