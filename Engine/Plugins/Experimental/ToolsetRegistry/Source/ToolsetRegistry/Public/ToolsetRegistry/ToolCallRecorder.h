// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UTransactor;

namespace UE::ToolsetRegistry
{
	/**
	 * One tool call's recording, open from IToolCallRecorder::BeginRecording until Keep or
	 * Discard. Destroying a recording that is still open discards it. Game thread only.
	 */
	class IToolCallRecording
	{
	public:
		virtual ~IToolCallRecording() = default;

		/**
		 * The undo buffer the call's edits are recorded into. The host sets it as the call's
		 * FToolCallContext::CaptureBuffer before dispatching the tool.
		 *
		 * @return The buffer, or null once the recording is closed.
		 */
		virtual TWeakObjectPtr<UTransactor> GetCaptureBuffer() const = 0;

		/**
		 * Keeps the call's edits as one undoable entry of the call's conversation and closes the
		 * recording. Does nothing once the recording is closed.
		 */
		virtual void Keep() = 0;

		/**
		 * Closes the recording without an undo entry: the call's edits stay, and nothing can
		 * undo them. Does nothing once the recording is closed.
		 */
		virtual void Discard() = 0;
	};

	/**
	 * Records the editor changes of agent tool calls per conversation, so that each
	 * conversation's changes can be undone apart from the user's own undo history.
	 *
	 * The editor installs one with FToolsetRegistry::SetToolCallRecorder, and a host reaches it
	 * through FToolsetRegistry::GetToolCallRecorder without depending on an editor module. The
	 * host decides which calls to record and whether to keep or discard each one.
	 */
	class IToolCallRecorder
	{
	public:
		virtual ~IToolCallRecorder() = default;

		/**
		 * Opens a recording around one tool call, before the host dispatches it. Game thread only.
		 *
		 * @param ConversationId Conversation the call's changes belong to. Not empty.
		 * @param ToolName Fully-qualified "ToolsetName.ToolName" of the tool being called.
		 * @return The open recording, or null when the call is not recorded: the tool only
		 *   reads, or recording cannot start right now (for example, the user has a transaction
		 *   open). The host runs the call either way.
		 */
		virtual TUniquePtr<IToolCallRecording> BeginRecording(
			const FString& ConversationId, const FString& ToolName) = 0;
	};
}
