// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelResult.h"

#include "VerseCodeModelLog.h"

FVerseCodeModelResult FVerseCodeModelResult::Refused(FText InReason)
{
	UE_LOGF(LogVerseCodeModel, Verbose, "%ls", *InReason.ToString());

	FVerseCodeModelResult Result;
	Result.Reason = MoveTemp(InReason);
	return Result;
}
