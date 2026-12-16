// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/VerbToolsetTestTypes.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerbToolsetTestTypes)

bool FVerbToolsetTestFilter::Evaluate(const TConstStructView<FVerbMessageBase>& MessageData) const
{
	const FVerbToolsetTestMessage* Message = MessageData.GetPtr<FVerbToolsetTestMessage>();
	if (!Message)
	{
		return false;
	}
	return Message->Count >= MinCount && (RequiredTag.IsNone() || Message->Tag == RequiredTag);
}

double FVerbToolsetTestFilter::GetDelta(const TConstStructView<FVerbMessageBase>& MessageData) const
{
	const FVerbToolsetTestMessage* Message = MessageData.GetPtr<FVerbToolsetTestMessage>();
	return Message ? static_cast<double>(Message->Count) : 0.0;
}
