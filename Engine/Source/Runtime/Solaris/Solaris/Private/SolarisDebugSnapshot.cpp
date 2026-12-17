// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisDebugSnapshot.h"
#include "UObject/Stack.h"

FSolarisDebugSnapshot::FSolarisDebugSnapshot(const UObject* ActiveObject, const FFrame& StackFrame)
{
	static FSolarisStackFrame::EId CurrentStackFrameId = FSolarisStackFrame::EId(0);

	for (const FFrame* Frame = &StackFrame; Frame; Frame = Frame->PreviousFrame)
	{
		CurrentStackFrameId = FSolarisStackFrame::EId(int32(CurrentStackFrameId) + 1);
		CodeSkipSizeType ByteCodeOffset = CodeSkipSizeType(Frame->Code - Frame->Node->Script.GetData() - 1);
		StackFrames.Add({ CurrentStackFrameId, ByteCodeOffset, Frame->Node });
	}
}
