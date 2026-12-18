// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelRefusal.h"

#include "Templates/UnrealTemplate.h"
#include "VerseCodeModelLog.h"

namespace UE::VerseCodeModel::Private
{

void FRefusalReasons::Add(FString Reason)
{
	Reasons.Add(MoveTemp(Reason));
}

FText FRefusalReasons::GetReason(const FText& Fallback) const
{
	return Reasons.IsEmpty() ? Fallback : FText::FromString(FString::Join(Reasons, TEXT(" ")));
}

void FRefusalReasons::Log() const
{
	for (const FString& Reason : Reasons)
	{
		UE_LOGF(LogVerseCodeModel, Log, "%ls", *Reason);
	}
}

} // namespace UE::VerseCodeModel::Private
