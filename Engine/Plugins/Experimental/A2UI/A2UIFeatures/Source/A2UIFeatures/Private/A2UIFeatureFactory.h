// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "A2UINavigation.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Handles.h"
#include "Delegates/IDelegateInstance.h"
#include "TedsFeatureOrchestrator.h"
#include "Templates/SharedPointer.h"

class FJsonValue;
struct FA2UIFeatureHostScope;

namespace UE::A2UI
{
	class IA2UISurfaceProvider;
	class SA2UISurfacePanel;
}

namespace UE::A2UIFeatures
{

class FFeatureDocument;

/** The host scope a feature context is built under, or null when it isn't built under one. */
const FA2UIFeatureHostScope* FindHostScope(const UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context);

/** The key a feature context shows for its surface; empty when it shows none, or isn't built under a host of the surface. */
FString FindKey(const UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context, FName SurfaceId);

/**
 * Makes a navigator that locates a Navigation Context via the ScopeRow and attempts to navigate through that navigation context.
 */
UE::A2UI::FA2UINavigate MakeFeatureNavigator(UE::Editor::DataStorage::RowHandle ScopeRow);

/** A condition of a feature file: a literal as is, a binding or call against the key's data model. Absent is bDefault. */
bool EvaluateCondition(const TSharedPtr<FJsonValue>& Condition, const UE::A2UI::IA2UISurfaceProvider& Provider, const FString& Key, bool bDefault);

/**
 * The feature factory of one feature file (A2UIFeatures.h). It reads its document as it is whenever it is asked, and
 * gives every pane it is available in the document's tabs, menus and toolbar entries, again whenever the document changes.
 */
class FA2UIFeatureFactory final : public UE::Editor::DataStorage::FeatureOrchestrator::IFeatureFactory
{
public:
	explicit FA2UIFeatureFactory(const TSharedRef<FFeatureDocument>& InDocument);
	virtual ~FA2UIFeatureFactory() override;

	// IFeatureFactory Interface
	virtual FText GetDisplayName() const override;
	virtual bool IsAvailable(const UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	virtual void MakeAvailable(UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	virtual void RemoveAvailability(UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	virtual bool IsContextuallyRelevant(const UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	virtual void ShowContextually(UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	virtual void HideContextually(UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	// ~IFeatureFactory Interface

	/** The never-shown panel the pane's menus and toolbar entries act through, for tests; null when it has none. */
	TSharedPtr<UE::A2UI::SA2UISurfacePanel> FindCommandPanel(UE::Editor::DataStorage::RowHandle ContextRow) const;

private:
	/** What the feature gave one pane, so it can be taken back. */
	struct FInstance
	{
		/** Valid until RemoveAvailability, which the pane calls before it goes. */
		UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext* Context = nullptr;
		TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider;
		FString Key;
		TFunction<void(const FString&)> ShowKey;
		TFunction<void()> RequestClose;
		/** What every panel the feature gives the pane navigates with, its never-shown command panel included. */
		UE::A2UI::FA2UINavigate Navigate;
		TArray<FName> Tabs;
		/** The menu contributions: the menu bar's entries, each menu's sections, the toolbars' sections. */
		TArray<FName> MenuContributions;
		/** The ToolMenus menu bar of the pane, which the feature's menus go on. */
		FName MenuBarName;
		/** Never shown: the feature's components, which its menus and toolbar entries bind and act through. */
		TSharedPtr<UE::A2UI::SA2UISurfacePanel> CommandPanel;
	};

	/** Gives the pane what the document holds now, withdrawing what it no longer does. */
	void Apply(FInstance& Instance) const;
	void Withdraw(FInstance& Instance) const;
	void HandleDocumentChanged() const;

	TSharedRef<FFeatureDocument> Document;
	mutable TMap<UE::Editor::DataStorage::RowHandle, FInstance> Instances;
	FDelegateHandle DocumentChangedHandle;
};

}
