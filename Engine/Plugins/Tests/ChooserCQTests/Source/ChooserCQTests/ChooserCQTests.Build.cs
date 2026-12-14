// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

public class ChooserCQTests : ModuleRules
{
	public ChooserCQTests(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"CQTest",
			"UnrealEd",          // factories, FKismetEditorUtilities, asset deletion
			"AssetTools",        // IAssetTools::CreateAsset (the Content Browser creation path)
			"BlueprintGraph",
			"AnimGraph",         // UAnimGraphNode_Root, UAnimationGraphSchema
			"AnimGraphRuntime",
			"Chooser",
			"ChooserUncooked",   // UAnimGraphNode_ChooserPlayer
			"ChooserEditor",     // UChooserTableEditorLibrary, FChooserPlayerInitializer
			"BlendStack",        // FAnimNode_BlendStack_Standalone::GetAnimAsset
			"BlendStackEditor",  // AnimGraphNode_BlendStack.h (base of the Chooser Player graph node)
		});
	}
}
