// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"

namespace verse
{
	class FContentScope;
}

namespace Verse::FallbackContentScope
{
	// Owns the content scope Verse runs under when no scope guard is active, which is how Verse arrives through a
	// function the BPVerse dialect's entry thunk is not installed on (a class loaded rather than generated, or not a
	// dialect class). The scope is resolved for the object of the top script frame: the actor scope of a BPVerse dialect
	// object, the world scope for any other object in a world (both from SolarisEngine, through the engine hooks); a process-wide
	// scope for worldless or off-thread callers. The guard chain (verse::FContentScopeGuard) knows nothing of this: only
	// Solaris's own BPVM entry points ask here, so for the rest of the engine "a scope is active" keeps meaning a guard
	// was pushed.
	void Startup();
	void Shutdown();

	// The scope BPVM-side Verse runs under: the active guard's scope, else the fallback resolved as above. Only valid
	// until the next call that may make or end a scope.
	const TSharedRef<verse::FContentScope>& GetActiveOrFallbackScope();

	// For the dialect entry thunk: the scope Verse entered from the engine should run under, resolved as above for the
	// object of the top script frame, or null when a scope guard is already active (a nested entry runs under the
	// active guard's scope, as all Verse does). Only valid until the next call that may make or end a scope.
	const TSharedRef<verse::FContentScope>* TryGetEntryScope();
}
