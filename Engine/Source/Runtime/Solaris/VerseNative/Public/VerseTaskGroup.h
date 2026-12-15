// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_BPVM

#include "UObject/GCObject.h"
#include "UObject/Object.h"
#include "VerseTask.h"
#include "VerseTaskGroup.generated.h"

namespace verse
{
class FContentScope;
class FContentScopeImpl;

//-------------------------------------------------------------------------------------------------
/*
 * Container for managing coroutine tasks (invoked coroutine contexts)
 */
UCLASS(Verse = (name = "task_group", module = "Concurrency"))
class task_group : public UObject
{
	GENERATED_BODY()

public:

	VERSENATIVE_API task_group();
	VERSENATIVE_API ~task_group();

	VERSENATIVE_API void Initialize();
	bool IsInitialized() const { return State == EState::Initialized; }

	// Verse API
	VERSENATIVE_API int64   GetNumActive();
	VERSENATIVE_API void    TerminateAll();
	bool HasActiveTasks() { return GetNumActive() > 0; }

	// Utility functions for verse::task and USolarisCoroutineLibrary.
	VERSENATIVE_API task* TaskMake(const TSharedPtr<FContentScope>& ContentScope, UClass* Type, task* Caller, int32 CallerResumeState, int32 CallerCancelState);
	VERSENATIVE_API void TaskFree(task* Task);

	static VERSENATIVE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

private:
	class FAutoRTFMValidation
	{
	public:
		~FAutoRTFMValidation();
		void OnModifyActiveTasks();
	private:
		bool bModifiedInClosed = false;
	};

	enum class EState
	{
		Invalid,
		Initialized,
		Shutdown,
	};

	friend class ::verse::FContentScopeImpl;

	VERSENATIVE_API void Shutdown();

	VERSENATIVE_API virtual void BeginDestroy() override;

	TArray<TObjectPtr<task>, FNonshrinkingAllocator> ActiveTasks;
	EState State = EState::Invalid;
	FAutoRTFMValidation AutoRTFMValidation;
};

} // namespace verse

#endif // WITH_VERSE_BPVM
