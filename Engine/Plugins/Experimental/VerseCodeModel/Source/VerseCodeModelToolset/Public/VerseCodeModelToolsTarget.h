// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"

class FVerseCodeModelCompiler;
class FVerseCodeModelTransactionContext;

/**
 * Points every UVerseCodeModelTools function at Transactions' code model, recording undo through Transactions, for as
 * long as it lives. Without one the tools use the editor's code model and transactions. For tests over a code model of
 * their own.
 */
class VERSECODEMODELTOOLSET_API FScopedVerseCodeModelToolsTarget
{
public:
	/**
	 * @param InCompiler	The compiler the code model was made over, whose last build GetBuildInfo reports; null to report
	 *						none, since a code model does not hand out its compiler.
	 */
	explicit FScopedVerseCodeModelToolsTarget(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, TSharedPtr<FVerseCodeModelCompiler> InCompiler = nullptr);

	/** Restores the target that was current before this one. */
	~FScopedVerseCodeModelToolsTarget();

	UE_NONCOPYABLE(FScopedVerseCodeModelToolsTarget)

	/** The innermost target alive, or null when the tools use the editor's. */
	static const FScopedVerseCodeModelToolsTarget* Get();

	TSharedRef<FVerseCodeModelTransactionContext> Transactions;

	TSharedPtr<FVerseCodeModelCompiler> Compiler;

private:
	const FScopedVerseCodeModelToolsTarget* Previous = nullptr;
};
