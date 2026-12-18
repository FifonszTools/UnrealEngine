// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelTextEditor : ModuleRules
{
	public VerseCodeModelTextEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// The widgets' public headers derive from Slate types and take them as arguments; the document subsystem's
		// derives from UEditorSubsystem.
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"EditorSubsystem",
				"Slate",
				"SlateCore",
				// The compiler a document compiles its text with, the code model it reads the result through, and the
				// diagnostics the widget shows.
				"VerseCodeModel",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// USubsystem and its collection, which the document subsystem derives from and initializes through.
				"Engine",
				// EKeys, for the text box's key bindings.
				"InputCore",
				// FVerseSyntaxHighlighterMarshaller, which the squiggles extend, and GEditor, which holds the subsystem.
				"UnrealEd",
				// FVerseEditScope, which records what the host model adopts for undo.
				"VerseCodeModelTransactions",
			}
			);
	}
}
