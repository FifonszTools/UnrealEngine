// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"

class FVerseCodeModel;

namespace UE::VerseCodeModelDebugger
{

/**
 * The body tree of every function the class at VersePath declares, one node per line: the step from the parent, the
 * kind, what the kind carries, the node path and the first line of the source text. A function with no tree says why.
 *
 * @return Empty when the model has no class at VersePath.
 */
FString PrintFunctionBodies(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

} // namespace UE::VerseCodeModelDebugger
