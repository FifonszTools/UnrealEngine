// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelCompiler.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"

struct FSolBuildResults;

namespace UE::VerseCodeModel
{

class FCompiledProgram;

/** The editor's Verse compiler, which Solaris runs: this follows its builds and never starts one. */
class FEditorCompiler final : public FVerseCodeModelCompiler
{
public:
	FEditorCompiler();

	virtual ~FEditorCompiler() override;

	UE_NONCOPYABLE(FEditorCompiler);

	virtual TSharedPtr<IVerseCodeModelProgram> Compile() override;

	virtual TWeakPtr<IVerseCodeModelProgram> GetProgram() const override;

	virtual bool SaveSourceText(const FString& Path, const FString& Text) override;

	virtual bool DeleteSourceFile(const FString& Path) override;

private:
	virtual FVerseCodeModelBuildInputs DescribeInputs() const override;

	void HandleBuildStarted(const TSharedRef<FSolBuildResults>& BuildResults);

	void HandleBuildComplete(const TSharedRef<FSolBuildResults>& BuildResults);

	/**
	 * Set by each build this compiler sees complete, failed ones included; none before the first. The IDE has a build
	 * manager from the start, holding no program, so nothing is wrapped until a build has filled it.
	 */
	TSharedPtr<FCompiledProgram> Program;

	/** What the variants of Program are compiled over: made with it, assembled by the first of them, and let go of with it. */
	TSharedPtr<FVerseCodeModelProjectSource> ProjectSource;

	/** Carried over by a build that compiled nothing, which leaves the program the previous build made. */
	bool bProgramSucceeded = true;

	bool bBuildInFlight = false;

	FDelegateHandle BuildStartedHandle;

	FDelegateHandle BuildCompleteHandle;
};

} // namespace UE::VerseCodeModel
