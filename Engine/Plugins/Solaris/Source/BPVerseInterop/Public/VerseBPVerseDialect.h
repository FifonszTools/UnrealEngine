// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Templates/SharedPointer.h"
#include "UObject/CoreNative.h"
#include "UObject/Script.h"

class UClass;
class UObject;
class UStruct;
struct FFrame;

namespace verse
{
	class FContentScope;
}

/**
 * Runtime side of the BPVerse dialect (uLang::EVerseDialect::BPVerse): Verse that derives from reflected UE classes or
 * Blueprint classes (bound at name lookup by Verse::ScriptReflection through `using { /Script/<Module> }` or
 * `using { /<Root>/<Dir> }`) and overrides engine events such as ReceiveBeginPlay. Such classes are entered by the
 * engine through UObject::ProcessEvent with no Verse content scope guard active, and the dialect gives them one scope
 * per actor (Verse::ActorContentScopes).
 *
 * A package is compiled as BPVerse when it reaches UE reflection: it imports a `/Script/` module or a content path, or
 * depends on a package that does (CSourceProject::ApplyPackageDialects, once the project has turned on the
 * `verse.UObjectBinding` console variable). The class generator stamps every class of a BPVerse package with
 * VCLASS_BPVerseDialect. Nothing here applies to a class without that flag, so ordinary Verse, in the same build or
 * not, is untouched.
 */
namespace Verse::BPVerseDialect
{
	/** True if Class, or the nearest UVerseClass among its superclasses (a Blueprint child of a Verse class), carries VCLASS_BPVerseDialect. */
	BPVERSEINTEROP_API bool IsBPVerseDialectClass(const UClass* Class);

	/** The `verse.BPVerse.ActorScopes` console variable: per-actor scopes and the entry thunk's guard are in effect. */
	BPVERSEINTEROP_API bool AreActorScopesEnabled();

	/**
	 * Installs the dialect entry thunk as the native function pointer of every non-native UFunction of a dialect
	 * class: of LinkedStruct itself if it is such a UFunction, of all its functions if it is such a UClass. Called by
	 * the UObject generator right after it binds and links a struct, and for a class loaded from a cooked _Verse package
	 * by FVerseVMEngineEnvironment::PostLoadVerseClass once its functions are post-loaded and bound (a game has no
	 * generator; VCLASS_BPVerseDialect is serialized with the class); a no-op for anything that is not a dialect class
	 * or one of its functions, and for coroutine task classes, which are only ever entered from a Verse task's Update.
	 * The thunk runs the function under the actor's content scope through the backend's inner entry (FEntryHooks), and
	 * applies the error policy. It is reached from UObject::ProcessEvent and, because the Blueprint VM honours a
	 * redirected native pointer for script functions, from script-to-script calls too.
	 */
	BPVERSEINTEROP_API void InstallEntryThunks(UStruct* LinkedStruct);

	/** How a backend's inner entry (FEntryHooks::InnerEntry) ended. */
	enum class EEntryResult : uint8
	{
		Completed,
		/** A Verse runtime error ended the call: the entry thunk applies the error policy. */
		Error,
	};

	/**
	 * What the entry thunk needs from the backend. Set once at startup, before any thunk is installed.
	 *   - TryGetEntryScope: the scope Verse entered from the engine should run under, resolved for the object of the top
	 *     script frame, or null when a scope guard is already active (a nested entry runs under the active guard's
	 *     scope). The scope resolution belongs to the backend's module (Verse::FallbackContentScope in Solaris).
	 *   - InnerEntry: runs the dialect function under the scope the thunk established (the active guard's) and says
	 *     whether a Verse runtime error ended it. ReplacedFunc is the native function the thunk replaced on the
	 *     UFunction: UObject::ProcessInternal for a Blueprint VM script function.
	 *
	 * The thunk owns what happens around the inner entry, so every backend behaves the same: the scope, and the error
	 * policy. On an error the content scope the call ran under is terminated, which ends that actor's tasks and nothing
	 * else (the scope is renewed on the actor's next entry), and the call returns to its native caller, which has no
	 * error channel (ProcessEvent), with a zero return value.
	 */
	struct FEntryHooks
	{
		const TSharedRef<verse::FContentScope>* (*TryGetEntryScope)() = nullptr;
		EEntryResult (*InnerEntry)(FNativeFuncPtr ReplacedFunc, UObject* Context, FFrame& Stack, RESULT_DECL) = nullptr;
	};
	BPVERSEINTEROP_API void SetEntryHooks(const FEntryHooks& Hooks);

	/** Binds the Verse::FBPVerseRuntimeDelegates this module implements. */
	BPVERSEINTEROP_API void BindRuntimeDelegates();
}
