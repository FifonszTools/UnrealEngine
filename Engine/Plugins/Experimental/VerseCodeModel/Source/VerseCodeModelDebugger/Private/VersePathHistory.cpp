// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePathHistory.h"

void FVersePathHistory::Visit(const UE::Core::FVersePath& VersePath)
{
	if (VersePaths.IsValidIndex(CurrentIndex) && VersePaths[CurrentIndex] == VersePath)
	{
		return;
	}

	VersePaths.SetNum(CurrentIndex + 1);
	VersePaths.Add(VersePath);
	++CurrentIndex;
}

const UE::Core::FVersePath* FVersePathHistory::PeekBack() const
{
	return VersePaths.IsValidIndex(CurrentIndex - 1) ? &VersePaths[CurrentIndex - 1] : nullptr;
}

const UE::Core::FVersePath* FVersePathHistory::PeekForward() const
{
	return VersePaths.IsValidIndex(CurrentIndex + 1) ? &VersePaths[CurrentIndex + 1] : nullptr;
}

const UE::Core::FVersePath* FVersePathHistory::GoBack()
{
	const UE::Core::FVersePath* const VersePath = PeekBack();
	if (VersePath != nullptr)
	{
		--CurrentIndex;
	}
	return VersePath;
}

const UE::Core::FVersePath* FVersePathHistory::GoForward()
{
	const UE::Core::FVersePath* const VersePath = PeekForward();
	if (VersePath != nullptr)
	{
		++CurrentIndex;
	}
	return VersePath;
}
