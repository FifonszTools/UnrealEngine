// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Framework/Commands/UICommandInfo.h"
#include "Internationalization/Text.h"
#include "Style/CharacterEditToolsEditorStyle.h"
#include "Templates/SharedPointer.h"
#include "Textures/SlateIcon.h"
#include "Tools/InteractiveToolsCommands.h"
#include "UObject/NameTypes.h"

/**
 * Registers one shared command (like UI_COMMAND, but takes its icon from the shared style set via the
 * in-scope SharedStyleSetName rather than this context's). IconSuffix keys under "CharacterEditTools.".
 */
#define REGISTER_CHARACTER_TOOL_COMMAND(Command, Label, Tooltip, IconSuffix, ActionType) \
	FUICommandInfo::MakeCommandInfo( \
		this->AsShared(), \
		Command, \
		TEXT(#Command), \
		NSLOCTEXT("CharacterEditToolsCommands", #Command, Label), \
		NSLOCTEXT("CharacterEditToolsCommands", #Command "_ToolTip", Tooltip), \
		FSlateIcon(SharedStyleSetName, TEXT("CharacterEditTools.") TEXT(IconSuffix)), \
		EUserInterfaceActionType::ActionType, \
		FInputChord{})

/**
 * CRTP base declaring the commands shared across editor plugins, with icons from FCharacterEditToolsEditorStyle.
 * Derive as your own context type and call RegisterSharedCommands() from RegisterCommands():
 *   class FMyToolCommands : public TCharacterEditToolsEditorCommands<FMyToolCommands> { ... };
 */
template<typename DerivedType>
class TCharacterEditToolsEditorCommands : public TInteractiveToolCommands<DerivedType>
{
public:

	/** Loads the Materials palette. */
	TSharedPtr<FUICommandInfo> LoadMaterialsTools;

	/** Activates the Eyes tool. */
	TSharedPtr<FUICommandInfo> BeginEyesTool;

	/** Activates the Teeth tool. */
	TSharedPtr<FUICommandInfo> BeginTeethTool;

	/** Activates the Makeup tool. */
	TSharedPtr<FUICommandInfo> BeginMakeupTool;

	/** Activates the Skin tool. */
	TSharedPtr<FUICommandInfo> BeginSkinTool;

	/** Activates the Material Overrides tool. */
	TSharedPtr<FUICommandInfo> BeginMaterialOverridesTool;

	/** Loads the Import palette. */
	TSharedPtr<FUICommandInfo> LoadImportTools;

	/** Activates the Conform From Template tool. */
	TSharedPtr<FUICommandInfo> BeginConformFromTemplateTool;

	/** Activates the head-only custom mesh preview and editing tool. */
	TSharedPtr<FUICommandInfo> BeginConformFromCustomMeshTool;

	/** Loads the Head & Body palette. */
	TSharedPtr<FUICommandInfo> LoadHeadAndBodyTools;

	/** Activates the Sculpt tool. */
	TSharedPtr<FUICommandInfo> BeginSculptTool;

	/** Activates the Move tool. */
	TSharedPtr<FUICommandInfo> BeginMoveTool;

	/** Activates the Body Type tool. */
	TSharedPtr<FUICommandInfo> BeginBodyTypeTool;

protected:

	TCharacterEditToolsEditorCommands(const FName InContextName, const FText& InContextDesc, const FName InContextParent, const FName InStyleSetName)
		: TInteractiveToolCommands<DerivedType>(InContextName, InContextDesc, InContextParent, InStyleSetName)
	{
	}

	/** Registers the shared commands; icons come from the shared style set, not this context's. */
	void RegisterSharedCommands()
	{
		const FName SharedStyleSetName = FCharacterEditToolsEditorStyle::Get().GetStyleSetName();

		REGISTER_CHARACTER_TOOL_COMMAND(LoadMaterialsTools, "Materials", "Use the materials controls to customize the character's appearance.", "Materials", RadioButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginEyesTool, "Eyes", "Customize the look of the character's eyes.", "Eyes", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginTeethTool, "Teeth", "Customize the look of the character's teeth.", "Teeth", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginMakeupTool, "Makeup", "Customize the character's makeup.", "Makeup", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginSkinTool, "Skin", "Customize the look of the character's skin.", "Skin", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginMaterialOverridesTool, "Material Overrides", "Assign custom materials to the character's configured material slots.", "Materials", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(LoadImportTools, "Import", "Import external mesh or data to drive your character's head and body shape.", "Import", RadioButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginConformFromTemplateTool, "From Template", "Conform the character's head, and its body where it has one, to a template mesh.", "ConformFromTemplate", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginConformFromCustomMeshTool, "From Custom Mesh", "Preview a custom head mesh and edit its fitting inputs.", "ConformFromCustomMesh", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(LoadHeadAndBodyTools, "Head & Body", "Main editing workspace for sculpting the head shape, blending features, and configuring body proportions.", "HeadAndBody", RadioButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginSculptTool, "Sculpt", "Sculpt the shape of the character's head.", "Sculpt", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginMoveTool, "Move", "Move and transform regions of the character's head.", "Move", ToggleButton);

		REGISTER_CHARACTER_TOOL_COMMAND(BeginBodyTypeTool, "Body Type", "Select the character body type.", "BodyType", ToggleButton);
	}
};

#undef REGISTER_CHARACTER_TOOL_COMMAND
