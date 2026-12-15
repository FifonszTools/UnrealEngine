// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Dialog/SCustomDialog.h"
#include "Framework/Commands/UICommandList.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "Internationalization/Text.h"
#include "Modules/ModuleInterface.h"
#include "StatusBarSubsystem.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"


#include "AIAssistantCurrentConfig.h"
#include "AIAssistantExternalAgent.h"
#include "AIAssistantToolMenuPrompts.h"
#include "ToolsetRegistry/DelegateHandle.h"

class FAIAssistantInputProcessor;
class FSpawnTabArgs;

namespace UE::AIAssistant
{
	class FConversationNotifications;
	class FEditorHostAccessToken;
	class FEditorHostSignIn;
	class FNotificationPresenter;
	class FPageNotifications;

	/** Shows a Yes/No question with the given message and title and returns the answer. */
	using FCloseEditorQuestion =
		TFunctionRef<EAppReturnType::Type(const FText& Message, const FText& Title)>;

	/**
	 * Asks the user whether to quit the editor while the assistant is working, one question at
	 * a time. The native message box leaves the editor's windows taking input, so a second
	 * close request can arrive while the first question is still up.
	 */
	class FCloseEditorPrompt
	{
	public:
		/**
		 * Asks whether to quit, unless this prompt's question is already up.
		 *
		 * @param bModalUiSuppressed Whether modal UI is suppressed, as
		 *        UE::IsRunningUnattendedScript() reports while a tool call runs. Slate then
		 *        cancels every modal window, so the question goes to AskWithPlatformMessageBox
		 *        instead of AskWithEditorDialog.
		 * @param AskWithPlatformMessageBox Asks through the platform's native message box.
		 * @param AskWithEditorDialog Asks through the editor's modal dialog.
		 * @return True when the user answers Yes. Any other answer, and any call made while the
		 *         question is already up, keeps the editor open.
		 */
		bool Confirm(bool bModalUiSuppressed, FCloseEditorQuestion AskWithPlatformMessageBox,
			FCloseEditorQuestion AskWithEditorDialog);

	private:
		bool bIsAsking = false;
	};

	/**
	 * Makes the Yes and No buttons of the editor dialog that asks whether to quit while the
	 * assistant is working. No has focus and answers the Escape key, so Enter and Escape both
	 * keep the editor open.
	 *
	 * @param OutAnswer Set to the answer of the button the user clicks. It is left unchanged when
	 *        the dialog closes without a click, and must outlive the buttons.
	 * @return The buttons in display order.
	 */
	TArray<SCustomDialog::FButton> MakeCloseEditorDialogButtons(EAppReturnType::Type& OutAnswer);
}

class SAIAssistantWebBrowser;
class SBox;
class SDockTab;
struct FPropertyChangedEvent;
class UAIAssistantSubsystem;


//
// FAIAssistantModule
//


class FAIAssistantModule : public IModuleInterface
{
	friend class UAIAssistantSubsystem;

	
public:

	
	// IModuleInterface interface 
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
	

	/**
	 * Get the AI Assistant's web browser widget.
	 * @return The AI Assistant's web browser widget.
	 */
	TSharedPtr<SAIAssistantWebBrowser> GetAIAssistantWebBrowserWidget();

	/**
	 * Spawn / focus the AI Assistant tab if it is not already open.
	 * Idempotent; safe to call when the panel is already visible.
	 */
	void EnsureAssistantPanelOpen();

	/**
	 * Make sure the AI Assistant panel exists so code can send it a message, without moving it. A panel that is
	 * already open stays where it is, including in a panel drawer; otherwise it opens in the main window's panel
	 * drawer, or as a standalone tab when that window has none.
	 */
	void EnsureAssistantPanelAvailable();


private:

	
	/**
	 * This bring up the plugin tab.
	 */
	void OnOpenPluginTab();

	/**
	 * This bring up the plugin tab but select a drawer if needed based on the cursor location. Close the drawer if already open at the location.
	 */
	void OnTogglePluginTabBasedOnCursorLocation();

	/**
	 * This function will find the best tab manager to open the plugin tab into and open it in a panel drawer if available
	 */
	void OnOpenPluginTab(const class FWidgetPath& InWidgetPath);

	/**
	 * Opens (or toggles, when bToggle is true) the AI Assistant tab in the panel drawer of the window under
	 * InWidgetPath. Resolves that window's sub-tab-manager, falling back to the global tab manager (e.g. for
	 * the main editor window or a floating window). If InWidgetPath is invalid, opens a standalone tab instead.
	 */
	void InvokeAssistantInPanelDrawer(const class FWidgetPath& InWidgetPath, bool bToggle);

	/**
	 * This function will be bound to a Command. It will use AI Assistant to query the Slate UI at the current mouse position.
	 */
	void OnSlateQuery();

	
	/**
	 * DEPRECATED?
	 * Everything left in this method can be done in JavaScript.
	 * 
	 * Pops up a context menu related to the contents in the AI Assistant web browser.
	 * We usually get here via JavaScript, which provides these parameters.
	 * @param SelectedString String for that is selected in web browser.
	 * @param ClientLocation The location where the menu should appear.
	 */
	void ShowContextMenu(const FString& SelectedString, const FVector2f& ClientLocation) const;

