// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelDebugger : ModuleRules
{
	public VerseCodeModelDebugger(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				// FName, TSharedPtr, the customization factory delegate and IModuleInterface all reach
				// dependents through IVerseCodeModelDebuggerModule.h.
				"Core",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// FPlatformApplicationMisc, the clipboard the Copy and Paste row actions go through.
				"ApplicationCore",
				// IAssetRegistry, which is told of the .verse file an added class is saved to, so that the build finds it.
				"AssetRegistry",
				"CoreUObject",
				// EKeys, referenced by the SListView/STableRow templates SComboBox instantiates.
				"InputCore",
				// IPluginManager, for each Verse plugin's content dir and its VersePath descriptor field.
				"Projects",
				"Slate",
				"SlateCore",
				// ISolarisModule, whose cached package list is dropped before the build that follows an added class.
				"Solaris",
				// Supplies the Verse menu we extend, the Verse icon set and the project content dirs.
				"SolarisEditor",
				// FSolBuildResults, which a finished Verse build hands the tab.
				"SolarisBridge",
				"SolarisLoadCompiler",
				"ToolMenus",
				// GEditor, whose transaction buffer the tab's Ctrl+Z / Ctrl+Y drive.
				"UnrealEd",
				// FULangConversionUtils, for FString <-> uLang::CUTF8String.
				"uLangUE",
				"uLangCore",
				// All Verse AST/VST access goes through this: no uLang compiler type reaches this module.
				"VerseCodeModel",
				// The Verse text view, and the documents it shows.
				"VerseCodeModelTextEditor",
				// Records each details-panel edit as an editor transaction, so it can be undone.
				"VerseCodeModelTransactions",
				// SaveThroughSourceControl, which Save writes the class's file through.
				"VerseCodeModelUtilities",
				// SVerseDefinitionPicker.
				"VerseCodeModelWidgets",
			}
			);
	}
}
