// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/AutomationTest.h"
#include "Templates/Function.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "UObject/NameTypes.h"

// The features are startup settings, so these tests check the state the editor was started in and never change it.
// Full coverage takes one run per launch: default, -ue6, and each feature turned off alone in [ConsoleVariables].
namespace UE::EditorFeatureRulesTests
{
	/** The rules instance the EditorFeatureRules module owns. */
	const FEditorFeatureRules& GetFeatureRules();

	/** Whether the editor was started with RuleSet applied: its feature off, or the UE6 profile for Presentation. */
	bool IsRuleSetApplied(EEditorFeatureRuleSet RuleSet);

	/** True if a rule set applied at launch has a row that HasRow accepts. */
	bool IsRuledAtLaunch(TFunctionRef<bool(const UEditorFeatureRuleSet&)> HasRow);

	bool HasMenuRule(const TArray<FEditorFeatureMenuRule>& Rules, FName Menu, FName Name);

	/** IsRuledAtLaunch for a DeniedMenuEntries row. */
	bool IsMenuEntryRuled(FName Menu, FName Name);

	/** IsRuledAtLaunch for a HiddenMenuSections row. */
	bool IsMenuSectionRuled(FName Menu, FName Name);

	/**
	 * Whether the entity plugins are enabled. The editor disables them unless it starts with actor authoring off, so
	 * the checks that need an entity type skip without them.
	 */
	bool HasEntityPlugins();

	/** Every rule of every set. */
	const UEditorFeatureRuleSet& GetAllRules();

	/** bNow is true while the thing is visible or allowed: hidden if bRuled, visible otherwise. */
	void TestRuled(FAutomationTestBase& Test, const FString& Key, bool bRuled, bool bNow);
}
