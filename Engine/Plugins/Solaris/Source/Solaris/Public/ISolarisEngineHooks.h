// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Templates/SharedPointer.h"

class UClass;
class UWorld;

namespace verse
{
	class FContentScope;
}

namespace Verse
{
	/**
	 * What Solaris needs from the Engine module and from engine plugins. Implemented once,
	 * by the Solaris plugin's SolarisEngine module, which registers the implementation at startup.
	 *
	 * Programs build without Engine and have no implementation: every hook then answers as if nothing were there.
	 * In a build with Engine, using a hook while no implementation is registered is
	 * an error (an ensure), after which it gets the same answers.
	 */
	class ISolarisEngineHooks
	{
	public:
		virtual ~ISolarisEngineHooks() = default;

		/**
		 * The world's own renewable content scope: what Verse of classes outside the BPVerse dialect entered from the engine
		 * in this world runs under, and every entry when `verse.BPVerse.ActorScopes` is off. Null if World is null.
		 */
		virtual const TSharedRef<verse::FContentScope>* FindWorldScope(UWorld* World) = 0;

		/** The world Verse reached with no script frame in a world runs in: the world that is ticking, else GWorld. */
		virtual UWorld* GetFallbackWorld() const = 0;

		/** UGameFeaturesSubsystem::GetPluginsToCook: the plugins a DLC cook cooks. */
		virtual void GetPluginsToCook(TSet<FString>& OutPlugins) const = 0;

#if WITH_EDITOR
		/** The status of the Blueprint that generated Class (EBlueprintStatus, as an integer), or -1 if no Blueprint did. */
		virtual int32 GetBlueprintStatus(const UClass& Class) const = 0;
#endif

		/** Makes Hooks the implementation. There is one: registering a second while one is registered is a fatal error. */
		static SOLARIS_API void Register(ISolarisEngineHooks& Hooks);

		/** Removes Hooks, the registered implementation. Hooks used afterwards answer as a program's do, without an error. */
		static SOLARIS_API void Unregister(ISolarisEngineHooks& Hooks);

		/** The registered implementation, else one that answers as if nothing were there. */
		[[nodiscard]] static SOLARIS_API ISolarisEngineHooks& Get();
	};
}
