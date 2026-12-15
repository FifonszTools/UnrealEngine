// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "TedsFeatureOrchestrator.h"
#include "TedsFeatureOrchestratorSpaceModel.h"
#include "ComputedSignal.h"
#include "DataStorage/CommonTypes.h"
#include "DataStorage/Handles.h"

#include "TedsFeatureOrchestratorColumns.generated.h"

class SDockTab;

namespace UE::Editor::DataStorage::FeatureOrchestrator
{
	static inline const FName FeatureFactoryTableName = "FeatureFactory";
	
	static inline const FName UsingFeatureRelationName = "FeatureOrchestrator.UsingFeature";
}

/** The definition of a factory */
USTRUCT()
struct FFeatureFactoryColumn : public FEditorDataStorageColumn
{
	GENERATED_BODY()
	
	/** The factory implementation */
	TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::IFeatureFactory> Factory;
};

/** Holds the feature context */
USTRUCT()
struct FFeatureContextColumn : public FEditorDataStorageColumn
{
	GENERATED_BODY()
	
	/** A feature context pointer */
	TWeakPtr<UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext> FeatureContext;
};

/** Tracks the current activation state of a feature factory for an OrchestratorInstance */
USTRUCT()
struct FFeatureInstanceColumn : public FEditorDataStorageColumn
{
	GENERATED_BODY()
	
	/** The factory this feature comes from */
	TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::IFeatureFactory> Factory;
	
	/** The signal built from IFeatureFactory::IsAvailable() */
	UE::Signals::FComputedBool::FPtr CalculatedAvailability;
	
	/** The signal built from CalculatedAvailability, IFeatureFactory::IsContextuallyRelevant, and the current FeatureSpace allow list. */
	UE::Signals::FComputedBool::FPtr CalculatedContextualRelevancy;
	
	bool bCurrentlyAvailable = false;
	bool bCurrentlyContextuallyRelevant = false;
};

/**
 * Scope data for the orchestrator panes built under a scope: what hosts them. A pane reads it, walking up from the scope
 * it is built in, when it is constructed.
 */
USTRUCT(meta = (DisplayName = "Feature Orchestrator Host Scope"))
struct FFeatureOrchestratorHostScope : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	/**
	 * The document tab the panes are shown in. 
	 */
	TWeakPtr<SDockTab> OwnerTab;

	/** Whether the panes draw a space picker of their own. A host that shows one elsewhere, through ShownSpaceModel, clears it. */
	bool bShowSpacePicker = true;

	/**
	 * For the host's UI: the space model of the pane the document tab shows, or null while it shows none. The host makes
	 * the signal, and the panes set it in turn as they become the one shown. A space picker built through
	 * FPurposes::SpacePickerID under this scope follows it.
	 */
	UE::Signals::TWritableSignal<TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::FFeatureSpaceModel>>::FPtr ShownSpaceModel;

	/**
	 * For the host's UI: the menu contributions of the pane the document tab shows, or null while it shows none. Made by
	 * the host and set by the panes, as ShownSpaceModel is. A toolbar built through FPurposes::ToolbarID under this scope
	 * follows it.
	 */
	UE::Signals::TWritableSignal<TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::FFeatureMenuModel>>::FPtr ShownMenuModel;

	/**
	 * The target the host shows, made and set by the host. Optional.
	 * When set, it adjudicates which feature orchestrator within a document tab gets to own the menus.
	 * When unset, the last drawn orchestrator takes control of menus.
	 */
	UE::Signals::TWritableSignal<UE::Editor::DataStorage::RowHandle>::FPtr ShownTarget;

	/**
	 * The ToolMenus menu bar the panes' menus are generated as, which features contribute to by this name. Registered as a
	 * menu bar if nobody registered it. "FeatureOrchestrator.MenuBar" when none.
	 */
	FName MenuBarName;

	/**
	 * What the user's pinned spaces are kept under, per user and per project, so the panes of the host share them and they
	 * outlive the editor. MenuBarName when none.
	 */
	FName SpacePinsKey;

	/**
	 * Adds the host's own objects to the context every menu and toolbar of its panes is generated with, so the host's
	 * entries in those menus (its own sections of a toolbar, say) find what they need. Optional.
	 */
	TFunction<void(FToolMenuContext&)> AddMenuContext;

	/** Key for the orchestrator's file store of user-saved spaces. None disables saving unless SpaceStore is set. */
	FName SpacesKey;

	/** Custom store for user-saved spaces. Overrides SpacesKey. */
	TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::IFeatureSpaceStore> SpaceStore;

	/** The icons the user can give the host's saved spaces, in the order a space picker shows them, besides those of the spaces. */
	TArray<FSlateIcon> SpaceIcons;
};
