// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/List.h"
#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "Hash/Fnv.h"
#include "Templates/FunctionFwd.h"

#include <initializer_list>
#include <type_traits>

#define UE_API MAINLOOP_API

// What a module needs to define steps: ids, the step row and self registration. Step functions also take the context
// (MainLoopContext.h). The loop that plans and runs the steps is for hosts (MainLoop.h).
namespace UE::MainLoop
{

struct FContext;

// Names a feature across all phases: FStepId("Config") is the same id in every module.
// Constant evaluated, so that step tables are constant data.
struct FStepId
{
	uint64 Hash = 0;
	const ANSICHAR* Name = nullptr;

	constexpr FStepId() = default;

	template <int32 Len>
	constexpr FStepId(const ANSICHAR (&InName)[Len])
		: Hash(UE::HashStringFNV1a<uint64>(MakeStringView(InName, Len - 1)))
		, Name(InName)
	{
	}

	// The names are compared only when the hashes match, so two names with the same hash are two ids.
	constexpr bool operator==(const FStepId& Other) const
	{
		if (Hash != Other.Hash)
		{
			return false;
		}
		// Whether two literals share an address is not a constant expression.
		if !consteval
		{
			if (Name == Other.Name)
			{
				return true;
			}
		}
		const ANSICHAR* A = Name;
		const ANSICHAR* B = Other.Name;
		if (!A || !B)
		{
			return !A && !B;
		}
		for (; *A && *A == *B; ++A, ++B)
		{
		}
		return *A == *B;
	}
};

// A short list of ids stored in the step, so a step can be written as one braced row.
template <int32 MaxNum>
struct TStepIds
{
	constexpr TStepIds() = default;

	consteval TStepIds(std::initializer_list<FStepId> InIds)
	{
		for (const FStepId& Id : InIds)
		{
			Ids[Num++] = Id;
		}
	}

	constexpr const FStepId* begin() const
	{
		return Ids;
	}

	constexpr const FStepId* end() const
	{
		return Ids + Num;
	}

	FStepId Ids[MaxNum];
	int32 Num = 0;
};

enum class EPhase : uint8
{
	Init,
	Update,
	Exit,
};

struct FStep
{
	FStepId Id;
	EPhase Phase = EPhase::Init;
	// A step without a function is a group: a name for what it requires. Groups can require groups.
	// A step with neither a function nor requirements means the host provides what the id stands for.
	void (*Function)(FContext&) = nullptr;
	// When it returns false the step is skipped, and what is ordered after it carries on as if it had run. An init
	// step is asked right before it would run, on the thread it would run on. Update and exit steps are asked at the
	// first update or exit after init ran or the plan changed, not per call and never while init runs.
	bool (*Condition)(const FContext&) = nullptr;

	// What the step needs up: it runs after the steps with these ids (an exit step before them), and only when they
	// run. Requiring this id in FLoop::Require also requires these ids.
	TStepIds<8> Requires;
	// Order only, and ignored when no step with that id takes part.
	TStepIds<4> After;
	TStepIds<4> Before;

	// Init steps only: the step runs as a task as soon as the steps it is ordered after are done, concurrently with
	// every step it has no declared order against. Update and exit steps always run on the thread that drives the loop.
	bool bThreadSafe = false;

	// Where the step was written, for the plan dump.
	const ANSICHAR* File = __builtin_FILE();
	int32 Line = __builtin_LINE();
};

// A static FAutoStep lets a module hook a step into every loop that takes registered steps (see FLoop::AddRegistered).
// A loop takes the step once the module is loaded, so it joins at the same point whether the module is a library
// that loads then or is linked into the executable and registered at startup. A null module is always taken.
// The step takes part only in a loop that adds every step it requires, so a library linked into many executables can
// hook into the ones that run what it needs and stay out of the rest.
struct FAutoStep : TIntrusiveLinkedList<FAutoStep>
{
	UE_API explicit FAutoStep(const FStep& InStep, const ANSICHAR* InModule = UE_MODULE_NAME);
	UE_API ~FAutoStep();

	FAutoStep(const FAutoStep&) = delete;
	FAutoStep& operator=(const FAutoStep&) = delete;

	FStep Step;
	const ANSICHAR* Module = nullptr;
	// Registration order, so a loop takes each step once.
	uint32 Serial = 0;

private:
	friend class FPlanner;

	// The modules whose steps a loop may take changed.
	static void MarkChanged();
	// Visits every registered step if any registered or MarkChanged was called since SeenVersion. Returns the version to pass next.
	static uint32 Visit(uint32 SeenVersion, TFunctionRef<void(const FAutoStep&)> Visitor);
};

} // namespace UE::MainLoop

#undef UE_API
