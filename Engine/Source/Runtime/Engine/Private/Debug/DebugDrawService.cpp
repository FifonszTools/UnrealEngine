// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Debug/DebugDrawService.h"
#include "EngineDefines.h"
#include "SceneView.h"
#include "UObject/Package.h"
#include "Engine/Canvas.h"
#include "Misc/ScopeLock.h"
#include "Templates/UnrealTemplate.h"
#if !UE_ENABLE_DEBUG_DRAW_SERVICE
#include "UnrealEngine.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(DebugDrawService)

FTransactionallySafeCriticalSection UDebugDrawService::DelegatesLock;

#if UE_ENABLE_DEBUG_DRAW_SERVICE
TArray<UDebugDrawService::FRegistration> UDebugDrawService::Registrations;
TArray<FDebugDrawServiceContext*> UDebugDrawService::Contexts;
bool UDebugDrawService::bCallingDrawers = false;

namespace UE::DebugDrawService::Private
{
	/** The drawer of a delegate registered with UDebugDrawService::Register. */
	class FDelegateDrawer final : public IDebugDrawer
	{
	public:
		explicit FDelegateDrawer(const FDebugDrawDelegate& InDelegate)
			: Delegate(InDelegate)
		{
		}

		virtual void Draw(UCanvas* Canvas, APlayerController* PlayerController) override
		{
			Delegate.ExecuteIfBound(Canvas, PlayerController);
		}

		// Like the multicast delegate this replaced, which compacted bindings whose object was destroyed
		virtual bool IsExpired() const override
		{
			return !Delegate.IsBound();
		}

	private:
		FDebugDrawDelegate Delegate;
	};
}
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE

FDebugDrawServiceContext::FDebugDrawServiceContext()
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	UE::TScopeLock ScopeLock(UDebugDrawService::DelegatesLock);
	UDebugDrawService::Contexts.Add(this);
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

FDebugDrawServiceContext::~FDebugDrawServiceContext()
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	UE::TScopeLock ScopeLock(UDebugDrawService::DelegatesLock);
	checkf(!UDebugDrawService::bCallingDrawers, TEXT("FDebugDrawServiceContext must not be destroyed while drawers are called."));
	TGuardValue<bool> CallingDrawersGuard(UDebugDrawService::bCallingDrawers, true);

	UDebugDrawService::Contexts.RemoveSingleSwap(this);
	Drawers.Empty();
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

void FDebugDrawServiceContext::Reset()
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	UE::TScopeLock ScopeLock(UDebugDrawService::DelegatesLock);
	checkf(!UDebugDrawService::bCallingDrawers, TEXT("FDebugDrawServiceContext must not be reset while drawers are called."));
	TGuardValue<bool> CallingDrawersGuard(UDebugDrawService::bCallingDrawers, true);

	Drawers.Empty();
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

