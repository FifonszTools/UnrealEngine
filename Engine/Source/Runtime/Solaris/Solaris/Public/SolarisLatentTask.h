// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

class FProperty;
class UFunction;
class UObject;

/**
 * Blueprint latent functions (UFUNCTIONs with `Latent`/`LatentInfo` metadata and an FLatentActionInfo parameter) as
 * Verse `<suspends>` functions on the BPVM backend.
 *
 * A call is a task object that is its own latent callback target. The reflection bridge declares the UFunction
 * `<suspends>` with the world context and latent info parameters hidden (VerseScriptReflection.cpp). The code generator
 * (SolarisCodeGenerator.cpp) makes the task with USolarisCoroutineLibrary::TaskMakeLatent, which makes a ULatentCallTask,
 * gives it the UFunction's parameter block and the name of the world context parameter (metadata the generator can read
 * and cooked builds cannot), and writes the receiver and the Verse-visible inputs into the block; then it runs the
 * standard coroutine tail: call `Update`, record the suspend point, read the results by parameter name
 * (TaskGetLatentResult) on resume.
 *
 * The call itself is the backend-neutral latent bridge, Verse::BPVerseInterop::FLatentCall (BPVerseInteropLatentCall.h):
 * the parameter block, the hidden parameters (the task's content scope's world context; an FLatentActionInfo naming the
 * task and its `OnLatentActionCompleted`), registering the action and removing it. The task is the bridge's waiter and
 * callback target: `Update` starts the call under the task's scope and suspends if an action was registered; the latent
 * action manager's callback completes the task, which resumes the Verse caller; freeing the task (cancel, terminate,
 * completion) removes a pending action.
 */
#if WITH_VERSE_BPVM
#include "BPVerseInteropLatentCall.h"
#include "VerseTask.h"

#include "SolarisLatentTask.generated.h"

/**
 * The task of one latent call. TaskMakeLatent makes it (task_group::TaskMake with this class), gives it its function
 * (Initialize) and writes the receiver and the Verse-visible inputs into the parameter block. The block lives as long as
 * the task object and is freed in BeginDestroy; while the task lives its object references are reported to GC.
 */
UCLASS(MinimalAPI, Transient)
class ULatentCallTask : public verse::task, public Verse::BPVerseInterop::ILatentCallWaiter
{
	GENERATED_BODY()

public:
	/**
	 * Gives the task the latent function it calls and the name of its world context parameter (None if it has none), and
	 * initializes the parameter block. Once, before Update.
	 */
	void Initialize(UFunction& InFunction, FName InWorldContextParameterName) { Call.Initialize(InFunction, InWorldContextParameterName); }

	/** The receiver of an instance method call. */
	void SetReceiver(UObject* InReceiver) { Call.SetReceiver(InReceiver); }

	/** The function's parameter named Name in the parameter block, and the parameter. Null if there is none. */
	void* FindParameter(FName Name, const FProperty** OutParameter = nullptr) const { return Call.FindParameter(Name, OutParameter); }

	/** Fills the hidden parameters, calls the function, and returns Suspend (as uint64) if it registered an action. */
	UFUNCTION()
	SOLARIS_API uint64 Update();

	/** What the latent action manager calls when the action completes (Verse::BPVerseInterop::FLatentCall::CompletedFunctionName). */
	UFUNCTION()
	void OnLatentActionCompleted(int32 Linkage);

	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
	virtual void BeginDestroy() override;

private:
	//~ Begin Verse::BPVerseInterop::ILatentCallWaiter
	virtual bool IsWaitingForLatentCall() const override;
	virtual void OnLatentCallPending() override;
	virtual void CompleteLatentCall() override;
	//~ End Verse::BPVerseInterop::ILatentCallWaiter

	friend struct FLatentCallTaskOnFree;

	Verse::BPVerseInterop::FLatentCall Call;
};
#endif // WITH_VERSE_BPVM
