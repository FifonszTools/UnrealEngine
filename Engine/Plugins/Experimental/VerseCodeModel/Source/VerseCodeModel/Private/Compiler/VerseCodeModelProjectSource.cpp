// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelProjectSource.h"

#include "Compiler/VerseCodeModelProjectSourceState.h"

FVerseCodeModelProjectSource::FVerseCodeModelProjectSource(FPrivateToken)
	: State(MakeUnique<FState>())
{
}

FVerseCodeModelProjectSource::~FVerseCodeModelProjectSource() = default;