UDebugDrawService::UDebugDrawService(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

FDebugDrawerHandle UDebugDrawService::RegisterDrawer(const TCHAR* Name, FDebugDrawerFactory Factory)
{
	const int32 FlagIndex = FEngineShowFlags::FindIndexByName(Name);

	if (FlagIndex == INDEX_NONE)
	{
		return FDebugDrawerHandle();
	}

#if UE_ENABLE_DEBUG_DRAW_SERVICE
	UE::TScopeLock ScopeLock(DelegatesLock);
	checkf(!bCallingDrawers, TEXT("UDebugDrawService::RegisterDrawer must not be called while drawers are called."));

	// Under the lock rather than atomic, so it's also transactionally safe
	static uint64 LastId = 0;

	const FDebugDrawerHandle Handle(++LastId);

	// After the registrations of lower or equal flag index, so the drawers of a flag are called in registration order
	int32 Position = 0;

	while (Position < Registrations.Num() && Registrations[Position].FlagIndex <= (uint32)FlagIndex)
	{
		++Position;
	}

	Registrations.Insert(FRegistration{ Handle, (uint32)FlagIndex, MoveTemp(Factory) }, Position);

	return Handle;
#else
	uint64 PlaceholderId = 0;

	{
		UE::TScopeLock ScopeLock(DelegatesLock);

		// Id of the last placeholder handle. Under the lock rather than atomic, so it's also transactionally safe
		static uint64 LastPlaceholderId = 0;

		PlaceholderId = ++LastPlaceholderId;
	}

	// Outside DelegatesLock, so the lock is never held while writing to output devices
	if (PlaceholderId == 1)
	{
		UE_LOGF(LogEngine, Display, "UDebugDrawService is compiled out (UE_ENABLE_DEBUG_DRAW_SERVICE=0): drawers registered for show flag %ls and any other will not draw.", Name);
	}

	// Valid but never drawn, for callers that track their registration through the handle
	return FDebugDrawerHandle(PlaceholderId);
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

FDebugDrawerHandle UDebugDrawService::Register(const TCHAR* Name, const FDebugDrawDelegate& NewDelegate)
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	return RegisterDrawer(Name, [NewDelegate]() -> TUniquePtr<IDebugDrawer>
	{
		return MakeUnique<UE::DebugDrawService::Private::FDelegateDrawer>(NewDelegate);
	});
#else
	return RegisterDrawer(Name, FDebugDrawerFactory());
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

void UDebugDrawService::Unregister(const FDebugDrawerHandle HandleToRemove)
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	UE::TScopeLock ScopeLock(DelegatesLock);
	checkf(!bCallingDrawers, TEXT("UDebugDrawService::Unregister must not be called while drawers are called."));

	RemoveRegistration(HandleToRemove);
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

#if UE_ENABLE_DEBUG_DRAW_SERVICE
void UDebugDrawService::RemoveRegistration(const FDebugDrawerHandle Handle)
{
	const int32 Index = Registrations.IndexOfByPredicate([Handle](const FRegistration& Registration)
	{
		return Registration.Handle == Handle;
	});

	if (Index == INDEX_NONE)
	{
		return;
	}

	TGuardValue<bool> CallingDrawersGuard(bCallingDrawers, true);

	for (FDebugDrawServiceContext* Context : Contexts)
	{
		Context->Drawers.Remove(Handle);
	}

	Registrations.RemoveAt(Index);
}

void UDebugDrawService::ForEachDrawer(const FEngineShowFlags& Flags, FDebugDrawServiceContext& Context, TFunctionRef<void(IDebugDrawer&)> Visitor)
{
	UE::TScopeLock ScopeLock(DelegatesLock);
	checkf(!bCallingDrawers, TEXT("UDebugDrawService::Setup and Draw must not be called while drawers are called."));

	TArray<FDebugDrawerHandle, TInlineAllocator<4>> ExpiredHandles;

	{
		TGuardValue<bool> CallingDrawersGuard(bCallingDrawers, true);

		for (const FRegistration& Registration : Registrations)
		{
			if (!Flags.GetSingleFlag(Registration.FlagIndex))
			{
				// Releases what the instance holds, e.g. render requests in flight, while its show flag is cleared
				Context.Drawers.Remove(Registration.Handle);
				continue;
			}

			TUniquePtr<IDebugDrawer>& Drawer = Context.Drawers.FindOrAdd(Registration.Handle);

			if (!Drawer)
			{
				Drawer = Registration.Factory();
				check(Drawer);
			}

			Visitor(*Drawer);

			if (Drawer->IsExpired())
			{
				ExpiredHandles.Add(Registration.Handle);
			}
		}
	}

	for (const FDebugDrawerHandle Handle : ExpiredHandles)
	{
		RemoveRegistration(Handle);
	}
}
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE

void UDebugDrawService::Setup(FDebugDrawServiceContext& Context, FSceneViewFamily& ViewFamily)
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	TRACE_CPUPROFILER_EVENT_SCOPE(DbgDraw_Service_Setup);

	ForEachDrawer(ViewFamily.EngineShowFlags, Context, [&ViewFamily](IDebugDrawer& Drawer)
	{
		Drawer.Setup(ViewFamily);
	});
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

void UDebugDrawService::Draw(const FEngineShowFlags& Flags, FDebugDrawServiceContext& Context, FViewport* Viewport, FSceneView* View, FCanvas* Canvas, UCanvas* CanvasObject, APlayerController* PlayerController)
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	TRACE_CPUPROFILER_EVENT_SCOPE(DbgDraw_Service_Draw_View);
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE

	// Created whatever UE_ENABLE_DEBUG_DRAW_SERVICE is: editor viewports find DebugCanvasObject with FindObjectChecked after this call.
	if (CanvasObject == nullptr)
	{
		CanvasObject = FindObject<UCanvas>(GetTransientPackage(), TEXT("DebugCanvasObject"));
		if (CanvasObject == nullptr)
		{
			CanvasObject = NewObject<UCanvas>(GetTransientPackage(), TEXT("DebugCanvasObject"));
			CanvasObject->AddToRoot();
		}
	}

#if UE_ENABLE_DEBUG_DRAW_SERVICE
	// Canvas must be initialized every draw because the FCanvas passed in is on the stack in some scenarios.
	CanvasObject->Init(View->UnscaledViewRect.Width(), View->UnscaledViewRect.Height(), View, Canvas);

	CanvasObject->Update();
	CanvasObject->SetView(View);

	// PreRender the player's view.
	Draw(Flags, Context, CanvasObject, PlayerController);
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}

void UDebugDrawService::Draw(const FEngineShowFlags& Flags, FDebugDrawServiceContext& Context, UCanvas* Canvas, APlayerController* PlayerController)
{
#if UE_ENABLE_DEBUG_DRAW_SERVICE
	if (Canvas == nullptr || Canvas->Canvas == nullptr)
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(DbgDraw_Service_Broadcast);

	ForEachDrawer(Flags, Context, [Canvas, PlayerController](IDebugDrawer& Drawer)
	{
		Drawer.Draw(Canvas, PlayerController);
	});
#endif // UE_ENABLE_DEBUG_DRAW_SERVICE
}
