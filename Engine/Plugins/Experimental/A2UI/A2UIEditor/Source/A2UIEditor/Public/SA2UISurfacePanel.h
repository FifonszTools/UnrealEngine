// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "A2UINavigation.h"
#include "A2UISurfaceWidget.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class FJsonValue;
class SBox;

namespace UE::A2UI
{

class FA2UICatalog;
class IA2UISurfaceProvider;
class SA2UISurface;

DECLARE_DELEGATE_TwoParams(FOnA2UIActionRan, const FString& /*Message*/, const FString& /*NewFieldName*/);

/**
 * Components a panel draws in place of the key's layout: a document of their own, such as a feature's, over the same
 * data model and actions. The key's layout is never read for a panel that has one.
 */
class IA2UIComponentSource
{
public:
	virtual ~IA2UIComponentSource() = default;

	/** Names the components as they are now: changes whenever they do, so a panel knows to take them up again. */
	virtual FString GetVersion() const = 0;

	virtual void GetComponents(TArray<TSharedPtr<FJsonValue>>& OutComponents) const = 0;

	/** Broadcast when the components change. */
	virtual FSimpleMulticastDelegate& OnChanged() = 0;
};

/**
 * One surface of a provider, drawn from one component of the key's layout, or of a component source: refreshes itself
 * when the data or the components change, runs their actions through the provider's scripts, and handles the show
 * action by switching key, or by asking its host when the host took the action over, the close action by asking
 * its host to close, and the navigate action through the navigator its host gives it (A2UINavigation.h), which is also
 * the current navigator while its other actions run.
 */
class A2UIEDITOR_API SA2UISurfacePanel : public SCompoundWidget, public IA2UISurfaceWidget
{
public:
	SLATE_BEGIN_ARGS(SA2UISurfacePanel)
		: _bRootRequired(false)
		, _bShowWithoutKey(false)
		, _bShowActionHandledByHost(false)
	{}
		SLATE_ARGUMENT(TSharedPtr<IA2UISurfaceProvider>, Provider)
		/** Where the components come from, when not the key's layout. */
		SLATE_ARGUMENT(TSharedPtr<IA2UIComponentSource>, ComponentSource)
		SLATE_ARGUMENT(FString, Key)
		SLATE_ARGUMENT(FString, RootComponentId)
		SLATE_ARGUMENT(bool, bRootRequired)
		SLATE_ARGUMENT(bool, bShowWithoutKey)
		/** A show action only raises OnKeyPicked: the panel does not switch key itself. */
		SLATE_ARGUMENT(bool, bShowActionHandledByHost)
		SLATE_EVENT(FOnA2UIKeyPicked, OnKeyPicked)
		SLATE_EVENT(FSimpleDelegate, OnCloseRequested)
		/** What a navigate action, and NavigateTo from the actions the panel runs, navigate with; unset uses the fallback navigators. */
		SLATE_ARGUMENT(UE::A2UI::FA2UINavigate, Navigate)
		/** After a script action ran: what to refresh with its message, in place of this panel alone. */
		SLATE_EVENT(FOnA2UIActionRan, OnActionRan)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual ~SA2UISurfacePanel() override;

	void ShowKey(const FString& Key);

	virtual TSharedRef<SWidget> AsWidget() override;

	virtual const FString& GetShownKey() const override;

	virtual TSharedPtr<const FJsonValue> FindModelValue(const FString& AbsolutePath) const override;

	virtual bool SetModelValue(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value) override;

	TSharedRef<SA2UISurface> GetSurface() const;

	void Refresh(const FString& Message = FString(), const FString& NewFieldName = FString());

	/** Runs one surface action as a rendered component would: show and close at once, any other a tick later in dispatch order, showing its message. */
	void RunAction(const FString& Name, const TSharedRef<FJsonObject>& Context);

private:
	void RunPendingActions();
	void RequestRefresh();
	void HandleChanged();
	void HandleKeyPicked(const FString& Key);
	void UpdateScrolling();

	TSharedPtr<IA2UISurfaceProvider> Provider;
	TSharedPtr<IA2UIComponentSource> ComponentSource;
	TSharedPtr<FA2UICatalog> Catalog;
	TSharedPtr<SA2UISurface> Surface;
	TSharedPtr<SBox> SurfaceHost;
	FString RootComponentId;
	bool bRootRequired = false;
	TOptional<bool> bScrolls;
	FString ShownKey;
	FString ShownTemplateUri;
	bool bShowWithoutKey = false;
	bool bShowActionHandledByHost = false;
	FOnA2UIKeyPicked OnKeyPicked;
	FSimpleDelegate OnCloseRequested;
	FA2UINavigate Navigate;
	FOnA2UIActionRan OnActionRan;
	TArray<TPair<FString, TSharedRef<FJsonObject>>> PendingActions;
	FTSTicker::FDelegateHandle PendingActionHandle;
	FTSTicker::FDelegateHandle PendingRefreshHandle;
	FDelegateHandle LayoutChangedHandle;
	FDelegateHandle DataChangedHandle;
	FDelegateHandle SourceChangedHandle;
};

} // namespace UE::A2UI
