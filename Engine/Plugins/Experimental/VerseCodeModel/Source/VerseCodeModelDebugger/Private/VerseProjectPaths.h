// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"

namespace VerseCodeModelDebugger
{

/**
 * The root Verse paths of the open Verse project's content dirs: what "this project" means when a picker
 * is not showing every Verse path. A content dir no plugin mounts into the Verse path space is logged
 * and left out.
 */
TArray<UE::Core::FVersePath> GetProjectRootVersePaths();

} // namespace VerseCodeModelDebugger
