// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"

namespace UE::VerseCodeModelDebugger
{

/**
 * Console command: asks one listing of the code model, with no picker over it, the searches the pickers ask, one after
 * the other, and logs what each took in frames. The listing logs its own timings. With Quit the editor exits at the end.
 */
void BenchListingsCommand(const TArray<FString>& Args);

} // namespace UE::VerseCodeModelDebugger
