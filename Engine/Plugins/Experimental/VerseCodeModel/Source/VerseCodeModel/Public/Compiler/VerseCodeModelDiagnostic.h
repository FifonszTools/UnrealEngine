// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Api/VerseCodeModelSource.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"

/** One thing the Verse compiler said about a compile, at a line and column of a source file. */
struct FVerseCodeModelDiagnostic
{
	/** The file the diagnostic is about, as the compile knows it. */
	FString Path;

	/** As the compiler reports it: one-based. */
	int32 Line = 0;

	/** As the compiler reports it: one-based, a byte offset into the UTF-8 line. */
	int32 Column = 0;

	/** The span the diagnostic names, zero-based and end-exclusive, as FVerseCodeModelTextRange counts. */
	FVerseCodeModelTextRange Range;

	FString Message;

	/** Whether it is what made the compile fail, as opposed to a warning or a note. */
	bool bIsError = false;
};
