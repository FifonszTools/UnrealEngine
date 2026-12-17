// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/Object.h"

#include "SolarisCoroutineLibrary.generated.h"

/*
 * Internal BPVM library for handling tasks from script code
 */
UCLASS()
class USolarisCoroutineLibrary : public UObject
{
	GENERATED_BODY()

public:

	UFUNCTION() static UObject* TaskMake(UClass* Type, UObject* Caller, int64 CallerResumeState, int64 CallerCancelState);
	UFUNCTION() static void TaskComplete(UObject* Task);

	/**
	 * Makes the task for a call of the Blueprint latent function Function (SolarisLatentTask.h): a ULatentCallTask, made
	 * as TaskMake makes one, holding Function's parameter block. WorldContextParameter names Function's hidden world
	 * context parameter (None if it has none), found by the code generator where the `WorldContext` metadata exists; the
	 * task fills it when it calls Function. Raises a runtime error and returns null if the task cannot be made.
	 *
	 * The script call passes the call's inputs after the five parameters: the receiver for an instance method, then each
	 * Verse-visible input of Function in declaration order, each with its parameter's UE type. The thunk writes them into
	 * the parameter block.
	 */
	UFUNCTION(CustomThunk) static UObject* TaskMakeLatent(UFunction* Function, FName WorldContextParameter, UObject* Caller, int64 CallerResumeState, int64 CallerCancelState);
	DECLARE_FUNCTION(execTaskMakeLatent);

	/** A result of a latent call task made by TaskMakeLatent: its function's parameter named Result (`ReturnValue` or an output parameter's name) in the task's parameter block, addressable like a variable. */
	UFUNCTION(CustomThunk) static void TaskGetLatentResult(UObject* Task, FName Result);
	DECLARE_FUNCTION(execTaskGetLatentResult);

	// Abort a suspended coroutine task and any subtasks. No-op when Task is null.
	UFUNCTION() static void TaskCancel(UObject* Task);

	// Get state from a coroutine task
	UFUNCTION() static int64 TaskGetState(UObject* Task);

	// Get the return value for a task
	UFUNCTION(CustomThunk) static void TaskGetReturnProperty(UObject* Task);
	DECLARE_FUNCTION(execTaskGetReturnProperty);
};
