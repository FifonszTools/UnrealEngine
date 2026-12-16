// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Templates/SharedPointer.h"

class FProperty;
class UClass;
class UFunction;
class UObject;
class UScriptStruct;

namespace verse
{
	class FContentScope;
}

namespace Verse::BPVerseInterop
{
	/**
	 * What the BPVerse dialect needs from the Engine module, which this module does not depend on. Implemented once, 
	 * by the Solaris plugin's SolarisEngine module, which registers the implementation at startup.
	 *
	 * Programs build without Engine and have no implementation: every hook then answers as if nothing were there.
	 * In a build with Engine, using a hook while no implementation is registered is
	 * an error (an ensure), after which it gets the same answers.
	 */
	class IBPVerseEngineHooks
	{
	public:
		virtual ~IBPVerseEngineHooks() = default;

		/** FLatentActionInfo's struct. */
		virtual UScriptStruct* GetLatentActionInfoStruct() const = 0;

		/** Constructs an FLatentActionInfo over the one at Destination. */
		virtual void WriteLatentActionInfo(void* Destination, int32 Linkage, int32 UUID, const TCHAR* ExecutionFunction, UObject* CallbackTarget) const = 0;

		/**
		 * UEngine::GetWorldFromContextObject, logging and returning null when there is none. The world is returned as a
		 * UObject so that callers can hold it without UWorld's definition.
		 */
		virtual UObject* GetWorldFromContextObject(const UObject* WorldContextObject) const = 0;

		/** The number of actions the latent action manager of World (a world from GetWorldFromContextObject) holds for Object. */
		virtual int32 GetNumLatentActionsForObject(UObject* World, UObject* Object) const = 0;

		/** Queues the removal of every action the latent action manager of World holds for Object. */
		virtual void RemoveLatentActionsForObject(UObject* World, UObject* Object) const = 0;

		/**
		 * The functions a write to Property, a replicated (CPF_Net) property of Owner, calls: AActor::FlushNetDormancy if
		 * Owner is an actor class, UNetPushModelHelpers::MarkPropertyDirty, and the parameterless RepNotify function of a
		 * Blueprint class.
		 */
		virtual void PopulateReplicatedPropertyPlan(const UClass& Owner, const FProperty& Property, UFunction*& OutFlushNetDormancy, UFunction*& OutMarkPropertyDirty, UFunction*& OutRepNotify) const = 0;

		/**
		 * The object whose content scope a script object runs under: the object itself if it is an actor, the owner of an
		 * actor component, otherwise the nearest actor in the outer chain, else the object itself.
		 */
		virtual UObject* ResolveScopeOwner(UObject* Object) = 0;

		/**
		 * The live content scope of the actor (or other owner, see ResolveScopeOwner) that Object belongs to, in Object's
		 * world, renewed if the previous one was terminated. Null if Object has no world (a class default object, an object
		 * outside any world) or Verse is not on the game thread. Only valid until the next call that may make or end a scope.
		 */
		virtual const TSharedRef<verse::FContentScope>* FindScopeForObject(UObject* Object) = 0;

		/** Makes Hooks the implementation. There is one: registering a second while one is registered is a fatal error. */
		static BPVERSEINTEROP_API void Register(IBPVerseEngineHooks& Hooks);

		/** Removes Hooks, the registered implementation. Hooks used afterwards answer as a program's do, without an error. */
		static BPVERSEINTEROP_API void Unregister(IBPVerseEngineHooks& Hooks);

		/** The registered implementation, else one that answers as if nothing were there. */
		[[nodiscard]] static BPVERSEINTEROP_API IBPVerseEngineHooks& Get();
	};
}
