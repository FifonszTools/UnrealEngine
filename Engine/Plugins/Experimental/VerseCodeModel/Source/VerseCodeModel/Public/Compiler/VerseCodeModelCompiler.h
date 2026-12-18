// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#define UE_API VERSECODEMODEL_API

class IVerseCodeModelProgram;

/**
 * What compiles the Verse program a code model reads, and tells it when that program is replaced.
 *
 * Made by MakeEditor or MakeLocal, the only two kinds there are.
 */
class FVerseCodeModelCompiler
{
public:
	/**
	 * The editor's Verse compiler, which Solaris runs whenever the editor builds Verse: this one only observes it. Every
	 * caller shares one instance.
	 */
	[[nodiscard]] UE_API static TSharedRef<FVerseCodeModelCompiler> MakeEditor();

	/** A compiler of its own over Inputs, which compiles when Compile is called and only then. */
	[[nodiscard]] UE_API static TSharedRef<FVerseCodeModelCompiler> MakeLocal(FVerseCodeModelBuildInputs Inputs);

	virtual ~FVerseCodeModelCompiler() = default;

	/**
	 * Compiles the inputs as they stand, on the calling thread, and makes the result the current program. Null from a
	 * compiler that cannot be driven: the editor's compiles on its own.
	 */
	virtual TSharedPtr<IVerseCodeModelProgram> Compile() = 0;

	using FCompileCompleted = TFunction<void(TSharedPtr<IVerseCodeModelProgram> Program)>;

	/**
	 * Compile for a caller that must not be held for the build: the inputs are read as they stand before this returns,
	 * and the build runs off the game thread when the compiler can run it there. OnCompleted is called on the game thread
	 * once the result is the current program, after OnCompileFinished; that is before this returns when the build could not
	 * leave the game thread. Called with null by a compiler that cannot be driven, and never when the compiler is destroyed
	 * first. Game thread only.
	 */
	UE_API virtual void CompileAsync(FCompileCompleted OnCompleted);

	/**
	 * Holds the caller until no compile asked for with CompileAsync is in flight: the result of each is the current
	 * program, and its OnCompleted has been called, before this returns. Nothing happens when none is. Game thread only.
	 */
	UE_API virtual void WaitForCompile();

	/** The current program: unset before the first compile and while one is in flight. */
	virtual TWeakPtr<IVerseCodeModelProgram> GetProgram() const = 0;

	/** Writes Text as the file at Path, where the next compile reads it. False, with the reason logged, when it cannot. */
	virtual bool SaveSourceText(const FString& Path, const FString& Text) = 0;

	/**
	 * Takes the file at Path out of what the next compile reads: deleted from disk for the editor's compiler, forgotten by a
	 * local one. What a save does to a file a removal left with nothing in it. False, with the reason logged, when it cannot.
	 */
	virtual bool DeleteSourceFile(const FString& Path) = 0;

	/**
	 * Broadcast as a compile starts, before OnCompileStarted and while the program the compile replaces is still whole:
	 * the last moment that program is read. What the compile should find declared is declared here.
	 */
	FSimpleMulticastDelegate& OnProgramReleasing()
	{
		return ProgramReleasingEvent;
	}

	/** Broadcast as a compile starts, after OnProgramReleasing. The previous program is released: anything read from it dangles from here on. */
	FSimpleMulticastDelegate& OnCompileStarted()
	{
		return CompileStartedEvent;
	}

	/** Broadcast once a compile is over. bCompiledAnything is false for a compile that found nothing to compile and left the program as it was. */
	TMulticastDelegate<void(bool bSucceeded, bool bCompiledAnything)>& OnCompileFinished()
	{
		return CompileFinishedEvent;
	}

protected:
	FSimpleMulticastDelegate ProgramReleasingEvent;

	FSimpleMulticastDelegate CompileStartedEvent;

	TMulticastDelegate<void(bool bSucceeded, bool bCompiledAnything)> CompileFinishedEvent;

private:
	friend class FVerseCodeModel;

	friend class FVerseCodeModelSource;

	/** Inputs a local compiler compiles into the same program as this compiler's current one, to compile a variant of it. */
	virtual FVerseCodeModelBuildInputs DescribeInputs() const = 0;
};

#undef UE_API
