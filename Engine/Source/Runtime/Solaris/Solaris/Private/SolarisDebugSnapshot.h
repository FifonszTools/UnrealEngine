// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "uLang/Common/Text/UTF8String.h"
#include "UObject/Script.h" // For CodeSkipSizeType

/* FSolarisStackFrame
 *****************************************************************************/

struct FSolarisStackFrame
{
	enum class EId : int32 {};

	EId Id; // Unique global identifier of this stack frame
	CodeSkipSizeType ByteCodeOffset; // The byte code offset within the scope
	UFunction* Scope; // The function scope of this frame
};

/* FSolarisDebugSnapshot
 *****************************************************************************/

struct FSolarisDebugSnapshot
{
	FSolarisDebugSnapshot(const UObject* ActiveObject, const FFrame& StackFrame);

	TArray<FSolarisStackFrame> StackFrames;
};
