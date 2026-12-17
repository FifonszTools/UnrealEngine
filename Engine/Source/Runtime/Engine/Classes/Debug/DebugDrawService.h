// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "ShowFlags.h"
#include "Containers/Map.h"
#include "Debug/DebugDrawerHandle.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Misc/TransactionallySafeCriticalSection.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "DebugDrawService.generated.h"

class APlayerController;
class FCanvas;
class FSceneView;
class FSceneViewFamily;
class FViewport;
class UCanvas;

/** 
 * Delegate called when rendering a viewport and the associated engine flag is set.
 */
using FDebugDrawDelegate = TDelegate<void(UCanvas*, APlayerController*), FTransactionallySafeDelegateUserPolicy>;

/**
 * Debug drawing for a show flag registered with UDebugDrawService::RegisterDrawer. One instance exists per viewport while
 * its show flag is set. Destroyed when the show flag is cleared, the viewport goes away or the drawer is unregistered.
 * Called on the game thread. Must not register or unregister drawers from its functions or destructor.
 */
class IDebugDrawer
{
public:
	virtual ~IDebugDrawer() = default;

	/** Called before the viewport's view family is sent to the renderer, e.g. to add render requests to it. */
	virtual void Setup(FSceneViewFamily& ViewFamily)
	{ }

	/** Called after the view family was sent to the renderer, once per view, with the canvas set up for that view. */
	virtual void Draw(UCanvas* Canvas, APlayerController* PlayerController) = 0;

	/** Whether to unregister the drawer, e.g. when the object it draws for was destroyed. Checked after Setup and Draw. */
	virtual bool IsExpired() const
	{
		return false;
	}
};

/** Creates the drawer instance for a viewport. Must not return null. */
using FDebugDrawerFactory = TFunction<TUniquePtr<IDebugDrawer>()>;

/**
 * The debug drawer instances of one viewport. Viewport clients own one and pass it to UDebugDrawService::Setup and Draw.
 * Must not be destroyed while drawers are called.
 */
class FDebugDrawServiceContext
{
public:
	ENGINE_API FDebugDrawServiceContext();
	ENGINE_API ~FDebugDrawServiceContext();

	UE_NONCOPYABLE(FDebugDrawServiceContext);

	/** Destroys the drawer instances, for viewports that skip UDebugDrawService::Setup and Draw. Must not be called while drawers are called. */
	ENGINE_API void Reset();

private:
	friend class UDebugDrawService;

	/** By registration handle. */
	TMap<FDebugDrawerHandle, TUniquePtr<IDebugDrawer>> Drawers;
};

UCLASS(config=Engine, MinimalAPI)
class UDebugDrawService : public UBlueprintFunctionLibrary
{
	GENERATED_UCLASS_BODY()

	/** Registers DrawerType, default constructing an instance per viewport, see RegisterDrawer above. */
	template<typename DrawerType>
	static FDebugDrawerHandle RegisterDrawer(const TCHAR* Name)
	{
		static_assert(std::is_base_of_v<IDebugDrawer, DrawerType>, "DrawerType must derive from IDebugDrawer.");
		return RegisterDrawer(Name, []() -> TUniquePtr<IDebugDrawer>
		{
			return MakeUnique<DrawerType>();
		});
	}

	/**
	 * Registers a delegate for the show flag called Name: a drawer that only draws. Must not be called while drawers are called.
	 * Returns an invalid handle if there's no such show flag. Otherwise, when UE_ENABLE_DEBUG_DRAW_SERVICE is 0, returns a valid handle that never draws.
	 */
	static ENGINE_API FDebugDrawerHandle Register(const TCHAR* Name, const FDebugDrawDelegate& NewDelegate);

	/** Unregisters a drawer or delegate and destroys its instances. Must not be called while drawers are called. */
	static ENGINE_API void Unregister(FDebugDrawerHandle HandleToRemove);

	/**
	 * Sets up the drawers of the view family's show flags before the view family is rendered, see IDebugDrawer::Setup.
	 * Call it every frame, also when rendering is skipped, so instances of drawers whose show flag is cleared are destroyed.
	 */
	static ENGINE_API void Setup(FDebugDrawServiceContext& Context, FSceneViewFamily& ViewFamily);

	/** Draws debug canvas that has already been initialized to a viewport */
	static ENGINE_API void Draw(const FEngineShowFlags& Flags, FDebugDrawServiceContext& Context, UCanvas* Canvas, APlayerController* PlayerController = nullptr);

	/** Initialize a debug canvas object then calls above draw. If CanvasObject is null it will find/create it for you */
	static ENGINE_API void Draw(const FEngineShowFlags& Flags, FDebugDrawServiceContext& Context, FViewport* Viewport, FSceneView* View, FCanvas* Canvas, UCanvas* CanvasObject = nullptr, APlayerController* PlayerController = nullptr);

private:
	friend class FDebugDrawServiceContext;

	struct FRegistration
	{
		FDebugDrawerHandle Handle;
		uint32 FlagIndex;
		FDebugDrawerFactory Factory;
	};

	/**
	 * Registers a drawer for the show flag called Name: viewports with the show flag set create an instance with Factory.
	 * Returns an invalid handle if there's no such show flag. Otherwise, when UE_ENABLE_DEBUG_DRAW_SERVICE is 0, returns a valid handle that never draws.
	 * Must not be called while drawers are called.
	 */
	static ENGINE_API FDebugDrawerHandle RegisterDrawer(const TCHAR* Name, FDebugDrawerFactory Factory);

	/**
	 * Calls Visitor with the instance in Context of each drawer whose show flag is set, and destroys the others' instances.
	 * Not reentrant.
	 */
	static void ForEachDrawer(const FEngineShowFlags& Flags, FDebugDrawServiceContext& Context, TFunctionRef<void(IDebugDrawer&)> Visitor);

	/** Destroys the registration's instances and removes it. Requires DelegatesLock. */
	static void RemoveRegistration(FDebugDrawerHandle Handle);

	/**
	 * Synchronization object for delegate registration since it can happen from multiple threads.
	 * e.g.
	 *		primitives added in batch through
	 *			ParallelFor(AddPrimitiveBatches.Num(), [&](int32 Index)
	 *			{
	 *				FTaskTagScope Scope(ETaskTag::EParallelGameThread);
	 *				Scene->AddPrimitive(...);
	 *			}
	 *		or
	 *			RecreateRenderState_Concurrent that will unregister and register delegates from multiple threads.
	 */
	static FTransactionallySafeCriticalSection DelegatesLock;

	/** Sorted by flag index, then registration order, which is the order drawers are called in. */
	static TArray<FRegistration> Registrations;

	/** All live contexts, so Unregister can destroy the instances of a drawer. */
	static TArray<FDebugDrawServiceContext*> Contexts;

	/** Whether drawers are being called or destroyed, during which registrations and contexts must not change. Requires DelegatesLock. */
	static bool bCallingDrawers;
};
