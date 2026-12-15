// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "Containers/Ticker.h"
#include "HomeScreenAnalyticsUtils.h"
#include "HomeScreenWeb.h"
#include "Input/Reply.h"
#include "Settings/HomeScreenCommon.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateTypes.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWidget.h"

class SBox;
class SButton;
class SCheckBox;
class SComboButton;
class SVerticalBox;
class SWebBrowser;
class UHomeScreenWeb;
template <typename ItemType> class STileView;


class SHomeScreen : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SHomeScreen)
		: _ResourceCommunityEntries()
		, _SectionLinks()
		, _AlwaysShowRecentList(false)
		, _RecentProjectList(SNullWidget::NullWidget)
		, _HomeSectionExtension(SNullWidget::NullWidget)
		, _HomeContentOverlay(SNullWidget::NullWidget)
		, _UnrealLogoBrush(nullptr)
		, _OnGetStartupSetting()
	{}
		SLATE_ARGUMENT(TArray<FHomeScreenResourceCommunityEntry>, ResourceCommunityEntries)
		SLATE_ARGUMENT(FHomeScreenSectionToLinkMap, SectionLinks)
		SLATE_ARGUMENT(bool, AlwaysShowRecentList)
		SLATE_ARGUMENT(TSharedRef<SWidget>, RecentProjectList)
		/** Optional widget shown between the recent project list and the news */
		SLATE_ARGUMENT(TSharedRef<SWidget>, HomeSectionExtension)
		/** Optional widget laid over the content area, beside the navigation column. It hides the content while it is visible */
		SLATE_ARGUMENT(TSharedRef<SWidget>, HomeContentOverlay)
		SLATE_ARGUMENT(const FSlateBrush*, UnrealLogoBrush)
		SLATE_ARGUMENT(FOnGetStartupSetting, OnGetStartupSetting)
	SLATE_END_ARGS()

	virtual ~SHomeScreen() override;

	/** Constructs the HomeScreen widget */
	void Construct(const FArguments& InArgs);

	//~ Begin SWidget
	virtual void Tick(const FGeometry& InAllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
	//~ End SWidget

private:
	/** Connection state derived from the web page loads and the page ready check */
	enum class EConnectionState : uint8
	{
		/** Successfully connected */
		Connected,
		/** Automatic reload */
		Retrying,
		/** Manual reload */
		Reconnecting,
		/** Failed to connect */
		Disconnected
	};

	/** Opens the Create Project dialog */
	FReply OnCreateProjectDialog(bool bInAllowProjectOpening, bool bInAllowProjectCreation);

	/** Handle the clicked links event */
	FReply OnLinkClicked(TAttribute<FString> InURL, const EHomeScreenElement InElement) const;
	
	/** Handle the clicked links event */
	FReply OnLinkClicked(FString InURL, const EHomeScreenElement InElement) const;

	/** Handle a web link being clicked */
	void OnWebLinkClicked(FString InURL) const;

	/** Checks if a main home section is selected */
	ECheckBoxState IsMainHomeSectionChecked(EMainSectionMenu InMainHomeSelection) const;

	/** Handles changes to the main home section */
	void OnMainHomeSectionChanged(ECheckBoxState InCheckBoxState, EMainSectionMenu InMainHomeSelection, bool bSkipAnalytics = false);

	/** Callback from the HomeScreenSettings when the LoadAtStartup property change */
	void OnLoadAtStartupSettingChanged(EAutoLoadProject InAutoLoadOption);

	/** Handles changes to autoload last project selection */
	FReply OnAutoLoadOptionChanged(EAutoLoadProject InAutoLoadOption);

	/** True if the current AutoLoad option match the given InAutoLoadOption */
	EVisibility IsAutoLoadOptionCheckVisible(EAutoLoadProject InAutoLoadOption) const;

	/** Checks if a checkbox is checked or hovered */
	bool IsCheckBoxCheckedOrHovered(const TSharedPtr<SCheckBox> InCheckBox) const;

	/** Gets the color of the main section checkbox icon and text */
	FSlateColor GetMainSectionCheckBoxColor(const TSharedPtr<SCheckBox> InCheckBox) const;

	/** Gets the color of resource and social media section icon and text */
	FSlateColor GetResourceAndSocialMediaButtonColor(const TSharedPtr<SButton> InButton) const;

	/** Creates a main section checkboxes */
	void CreateMainSectionCheckBox(TSharedPtr<SCheckBox>& OutCheckBox, EMainSectionMenu InMainHomeSelection, const FText& InText, const FSlateBrush* InImage);

	/** Creates resource buttons */
	void CreateResourceButtons(TSharedPtr<SButton>& OutButton, TAttribute<FString> InLink, const FText& InText, const FSlateBrush* InImage);

	/** Creates social media buttons */
	void CreateSocialMediaButtons(TSharedPtr<SButton>& OutButton, FString InLink, const FSlateBrush* InImage);

	/** Creates the webbrowser widget if not initialized yet */
	void CreateWebBrowserWidgetIfNeeded();

	/** Creates the card shown instead of the web browser while not connected */
	TSharedRef<SWidget> CreateConnectionCardWidget();

	/** Creates the content widget for the combo button menu */
	TSharedRef<SWidget> CreateComboButtonMenuContentWidget();

	/** Reloads the current section in InReloadState and waits for its load result to decide the connection state */
	void ReloadCurrentSection(EConnectionState InReloadState);

	/** Loads the selected section URL, starting the page load timeout */
	void LoadCurrentSection();

	/** Runs the page ready check, since the Chromium error page also completes */
	void OnPageLoadCompleted();

	/** Marks the HomeScreen as connected once a page from the section links host answers the page ready check */
	void OnPageReady();

	/** Shows the No Internet banner, retrying once automatically when it was connected */
	void OnPageLoadFailed();

	/** Restarts the page load timeout, using the longer reload timeout while retrying or reconnecting */
	void StartPageLoadTimeout();

	/** Stops the page load timeout if running */
	void StopPageLoadTimeout();

	/** Whether the HomeScreen is on screen, Slate only ticks it while it is drawn */
	bool IsOnScreen() const;

	/** Whether InURL is on the host of one of the section links */
	bool IsSectionLinkURL(const FString& InURL) const;

	/** Returns whether the system is connected to the internet */
	bool IsConnectedToInternet() const;

	/** Returns whether the main section is enabled */
	bool IsMainSectionEnabled(EMainSectionMenu InHomeSection) const;

	/** Whether the last retry started less than ReconnectCooldownSeconds ago */
	bool IsReconnectCoolingDown() const;

	/** Whether a retry is running or ended less than ReconnectCooldownSeconds ago, the card then shows the throbber */
	bool IsRetrying() const;

	/** Whether the Reconnect button can start a retry */
	bool CanReconnect() const;

	/** Handles navigation to a section from a web request */
	void OnNavigateToSection(EMainSectionMenu InSectionToNavigate);

	/** Handles the getting started template project creation */
	void OnOpenGettingStartedProject();

	/** Gets the label text for the autoload project combo box */
	FText GetAutoLoadProjectComboBoxLabelText() const;

	/** Executed when clicking on the Reconnect button when no internet connection is detected */
	FReply OnInternetConnectionRetried();

	/** Whether the current user already created project with this Engine version */
	bool HasAlreadyLatestEngineProject() const;

	/** Register an analytic event when the HomeScreen is destroyed */
	void RegisterOnDestructedAnalyticEvent();

private:
	/** Registers the LoadStartup ComboButton Menu */
	static FDelayedAutoRegisterHelper LoadStartupComboButtonRegistration;

private:
	/** Currently selected main home section */
	EMainSectionMenu MainHomeSelection = EMainSectionMenu::Home;

	/** Main section checkboxes */
	TSharedPtr<SCheckBox> HomeCheckBox;
	TSharedPtr<SCheckBox> NewsCheckBox;
	TSharedPtr<SCheckBox> GettingStartedCheckBox;
	TSharedPtr<SCheckBox> SampleProjectsCheckBox;

	/** Fired when the current page load takes longer than its timeout */
	FTSTicker::FDelegateHandle PageLoadTimeoutHandle;

	/** Combo box for autoload project selection */
	TSharedPtr<SComboButton> AutoLoadProjectComboBox;

	/** Current combo button menu */
	TWeakPtr<SWidget> ComboButtonMenuWeak;

	/** VerticalBox holding the ResourceAndCommunity buttons */
	TSharedPtr<SVerticalBox> ResourceAndCommunityVerticalBox;

	/** Path of the currently selected project */
	FString CurrentSelectedProjectPath;

	/** Current connection state */
	EConnectionState ConnectionState = EConnectionState::Connected;

	/** Time the last retry started */
	double LastReconnectSeconds = 0.0;

	/** The card keeps the throbber instead of the Reconnect button this long after a retry starts */
	const float ReconnectCooldownSeconds = 5.f;

	/** Engine frame of the last Tick, 0 until the HomeScreen is first drawn */
	uint64 LastTickFrame = 0;

	/** Frames without a Tick before the HomeScreen counts as off screen */
	const uint64 OnScreenFrameTolerance = 2;

	/** Timeout of a page load not started by a reload */
	const float FirstPageLoadTimeoutSeconds = 10.f;

	/** Timeout of a reload, longer to absorb a slow load or a stalled editor */
	const float RetryPageLoadTimeoutSeconds = 20.f;

	/** Whether the current user has projects on their machine */
	bool bHasProjectsOnMachine = false;

	/** Selection for autoload project combo box */
	EAutoLoadProject AutoLoadProjectComboBoxSelection;

	/** Web browser lazy-loading container */
	TSharedPtr<SBox> WebBrowserContainer;

	/** Web browser widget instance */
	TSharedPtr<SWebBrowser> WebBrowser;

	/** Bridge object for browser navigation */
	TStrongObjectPtr<UHomeScreenWeb> WebObject;

	/** HomeScreen start up setting getter */
	FOnGetStartupSetting OnGetStartupSettingDelegate;

	/** Section x link combination */
	FHomeScreenSectionToLinkMap SectionLinks;
};
