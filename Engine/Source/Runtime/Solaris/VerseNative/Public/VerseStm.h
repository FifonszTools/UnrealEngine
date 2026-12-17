// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/CoreMisc.h"
#include "Templates/Function.h"

class FMapProperty;
class FProperty;
class FString;

namespace Verse
{
namespace Stm
{
#if !WITH_VERSE_VM
	namespace Detail
	{
		extern VERSENATIVE_API int32 StmLevel;
	}

	// Should not be needed in correct code, but can be useful if something breaks.
	// Will throw away any saved state.
	void StmClear();
#endif

	// Rollback everything, used when raising a verse runtime error.
	// Included in the RAISE_VERSE_RUNTIME_ERROR macro
	VERSENATIVE_API void StmRollbackAll();

	// Can be used to verify that STM is empty.
	VERSENATIVE_API bool IsStmEmpty();

	// True if in a failure context, and hence may need to rollback later.
#if WITH_VERSE_VM
	VERSENATIVE_API bool StmActive();
#else
	FORCEINLINE bool StmActive()
	{
		return Detail::StmLevel > 0;
	}
#endif

	// Add the necessary data to restore this property in case of rollback.
	// Call before first modification of the property.
	// Noop if StmActive() returns false.
	VERSENATIVE_API void StmSave(FProperty* Prop, void* Addr, bool bLocal);

#if !WITH_VERSE_VM
	// Record a character write into a Verse string (`FNativeString`). Upon rollback, restores `OldChar` at `Index`.
	VERSENATIVE_API void StringCharWrite(void* String, int32 Index, uint8 OldChar, bool bLocal);

	// Shift active StmList addresses in [OldBegin, OldBegin + NumBytes) to NewBegin after `Map` reallocates its pair
	// storage in place. Stops once all `OldNum` entries of `Map` or an outer PropertyWrite covering `Map` have been passed.
	VERSENATIVE_API void StmRebase(const void* Map, const void* OldBegin, size_t NumBytes, void* NewBegin, int32 OldNum);

	// Need to keep track of when entering and leaving stack frames.
	VERSENATIVE_API void StmEnterFrame();
	// Information related to local variables are pruned when leaving a stack frame.
	VERSENATIVE_API void StmLeaveFrame();
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
	VERSENATIVE_API int32 StmFrameDepth();
#endif

	// Record a map add.  Upon rollback, the added `Key` is removed.
	VERSENATIVE_API void MapPropertyAdd(const FMapProperty* MapProperty, const void* Map, void* Key, bool bLocal);
#endif

	// Add callback that will be called in the case of rollback.
	// Noop if StmActive() returns false.
	VERSENATIVE_API void OnRollback(TFunction<void()>&& Rollback);

	// Add callback that will be called in the case of commit.
	// Immediately calls the function if StmActive() returns false.
	VERSENATIVE_API void OnCommit(TFunction<void()>&& Commit);

#if !WITH_VERSE_VM
	// Record a persistent `var` `weak_map` write.  Upon the root transaction
	// committing, a single `Updated` broadcast will occur containing all
	// written `Path`/`Key` pairs if any call to `PersistentVarUpdated`
	// occurred.
	VERSENATIVE_API void PersistentVarUpdated(FString Path, FString RelativePath, const FMapProperty*, const void* Map, void* Key);
#endif
}
}
