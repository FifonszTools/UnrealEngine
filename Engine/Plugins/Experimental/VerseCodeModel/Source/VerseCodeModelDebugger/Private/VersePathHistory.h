// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"

/**
 * The Verse paths the debugger has shown, oldest first, and which of them it shows now: what its Back and Forward
 * buttons step through. Visiting a path while stepped back drops the paths ahead, as a web browser does.
 */
class FVersePathHistory
{
public:
	/** Records a path as the one shown now. A visit to the path already shown changes nothing. */
	void Visit(const UE::Core::FVersePath& VersePath);

	/** The path Back leads to, or null when there is none. */
	const UE::Core::FVersePath* PeekBack() const;

	/** The path Forward leads to, or null when there is none. */
	const UE::Core::FVersePath* PeekForward() const;

	/** Steps to the path PeekBack names and returns it, or null when there is none. */
	const UE::Core::FVersePath* GoBack();

	/** Steps to the path PeekForward names and returns it, or null when there is none. */
	const UE::Core::FVersePath* GoForward();

private:
	TArray<UE::Core::FVersePath> VersePaths;

	int32 CurrentIndex = INDEX_NONE;
};