	void RegisterMenus();
	
	void RegisterStatusBarPanelDrawerSummon();
	void UnregisterStatusBarPanelDrawerSummon();
	void GenerateStatusBarPanelDrawerSummon(
		TArray<UStatusBarSubsystem::FPanelDrawerSummonButton>& OutSummonButtons,
		const TSharedRef<SDockTab>& InParentTab) const;

	TSharedRef<SDockTab> OnSpawnPluginTab(const FSpawnTabArgs& SpawnTabArgs);
	TSharedRef<SAIAssistantWebBrowser> CreateWebBrowserWidget();

	// Settings changes and approvals schedule a configuration reload. The switch waits for the
	// running turn or the inactivity timeout and requires a different resolved agent. A page with an
	// agent selector switches in place; any other page gets a new browser.
	void HandleExternalAgentSettingChanged(UObject* Settings, FPropertyChangedEvent& PropertyChangedEvent);
	void HandleExternalAgentApproved();
	// The user declined the page's agent selection, or the editor ignored it.
	void HandleExternalAgentSelectionDeclined();
	void HandleAgentSelectionConfirmed();
	void ScheduleExternalAgentRefresh(bool bOpenPanel);
	// Runs RefreshExternalAgent once ExternalAgentSwitchWait stops waiting.
	void StartExternalAgentRefreshTicker();
	void RefreshExternalAgent();
	// Removes this module's listeners from the current browser, which can outlive the module.
	void RemoveWebBrowserListeners();

	/**
	 * Start presenting notifications outside the editor's own UI: the taskbar flash and badge
	 * and the optional sound.
	 */
	void StartNotificationPresenter();
	void StopNotificationPresenter();

	// Asks the user to confirm quitting the editor while the assistant's page has a turn running
	// or the editor still owes it a tool result.
	// The agent often saves as it goes, which can leave the editor's prompt for unsaved changes
	// with nothing to ask about.
	bool HandleCanCloseEditor();

	TSharedPtr<UE::AIAssistant::FCurrentConfig> CurrentConfig;
	UE::AIAssistant::FToolMenuPrompts ToolMenuPrompts;
	TSharedPtr<FUICommandList> PluginCommands;
	TSharedPtr<FAIAssistantInputProcessor> InputProcessor;
	TSharedPtr<SAIAssistantWebBrowser> AIAssistantWebBrowserWidget;
	// A panel drawer copies the tab's content when it opens, so a reload replaces the browser
	// inside this box, which every host keeps showing.
	TSharedPtr<SBox> AIAssistantWebBrowserBox;
	// The agent the settings selected at the last check, so other setting changes leave the panel alone.
	TOptional<UE::AIAssistant::FExternalAgentLaunch> SelectedExternalAgent;
	// The agent the current browser runs, so a change that resolves the same agent leaves the page alone. An in-place
	// switch updates it.
	TOptional<UE::AIAssistant::FExternalAgentLaunch> WebBrowserExternalAgent;
	// Valid while the module exists, for the configuration's settings callback, which the open browser can keep longer.
	TSharedRef<bool> ModuleAlive = MakeShared<bool>(true);
	FTSTicker::FDelegateHandle ExternalAgentRefreshTickerHandle;
	bool bOpenPanelOnExternalAgentRefresh = false;
	// Only events from the current browser update this state.
	UE::AIAssistant::FExternalAgentSwitchWait ExternalAgentSwitchWait;
	UE::AIAssistant::FCloseEditorPrompt CloseEditorPrompt;
	// The current browser's listeners, which capture this module.
	FDelegateHandle ConversationUpdatedHandle;
	FDelegateHandle WebApplicationReplacedHandle;
	FDelegateHandle PageReplacedHandle;
	// Valid from startup to shutdown while the plugin is enabled. Shared with each web browser
	// widget, and weakly with the status bar button's badge attributes.
	TSharedPtr<UE::AIAssistant::FConversationNotifications> ConversationNotifications;
	TSharedPtr<UE::AIAssistant::FNotificationPresenter> NotificationPresenter;
	FTSTicker::FDelegateHandle NotificationRefreshTickerHandle;
	// The pop-ups the current page asked for. Valid from startup to shutdown while Slate runs.
	TSharedPtr<UE::AIAssistant::FPageNotifications> PageNotifications;
	// The host's sign-in and the access token made from it. Valid from startup to shutdown while
	// Slate runs, and shared with each web browser widget, so a token made when the host signs in
	// is ready before the panel opens.
	TSharedPtr<UE::AIAssistant::FEditorHostSignIn> HostSignIn;
	TSharedPtr<UE::AIAssistant::FEditorHostAccessToken> HostAccessToken;

	FDelegateHandle StatusBarPanelDrawerSummonHandle;
	FDelegateHandle CanCloseEditorHandle;
	UE::ToolsetRegistry::FDelegateHandleRaii OnPostEngineInitHandle;
};
