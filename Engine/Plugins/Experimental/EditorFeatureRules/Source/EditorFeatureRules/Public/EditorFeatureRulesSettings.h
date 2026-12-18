// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"
#include "UObject/SoftObjectPath.h"

#include "EditorFeatureRulesSettings.generated.h"

USTRUCT()
struct FEditorFeatureMenuRule
{
	GENERATED_BODY()

	/** ToolMenus menu name, e.g. LevelEditor.ActorContextMenu. */
	UPROPERTY(EditAnywhere, Category = "Menu Rule")
	FName Menu;

	/** Entry or section name inside Menu. */
	UPROPERTY(EditAnywhere, Category = "Menu Rule")
	FName Name;
};

/**
 * Rule data of one rule set. Each subclass reads its own section of DefaultEditorFeatureRules.ini
 * and is applied while its condition holds (see EEditorFeatureRuleSet).
 */
UCLASS(MinimalAPI, config = EditorFeatureRules)
class UEditorFeatureRuleSet : public UObject
{
	GENERATED_BODY()

public:
	/** Clears every rule. */
	void Reset();

	/** Appends every rule of Other. */
	EDITORFEATURERULES_API void Append(const UEditorFeatureRuleSet& Other);

	/** Asset classes denied on the CreateAsset list (exact class path match). Existing assets stay visible and openable. */
	UPROPERTY(config, EditAnywhere, Category = "Assets")
	TArray<FSoftClassPath> DeniedAssetClasses;

	/** Class pickers hide Blueprint-generated classes unless their Blueprint asset is one of ClassPickerBlueprintAllowList or a child. */
	UPROPERTY(config, EditAnywhere, Category = "Classes")
	bool bFilterBlueprintClasses = false;

	/** Blueprint asset classes whose generated classes stay in class pickers while bFilterBlueprintClasses is set. */
	UPROPERTY(config, EditAnywhere, Category = "Classes")
	TArray<FSoftClassPath> ClassPickerBlueprintAllowList;

	/** Hides the Blueprint / Add Script button in actor Details for native actors. */
	UPROPERTY(config, EditAnywhere, Category = "Details")
	bool bHideAddScriptButton = false;

	/** Global (nomad) tab ids denied on FGlobalTabmanager. */
	UPROPERTY(config, EditAnywhere, Category = "Tabs")
	TArray<FName> DeniedGlobalTabs;

	/** Tab ids denied on the level editor tab manager. */
	UPROPERTY(config, EditAnywhere, Category = "Tabs")
	TArray<FName> DeniedLevelEditorTabs;

	/** Menu entries denied through the runtime customization MenuPermissions. */
	UPROPERTY(config, EditAnywhere, Category = "Menus")
	TArray<FEditorFeatureMenuRule> DeniedMenuEntries;

	/** Menu sections hidden while applied and restored on unapply. */
	UPROPERTY(config, EditAnywhere, Category = "Menus")
	TArray<FEditorFeatureMenuRule> HiddenMenuSections;

	/** Editor mode ids denied on UAssetEditorSubsystem::GetAllowedEditorModes(). */
	UPROPERTY(config, EditAnywhere, Category = "Modes")
	TArray<FName> DeniedEditorModes;

	/** FLevelEditorCommands command names that can't execute while applied: neither from their hotkey nor from a menu. */
	UPROPERTY(config, EditAnywhere, Category = "Commands")
	TArray<FName> DisabledLevelEditorCommands;

	/** Placement category ids denied on IPlacementModeModule::GetCategoryPermissionList(). */
	UPROPERTY(config, EditAnywhere, Category = "Placement")
	TArray<FName> DeniedPlacementCategories;

	/** Placeable items pass only if their factory is one of these classes or a child. Empty: no placeable item restriction. */
	UPROPERTY(config, EditAnywhere, Category = "Placement")
	TArray<FSoftClassPath> PlacementFactoryAllowList;

	/** Agent tools blocked on the toolset registry, each named "Toolset.Tool" as the registry names it. A blocked tool is left out of the tool list and refused when called. */
	UPROPERTY(config, EditAnywhere, Category = "Toolsets")
	TArray<FString> BlockedToolNames;
};

/** Applied while Editor.Features.ActorAuthoring is off. */
UCLASS(MinimalAPI, config = EditorFeatureRules, defaultconfig)
class UActorAuthoringFeatureRules : public UEditorFeatureRuleSet
{
	GENERATED_BODY()
};

/** Applied while Editor.Features.BlueprintAuthoring is off. */
UCLASS(MinimalAPI, config = EditorFeatureRules, defaultconfig)
class UBlueprintAuthoringFeatureRules : public UEditorFeatureRuleSet
{
	GENERATED_BODY()
};

/** UE6-only presentation (World Settings entry points). Applied in an editor started with the UE6 profile. */
UCLASS(MinimalAPI, config = EditorFeatureRules, defaultconfig)
class UUE6PresentationRules : public UEditorFeatureRuleSet
{
	GENERATED_BODY()
};
