// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EditorSubsystem.h"
#include "Templates/SharedPointer.h"

#include "AgentUndoSubsystem.generated.h"

#define UE_API TOOLSETREGISTRYEDITOR_API

class FSubsystemCollectionBase;

namespace UE::ToolsetRegistry
{
	class FAgentUndoRecorder;
}

/**
 * Owns the editor's one agent undo recorder, shared by every host that runs agent tool calls,
 * and installs it as the toolset registry's tool call recorder.
 */
UCLASS(MinimalAPI)
class UAgentUndoSubsystem final : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/**
	 * The shared recorder. A holder may keep it past Deinitialize, which drops every entry and
	 * open capture it held; it stays usable until the last holder releases it.
	 *
	 * @return The recorder, or null before Initialize or after Deinitialize.
	 */
	UE_API TSharedPtr<UE::ToolsetRegistry::FAgentUndoRecorder> GetRecorder() const;

private:
	TSharedPtr<UE::ToolsetRegistry::FAgentUndoRecorder> Recorder;
};

#undef UE_API
