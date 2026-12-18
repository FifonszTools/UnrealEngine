// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassRewindDebuggerIntegration.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityTrace.h"
#include "Trace/Trace.h"

void FMassRewindDebuggerRuntimeExtension::RecordingStarted()
{
	UE::Trace::ToggleChannel(TEXT("MassChannel"), true);
}

void FMassRewindDebuggerRuntimeExtension::RecordingStopped()
{
	UE::Trace::ToggleChannel(TEXT("MassChannel"), false);
}

void FMassRewindDebuggerRuntimeExtension::Clear()
{
#if UE_MASS_TRACE_ENABLED
	check(IsInGameThread());

	// Clear() runs right after FObjectTrace::Reset() and before FRewindDebuggerRuntime resets every world's elapsed time to 0.
	// Prewarm allowed managers without stamping so workers see the new ID and the first game-thread emit calls TRACE_OBJECT(Owner).
	FMassTrace::AdvanceOwnerIdGeneration();
	FMassTrace::ResetRecordingTime();
	FMassEntityManager::ForEachInitializedEntityManager([](FMassEntityManager& Manager)
	{
		if (FMassTrace::IsManagerAllowedToTrace(Manager))
		{
			Manager.ResetTraceSessionState(/*bClearOwnerId=*/false);
			Manager.RefreshTraceOwnerId(/*bStampGeneration=*/false);
			if (Manager.GetWorld() != nullptr)
			{
				// Store 0.0 to match FObjectTrace::ResetWorldElapsedTime, which FRewindDebuggerRuntime runs immediately after Clear().
				UE_TRACE_MASS_SET_MANAGER_RECORDING_TIME(Manager, 0.0)
			}
		}
		else
		{
			Manager.ResetTraceSessionState(/*bClearOwnerId=*/true);
		}
	});
#endif // UE_MASS_TRACE_ENABLED
}
