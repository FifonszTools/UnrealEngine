// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

namespace UE::VerseCodeModel
{

class FCompiledProgram;

/** Where a compile over the project source the editor's compiler hands out takes its project from. */
enum class ELocalProjectRoute : uint8
{
	/** The .vproject the editor's Verse build wrote, loaded on the thread that builds. */
	VerseProject,

	/** A project Solaris assembles for the compile, built on the game thread: the fallback of VerseProject. */
	GameThread,
};

/**
 * A compiler of its own: each compile builds the inputs into a unit of its own (FLocalBuild), so a program it made stays readable
 * after later compiles for as long as something holds it.
 */
class FLocalCompiler final : public FVerseCodeModelCompiler, public TSharedFromThis<FLocalCompiler>
{
public:
	/**
	 * The last two are for the tests that compare the routes: every compile over a project source takes InProjectRoute, and
	 * loads the .vproject at InVerseProjectFilePath when not empty, in place of the one the editor's Verse build writes.
	 */
	explicit FLocalCompiler(FVerseCodeModelBuildInputs InInputs, ELocalProjectRoute InProjectRoute = ELocalProjectRoute::VerseProject, FString InVerseProjectFilePath = FString());

	virtual ~FLocalCompiler() override;

	UE_NONCOPYABLE(FLocalCompiler);

	virtual TSharedPtr<IVerseCodeModelProgram> Compile() override;

	/**
	 * The inputs are assembled on the game thread and the build runs on a thread of its own, unless a package compiles as
	 * BPVerse, which keeps the whole compile on the game thread. One build runs at a time: a request made while one is in
	 * flight is answered by a compile that starts once that one is over.
	 */
	virtual void CompileAsync(FCompileCompleted OnCompleted) override;

	virtual void WaitForCompile() override;

	virtual TWeakPtr<IVerseCodeModelProgram> GetProgram() const override;

	/**
	 * Replaces the text the next compile reads for Path: a snippet's, named as given or by its full path, or an override
	 * of a project file's. Never writes to disk and compiles nothing: the current program stays as it was until Compile.
	 * False for any other path, as a local compiler cannot add files.
	 */
	virtual bool SaveSourceText(const FString& Path, const FString& Text) override;

	virtual bool DeleteSourceFile(const FString& Path) override;

private:
	struct FInFlightCompile;

	virtual FVerseCodeModelBuildInputs DescribeInputs() const override;

	void StartAsyncCompile(TArray<FCompileCompleted> Completions);

	void HandleBuildThreadDone(uint64 Serial);

	/** Waits for the build thread if it is still running. */
	void FinishInFlightCompile();

	void FinishInFlightCompileAndStartQueued();

	void PublishProgram(TSharedRef<FCompiledProgram> CompiledProgram, TArray<FCompileCompleted> Completions);

	FVerseCodeModelBuildInputs Inputs;

	const ELocalProjectRoute ProjectRoute;

	/** Empty for the .vproject the editor's Verse build writes. */
	const FString VerseProjectFilePath;

	TSharedPtr<FCompiledProgram> Program;

	TUniquePtr<FInFlightCompile> InFlight;

	/** Requests made while a build was in flight. */
	TArray<FCompileCompleted> QueuedCompletions;

	uint64 LastCompileSerial = 0;

	/** Set for the length of Compile: a request made meanwhile is queued for it instead of starting a build beside it. */
	bool bIsCompilingSynchronously = false;
};

} // namespace UE::VerseCodeModel
