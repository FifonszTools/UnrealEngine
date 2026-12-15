// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ObjectKey.h"

class UFuelMinimalEngine;
class UGameInstance;
class USceneCaptureComponent;
class UWorld;

namespace UE::Fuel
{
	enum class EPlayWorldTeardownFlags : uint8
	{
		None = 0,
		ClearPIEPackageNames = 1 << 0,
		CollectGarbage = 1 << 1,
	};
	ENUM_CLASS_FLAGS(EPlayWorldTeardownFlags);

	/**
	 * Manages headless PIE play worlds created by Fuel and deterministic fixed-delta ticking for worlds.
	 * Owned by UFuelMinimalEngine and torn down in UFuelMinimalEngine::PreExit.
	 */
	class FPlayWorlds
	{
	public:
		FPlayWorlds() = default;
		explicit FPlayWorlds(UFuelMinimalEngine& InEngine);
		UE_NONCOPYABLE(FPlayWorlds);

		/**
		 * Duplicates the engine's current editor world into a headless PIE play world (EWorldType::PIE),
		 * creates its UGameInstance, registers its FWorldContext (so UUnrealEditorSubsystem::GetGameWorld
		 * finds it), initializes actors, and runs BeginPlay without touching Slate or GUnrealEd.
		 *
		 * The editor world must be live and initialized. Each call allocates a unique PIEInstance ID so
		 * multiple play worlds can coexist. If rendering is already up, the play world gets a real renderer
		 * scene and FX system before BeginPlay activates Niagara components. Fuel's core render ticker skips
		 * managed play worlds; advance them deterministically with TickWorld.
		 * Game thread only. Returns the new play world, or null with OutError set.
		 */
		[[nodiscard]] UWorld* CreatePlayWorld(FString* OutError = nullptr);

		/**
		 * Advances a Fuel-managed play world by NumFrames deterministic steps of DeltaSeconds each.
		 * Note that UWorld::Tick still applies AWorldSettings::FixupDeltaSeconds (time dilation and
		 * Min/MaxUndilatedFrameTime clamping).
		 *
		 * Each frame pumps async asset/shader compilation and streaming, brackets the frame like FEngineLoop::Tick,
		 * ticks World with LEVELTICK_All (which ticks capture components as well), sends end-of-frame updates,
		 * and renders any queued scene captures in World inside the same frame bracket (preserving GPU Niagara
		 * dispatches, motion blur history, Lumen, and temporal anti-aliasing). Headless play worlds without scene
		 * captures incur no rendering overhead. When Fuel.Rendering.GameViewCaptureDefaults is enabled, newly seen
		 * scene captures in World receive game-view defaults plus SeparateTranslucency and MotionBlur. Pending
		 * shader/asset compilation is flushed before drawing so frames do not render fallback materials.
		 * Game thread only. Returns true on success, or false with OutError set.
		 */
		bool TickWorld(UWorld* World, float DeltaSeconds = 1.0f / 30.0f, int32 NumFrames = 1, FString* OutError = nullptr);

		/**
		 * Tears down a Fuel-created play world cleanly without touching Slate or GUnrealEd: ends play,
		 * shuts down its UGameInstance, cleans up the world, destroys its FWorldContext, restores GWorld
		 * to the editor world, and clears PIE soft-object-path remaps when the last Fuel play world ends.
		 * Game thread only. Returns true on success, or false with OutError set.
		 */
		bool DestroyPlayWorld(UWorld* World, FString* OutError = nullptr);

		/** True if World is currently tracked as a Fuel-managed play world. */
		bool IsManagedPlayWorld(const UWorld* World) const;

		/** Destroys any remaining Fuel-managed play worlds. Safe to call multiple times during shutdown. */
		void Shutdown();

	private:
		int32 AllocatePIEInstanceId() const;
		void PruneStaleCaptureDefaults();
		bool DestroyPlayWorldInternal(UWorld* World, EPlayWorldTeardownFlags TeardownFlags, FString* OutError);
		void TeardownPlayWorld(UWorld* World, UGameInstance* OwningGameInstance, int32 PIEInstanceId, EPlayWorldTeardownFlags TeardownFlags);

		UFuelMinimalEngine* Engine = nullptr;
		TSet<TObjectKey<UWorld>> ManagedPlayWorlds;
		TSet<TObjectKey<USceneCaptureComponent>> CapturesWithDefaults;
		bool bIsTickingWorld = false;
	};
}
