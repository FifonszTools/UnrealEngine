// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelToolsTarget.h"

#include "Compiler/VerseCodeModelCompiler.h"
#include "CoreGlobals.h"
#include "Misc/AssertionMacros.h"
#include "VerseCodeModelTransactionContext.h"

// Game thread only, as the tools are.
static const FScopedVerseCodeModelToolsTarget* GCurrentToolsTarget = nullptr;

FScopedVerseCodeModelToolsTarget::FScopedVerseCodeModelToolsTarget(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, TSharedPtr<FVerseCodeModelCompiler> InCompiler)
	: Transactions(InTransactions)
	, Compiler(MoveTemp(InCompiler))
	, Previous(GCurrentToolsTarget)
{
	check(IsInGameThread());
	GCurrentToolsTarget = this;
}

FScopedVerseCodeModelToolsTarget::~FScopedVerseCodeModelToolsTarget()
{
	check(GCurrentToolsTarget == this);
	GCurrentToolsTarget = Previous;
}

const FScopedVerseCodeModelToolsTarget* FScopedVerseCodeModelToolsTarget::Get()
{
	return GCurrentToolsTarget;
}
