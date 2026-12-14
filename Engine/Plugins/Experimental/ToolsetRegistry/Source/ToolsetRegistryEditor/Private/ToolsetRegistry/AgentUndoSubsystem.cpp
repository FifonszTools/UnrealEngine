// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToolsetRegistry/AgentUndoSubsystem.h"

#include "ToolsetRegistry/AgentUndoRecorder.h"
#include "ToolsetRegistry/ToolCallRecorder.h"
#include "ToolsetRegistry/ToolsetRegistry.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AgentUndoSubsystem)

void UAgentUndoSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Recorder = MakeShared<UE::ToolsetRegistry::FAgentUndoRecorder>();
	if (UE::ToolsetRegistry::FToolsetRegistry* Registry =
		UE::ToolsetRegistry::FToolsetRegistry::Get())
	{
		Registry->SetToolCallRecorder(Recorder);
	}
}

void UAgentUndoSubsystem::Deinitialize()
{
	if (UE::ToolsetRegistry::FToolsetRegistry* Registry =
		UE::ToolsetRegistry::FToolsetRegistry::Get())
	{
		if (Registry->GetToolCallRecorder() == Recorder)
		{
			Registry->SetToolCallRecorder(nullptr);
		}
	}
	if (Recorder)
	{
		// A staging backend can hold the recorder past this point. Its capture buffers are
		// UObjects and its record stores reference UObjects, so they are let go of here, while
		// the object system is still up, rather than whenever the last holder releases it.
		// Subscribers are hosts that may already be tearing down, so the drop notifies none.
		Recorder->OnEntriesChanged().Clear();
		Recorder->DropAll(TEXT("the agent undo subsystem is shutting down"));
		Recorder.Reset();
	}
	Super::Deinitialize();
}

TSharedPtr<UE::ToolsetRegistry::FAgentUndoRecorder> UAgentUndoSubsystem::GetRecorder() const
{
	return Recorder;
}
