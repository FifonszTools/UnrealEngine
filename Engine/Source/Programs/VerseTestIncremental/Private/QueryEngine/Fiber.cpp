// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/Fiber.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Windows/WindowsHWrapper.h"

static thread_local FFiber* GCurrentFiber = nullptr;

FOsFiber::~FOsFiber()
{
	::DeleteFiber(Handle);
}

FFiber::FFiber(FFiberPool& InPool, TUniqueFunction<void()>&& InBody)
	: Body(MoveTemp(InBody))
	, Pool(InPool)
{
	if (Pool.Idle.IsEmpty())
	{
		OsFiber = MakeUnique<FOsFiber>();
		OsFiber->Handle = ::CreateFiber(0, &FFiber::FiberMain, OsFiber.Get());
		check(OsFiber->Handle);
	}
	else
	{
		OsFiber = Pool.Idle.Pop(EAllowShrinking::No);
	}
	OsFiber->Owner = this;
}

FFiber::~FFiber()
{
	check(GCurrentFiber != this);

	// The stack of one that did not finish is in the middle of its body: that OS fiber is deleted
	if (bFinished)
	{
		OsFiber->Owner = nullptr;
		Pool.Idle.Add(MoveTemp(OsFiber));
	}
}

void FFiber::Resume()
{
	check(!bFinished);

	if (!::IsThreadAFiber())
	{
		::ConvertThreadToFiber(nullptr);
	}

	ResumedFrom = ::GetCurrentFiber();
	PreviousFiber = GCurrentFiber;
	GCurrentFiber = this;

	::SwitchToFiber(OsFiber->Handle);
}

void FFiber::Suspend()
{
	FFiber* Fiber = GCurrentFiber;
	check(Fiber);

	GCurrentFiber = Fiber->PreviousFiber;
	::SwitchToFiber(Fiber->ResumedFrom);
}

void FFiber::FiberMain(void* Parameter)
{
	FOsFiber* OsFiber = static_cast<FOsFiber*>(Parameter);

	// Returning from here would exit the thread. It is resumed after it finished for the next fiber that owns it.
	for (;;)
	{
		FFiber* Fiber = OsFiber->Owner;
		Fiber->Body();
		Fiber->bFinished = true;
		Suspend();
	}
}
