// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/Object.h"

#include "VerseStmLibrary.generated.h"

#define UE_API VERSENATIVE_API

class UFunction;

namespace UE::Verse
{
	/** Whether creator-authored (non-Epic) Verse code is forbidden from running in this process context. */
	UE_API bool IsUserVerseCodeDisallowed();
}

UCLASS(MinimalAPI)
class UVerseStmLibrary : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(CustomThunk) static UE_API /*void*/ void StmEnabled();
	UFUNCTION(CustomThunk) static UE_API /*void*/ void StmBegin();
	UFUNCTION(CustomThunk) static UE_API /*void*/ void StmRollback();
	UFUNCTION(CustomThunk) static UE_API /*void*/ void StmCommit();
	UFUNCTION(CustomThunk) static UE_API /*void*/ void StmEnterFrame();
	UFUNCTION(CustomThunk) static UE_API /*void*/ void StmLeaveFrame();
	UFUNCTION(CustomThunk) static UE_API /*void*/ void EnforceClientPredictsBudget();

	DECLARE_FUNCTION(execStmEnabled);
	DECLARE_FUNCTION(execStmBegin);
	DECLARE_FUNCTION(execStmRollback);
	DECLARE_FUNCTION(execStmCommit);
	DECLARE_FUNCTION(execStmEnterFrame);
	DECLARE_FUNCTION(execStmLeaveFrame);
	DECLARE_FUNCTION(execEnforceClientPredictsBudget);
};

#undef UE_API
