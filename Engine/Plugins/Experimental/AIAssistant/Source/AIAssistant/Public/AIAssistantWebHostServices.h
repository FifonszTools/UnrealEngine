// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Async/Future.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/ValueOrError.h"

#include "ToolsetRegistry/DelegateHandle.h"
#include "ToolsetRegistry/ToolCallContext.h"

#include "AIAssistantAgentSelection.h"
#include "AIAssistantAssetTypes.h"
#include "AIAssistantCurrentConfig.h"
#include "AIAssistantCodeEditorTypes.h"
#include "AIAssistantPageNotificationTypes.h"
#include "AIAssistantSettingsTypes.h"
#include "AIAssistantStagingBackend.h"
#include "AIAssistantToolAccessPreference.h"

class FDragDropEvent;

namespace UE::ToolsetRegistry
{
	class FToolsetRegistry;
}

namespace UE::AIAssistant
{
	class FAgentProcessHost;
	class IHostAccessToken;
	class IHostSignIn;

	// The host's own analytics identity, sent on the agent environment so the assistant's usage
	// events can be joined with the host's. Leave a field empty when the host has no value for it.
	struct FWebHostAnalyticsContext
	{
		// The host's analytics app id, such as the editor's DataRouter app id.
		FString AppId;
		// The host's analytics session id.
		FString SessionId;
		// Identifier of the host's own project. The agent environment sends it only outside UEFN
		// mode.
		FString ProjectId;
	};

	struct FWebHostServices
	{
		TFunction<EAIAssistantToolAccessPreference()> GetDefaultToolAccessPreference = []() { return EAIAssistantToolAccessPreference::None; };
		TFunction<TSharedPtr<IAgentStagingBackend>(const FString&)> CreateStagingBackend;
		TFunction<void()> PrepareSuccessfulToolCompletion;
		TFunction<TOptional<TArray<FAssistantAssetRef>>(const FDragDropEvent&)> GetDroppedAssets;
		TFunction<void(const FString&)> RevealAsset;
		// Reveals in the Content Browser the asset an asset link is in, without opening an editor. An unset function
		// hides the page's option to do so.
		TFunction<void(const FString&)> LocateAsset;
		// Optional factory for the page's agent process host. An unset factory disables the binding.
		TFunction<TUniquePtr<FAgentProcessHost>()> CreateAgentProcessHost;
		// Describes the host's MCP server for agents, or returns unset when no server is running.
		TFunction<TOptional<FString>()> FindEditorMcpServers;
		// Shows a Content Browser folder, such as /Game/Foo. An unset function disables folder links.
		TFunction<void(const FString&)> RevealFolder;
		// Opens a file on disk that a chat links, in the code editor for a text file, or shows a file or folder in the
		// platform file browser. An unset function disables file links.
		TFunction<void(const FString&)> OpenFile;
		TFunction<TOptional<FAssistantAssetInfo>(const FString&)> GetAssetInfo;
		// Registers OnChanged to run with the paths whose GetAssetInfo answer may have changed, such as links to actors
		// when a level opens or closes. Each returned handle keeps one registration alive. An unset function leaves an
		// answer unchanged until the page asks again.
		TFunction<TArray<UE::ToolsetRegistry::FDelegateHandleRaii>(TFunction<void(const TArray<FString>&)> OnChanged)>
			SubscribeToAssetInfoChanges;

		// Lists the agents the page can switch between, selecting the one RunningAgent names or the
		// assistant service when it is unset. Unset functions leave a page without agent selection,
		// so an agent change replaces the browser.
		// An empty list sends nothing.
		TFunction<FAvailableAgents(const TOptional<FExternalAgentLaunch>& RunningAgent)> GetAvailableAgents;
		// Applies the agent the user picks in the page, by its ID in GetAvailableAgents. The switch
		// follows from the settings change, so it can wait for approval or a running turn.
		TFunction<void(const FString&)> SelectAgent;
		// Shows the host's settings window at the section the page names. An unset function leaves
		// the page without a way to the settings.
		TFunction<void(const FOpenSettingsRequest&)> OpenSettings;
		// Opens a code snippet from the page in the user's code editor, such as Visual Studio Code. An unset function
		// leaves the page without the action.
		TFunction<void(const FOpenInCodeEditorRequest&)> OpenInCodeEditor;
		// Shows a pop-up the page asks for, and calls OnConfirm when the user clicks its confirm button. An unset
		// function leaves the page without pop-ups.
		TFunction<void(const FShowNotificationRequest&, TFunction<void()> OnConfirm)> ShowNotification;
		TFunction<TFuture<TValueOrError<FString, FString>>(const FString&, const FString&, UE::ToolsetRegistry::FToolCallContext)> ExecuteTool;
		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> ToolsetRegistry;
		FString ToolCallClientName;
		// Agent environment name to report to the backend. When empty, the name follows the
		// UEFN mode: UEFN or UE.
		FString AgentEnvironmentName;
		// The host's own sign-in. When unset, the frontend always runs its own sign-in.
		TSharedPtr<IHostSignIn> HostSignIn;
		// Access tokens for the assistant service made from the host's sign-in. When unset, the
		// host makes none.
		TSharedPtr<IHostAccessToken> HostAccessToken;
		// Reads the host's analytics identity each time the agent environment is built. An unset
		// function sends an empty app id, session id and, outside UEFN mode, project id.
		TFunction<FWebHostAnalyticsContext()> GetAnalyticsContext;
		// Registers OnChanged to run when what GetAnalyticsContext reports may have changed,
		// such as when the user turns usage data off or on. Each returned handle keeps one
		// registration alive. An unset function leaves the context read only when the
		// environment is rebuilt for another reason.
		TFunction<TArray<UE::ToolsetRegistry::FDelegateHandleRaii>(TFunction<void()> OnChanged)>
			SubscribeToAnalyticsContextChanges;
	};
}
