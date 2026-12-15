// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"

class FFiber;

// An OS fiber, which has the stack
struct FOsFiber
{
	FOsFiber() = default;
	~FOsFiber();

	FOsFiber(const FOsFiber&) = delete;
	FOsFiber& operator=(const FOsFiber&) = delete;

	void* Handle = nullptr;

	// The fiber whose body it runs, null of one that is idle
	FFiber* Owner = nullptr;
};

// The OS fibers of the fibers that finished, which the next fibers run on
class FFiberPool
{
	friend class FFiber;

	TArray<TUniquePtr<FOsFiber>> Idle;
};

class FFiber
{
public:
	FFiber(FFiberPool& InPool, TUniqueFunction<void()>&& InBody);
	~FFiber();

	FFiber(const FFiber&) = delete;
	FFiber& operator=(const FFiber&) = delete;

	void Resume();

	static void Suspend();

	bool IsFinished() const { return bFinished; }

private:
	static void FiberMain(void* Parameter);

	TUniqueFunction<void()> Body;

	FFiberPool& Pool;

	// Taken from the pool, and given back to it by a fiber that finished
	TUniquePtr<FOsFiber> OsFiber;

	// OS fiber that called Resume
	void* ResumedFrom = nullptr;

	// Fiber running when Resume was called
	FFiber* PreviousFiber = nullptr;

	bool bFinished = false;
};
