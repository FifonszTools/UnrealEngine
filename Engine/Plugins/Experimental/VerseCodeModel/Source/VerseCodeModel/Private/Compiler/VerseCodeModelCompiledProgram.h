// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Compiler/VerseCodeModelProgramMaps.h"
#include "Containers/Array.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Containers/SharedPointer.h"

namespace uLang
{
class CSemanticProgram;
class CSourceProject;
}

namespace Verse
{
struct FDiagnostic;
}

/** The figures of a local compile's timing, one line each. Quiet unless raised, as with -LogCmds="LogVerseCodeModelCompileTiming Log". */
DECLARE_LOG_CATEGORY_EXTERN(LogVerseCodeModelCompileTiming, Warning, All);

namespace UE::VerseCodeModel
{

/**
 * What a program is read from: the build that made it. A local compile's is the unit it built (FLocalBuild); the
 * editor's is Solaris's build manager. Freed by FCompiledProgram, on the thread it chooses.
 */
class FProgramBuild
{
public:
	virtual ~FProgramBuild() = default;

	virtual const uLang::CSemanticProgram& GetSemanticProgram() const = 0;

	/** The project the program was built from. */
	virtual const uLang::TSRef<uLang::CSourceProject>& GetSourceProject() const = 0;

	/** Whether the build made its project for itself, which lives as long as it does: for the memory report, which leaves a shared project to whoever owns it. */
	virtual bool OwnsSourceProject() const = 0;
};

/** The one kind of IVerseCodeModelProgram: both compilers make these and nothing else does. */
class FCompiledProgram final : public IVerseCodeModelProgram
{
public:
	FCompiledProgram(TUniquePtr<FProgramBuild> InBuild, bool bInSucceeded, TArray<FVerseCodeModelDiagnostic> InDiagnostics)
		: Build(MoveTemp(InBuild))
		, Diagnostics(MoveTemp(InDiagnostics))
		, bSucceeded(bInSucceeded)
	{
		check(Build.IsValid());
	}

	virtual ~FCompiledProgram() override;

	static const FCompiledProgram& Get(const IVerseCodeModelProgram& Program)
	{
		return static_cast<const FCompiledProgram&>(Program);
	}

	static FCompiledProgram& Get(IVerseCodeModelProgram& Program)
	{
		return static_cast<FCompiledProgram&>(Program);
	}

	virtual bool Succeeded() const override
	{
		return bSucceeded;
	}

	virtual TConstArrayView<FVerseCodeModelDiagnostic> GetDiagnostics() const override
	{
		return Diagnostics;
	}

	const uLang::CSemanticProgram& GetSemanticProgram() const
	{
		return Build->GetSemanticProgram();
	}

	const uLang::TSRef<uLang::CSourceProject>& GetSourceProject() const
	{
		return Build->GetSourceProject();
	}

	FProgramBuild& GetBuild() const
	{
		return *Build;
	}

	/** For a local compile, which makes its program before building into it. */
	void SetResult(bool bInSucceeded, TArray<FVerseCodeModelDiagnostic> InDiagnostics)
	{
		bSucceeded = bInSucceeded;
		Diagnostics = MoveTemp(InDiagnostics);
	}

	/** Where and when a local compile ran its build. */
	struct FBuildRun
	{
		/** Zero when no build ran. */
		uint32 ThreadId = 0;

		/** FPlatformTime::Seconds as the build began and ended. */
		double StartSeconds = 0.0;

		double EndSeconds = 0.0;
	};

	const FBuildRun& GetBuildRun() const
	{
		return BuildRun;
	}

	void SetBuildRun(const FBuildRun& InBuildRun)
	{
		BuildRun = InBuildRun;
	}

	/** How long the parts of a local compile took, in seconds: the figures LogVerseCodeModelCompileTiming reports. */
	struct FCompileTiming
	{
		/** The route the project took, as the timing log names it. */
		const TCHAR* Route = TEXT("none");

		/** On the game thread: PrepareCompile. */
		double PrepareSeconds = 0.0;

		/** Getting the project ready, wherever ProjectReadyThreadId says it ran. Part of PrepareSeconds when on the game thread. */
		double ProjectReadySeconds = 0.0;

		uint32 ProjectReadyThreadId = 0;

		/** The toolchain's build: parse and analysis. */
		double BuildSeconds = 0.0;

		/** The sweep of the program maps on the build's thread, after the build. */
		double SweepSeconds = 0.0;

		/** On the game thread: from the build thread's join to the end of the completions. */
		double PublishSeconds = 0.0;

		/** From the request to the end of the completions. */
		double TotalSeconds = 0.0;
	};

	const FCompileTiming& GetCompileTiming() const
	{
		return CompileTiming;
	}

	FCompileTiming& AccessCompileTiming()
	{
		return CompileTiming;
	}

	/**
	 * Whether the program can be freed on another thread than the game thread: its build shares no object with
	 * anything else, and nothing its build made is bound to the game thread. A project Solaris assembles does not
	 * qualify: its files share Solaris's file system, whose references are counted without atomics.
	 */
	void SetCanFreeOffGameThread(bool bInCanFreeOffGameThread)
	{
		bCanFreeOffGameThread = bInCanFreeOffGameThread;
	}

	/**
	 * For a build that ran off the game thread: what a reader derives from the program, made by the build's thread so
	 * that the first reader of the program need not make it on the game thread.
	 */
	void SetPrebuiltMaps(TUniquePtr<FProgramMaps> InPrebuiltMaps, double InPrebuiltMapsSeconds)
	{
		PrebuiltMaps = MoveTemp(InPrebuiltMaps);
		PrebuiltMapsSeconds = InPrebuiltMapsSeconds;
	}

	/** How long the build's thread took to make the prebuilt maps. Kept once they are taken. */
	double GetPrebuiltMapsSeconds() const
	{
		return PrebuiltMapsSeconds;
	}

	bool HasPrebuiltMaps() const
	{
		return PrebuiltMaps.IsValid();
	}

	/** Hands the maps over, once: null from then on, and for a program whose build made none. */
	TUniquePtr<FProgramMaps> TakePrebuiltMaps()
	{
		return MoveTemp(PrebuiltMaps);
	}

private:
	TUniquePtr<FProgramBuild> Build;

	TUniquePtr<FProgramMaps> PrebuiltMaps;

	double PrebuiltMapsSeconds = 0.0;

	FBuildRun BuildRun;

	FCompileTiming CompileTiming;

	TArray<FVerseCodeModelDiagnostic> Diagnostics;

	bool bSucceeded = false;

	bool bCanFreeOffGameThread = false;
};

/**
 * Waits for the programs being freed off the game thread, and has the ones destroyed from here on freed where they are
 * destroyed. Called as the module shuts down.
 */
void FinishProgramDisposals();

/** Waits for the programs being freed off the game thread as of the call. */
void WaitForProgramDisposals();

/** What a compile reported, as the model hands it out. */
TArray<FVerseCodeModelDiagnostic> ToDiagnostics(TConstArrayView<Verse::FDiagnostic> SolDiagnostics);

} // namespace UE::VerseCodeModel
