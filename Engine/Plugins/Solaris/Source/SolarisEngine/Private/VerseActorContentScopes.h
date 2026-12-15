// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"

class UObject;
class UWorld;

namespace verse
{
	class FContentScope;
}

/**
 * Owns the content scopes Verse runs under in the BPVerse dialect, where Verse classes derive from reflected engine
 * classes (`using { /Script/Engine }`) and override engine events. There is one renewable scope per actor: Verse
 * entered from the engine on behalf of an actor (its events, timers, delegates, latent actions) runs under that actor's
 * scope, so the tasks it spawns belong to the actor. A runtime error terminates the active scope, which frees every
 * task of that scope (task_group::TerminateAll): with per-actor scopes an error in one of an actor's tasks ends all of
 * that actor's tasks, timers, loops and subscriptions and nothing else, and the actor keeps working afterwards because
 * its scope is renewed on its next entry. An actor's scope is terminated when the actor is destroyed or removed from
 * its world, and every scope of a world when the world is cleaned up (PIE end, level transition, shutdown).
 *
 * A scope's instantiation outer is the actor, not the world: FContentScope::GetWorldContext() returns the outer and
 * Verse.org/Simulation's Sleep calls GetWorld() on it to reach the timer manager.
 *
 * Scopes are kept per world, for any world Verse runs in (Editor, PIE and Game alike: Verse also runs in a plain editor
 * map), in a plain registry; actor lifetimes are observed through the world's native OnActorDestroyed and
 * OnActorRemovedFromWorld delegates and FWorldDelegates::OnWorldCleanup instead of AActor::OnEndPlay.
 *
 * Solaris and BPVerseInterop reach the scopes through their engine hooks, which SolarisEngine implements with these:
 * Verse::FallbackContentScope (Solaris) hands them to the BPVerse entry thunk (Verse::BPVerseDialect, through its entry
 * hooks) and to Verse reached without passing a UFunction boundary.
 */
namespace Verse::ActorContentScopes
{
	/** Installs the world delegates. Called from SolarisEngine's startup and shutdown. */
	void Startup();
	void Shutdown();

	/**
	 * The object whose scope a script object runs under: the object itself if it is an actor, the owner of an actor
	 * component, otherwise the nearest actor in the outer chain, else the object itself.
	 */
	UObject* ResolveScopeOwner(UObject* Object);

	/**
	 * The live scope of the actor (or other owner, see ResolveScopeOwner) that Object belongs to, in Object's world.
	 * Renewed if the previous one was terminated. Null if Object has no world (a class default object, an object
	 * outside any world) or Verse is not on the game thread. Only valid until the next call that may make or end a scope.
	 */
	const TSharedRef<verse::FContentScope>* FindScopeForObject(UObject* Object);

	/**
	 * One renewable scope on the world itself: what Verse of non-dialect classes entered from the engine in this world
	 * runs under (what every such entry got before per-actor scopes), and every entry when `verse.BPVerse.ActorScopes`
	 * is off. Null if World is null.
	 */
	const TSharedRef<verse::FContentScope>* FindWorldScope(UWorld* World);
}
