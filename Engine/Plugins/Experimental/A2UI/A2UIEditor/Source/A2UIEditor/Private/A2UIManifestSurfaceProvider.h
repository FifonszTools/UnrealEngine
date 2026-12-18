// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "A2UISurfaceProvider.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"

class FJsonObject;
class FJsonValue;

namespace UE::A2UI
{

/**
 * A surface described by a Surface.json manifest and implemented by scripts: the data model is the result of a
 * Python model script. An action runs inside the manifest's action scope, or one editor transaction without one, so
 * the edits a toolset records while it is open are one undo step; changes made elsewhere reach the surface through
 * NotifyKeysChanged (A2UIVerse relays the Verse code model's) or NotifySurfaceDataChanged.
 *
 * Surface.json: {surfaceId, keyField, displayName, icon (a brush name), menu, menuSection, openScript (an action
 * script the menu entry runs, picking a key and calling open_surface, in place of a window without a key), layout (file),
 * actions (folder), guide (file), model (script, run with {<keyField>: key, valuePaths}; its result is the model,
 * whose optional summary is the MCP text line), errorPrefixes [text stripped from script errors],
 * newField {array, match, flag, skipWhen, uiPath} (the member a newFieldName names; uiPath, /ui/editing by default, the
 * client state the panel writes it into), consoleCommand (a console command the
 * editor registers that opens the surface on the key it is given, as A2UIVerse.Open does for verse_layout), actionScope (an action scope registered
 * with RegisterActionScope that makes an action one undo step and puts back what a failed script changed; without one,
 * a plain editor transaction, which a failed script cancels without putting anything back)}. Paths are relative to the
 * manifest's folder.
 */
class FA2UIManifestSurfaceProvider : public IA2UISurfaceProvider
{
public:
	/** Reads <Directory>/Surface.json; null with OutError set when it is missing or incomplete. */
	static TSharedPtr<FA2UIManifestSurfaceProvider> Load(const FString& Directory, FString& OutError);

	virtual FName GetSurfaceId() const override;
	virtual FString GetKeyField() const override;
	virtual FText GetDisplayName() const override;
	virtual FSlateIcon GetIcon() const override;
	virtual FName GetMenuName() const override;
	virtual FName GetMenuSection() const override;
	virtual FString GetOpenScript() const override;
	virtual FString GetDefaultLayoutFilename() const override;
	virtual FString GetActionsDirectory() const override;
	virtual FString GetAuthoringGuideText() const override;
	virtual TValueOrError<TSharedRef<FJsonObject>, FString> BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const override;
	virtual void ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const override;
	virtual FString GetNewFieldClientPath() const override;
	virtual FString DescribeActionError(const FString& ErrorText) const override;
	virtual FString GetTextSummary(const FString& Key, const FJsonObject& DataModel) const override;
	virtual void RegisterComponents(FA2UICatalog& Catalog) const override;
	virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const override;

	/** The manifest's consoleCommand; empty when it names none. */
	const FString& GetConsoleCommand() const { return ConsoleCommand; }

private:
	struct FNewFieldRule
	{
		FString Array;
		FString Match;
		FString Flag;
		FString SkipWhen;
		FString UiPath;
	};

	FString Directory;
	FName SurfaceId;
	FString KeyField;
	FText DisplayName;
	FString IconName;
	FName MenuName;
	FName MenuSection;
	FString OpenScript;
	FString ConsoleCommand;
	FString LayoutFile;
	FString ActionsFolder;
	FString GuideFile;
	FString ModelScript;
	FName ActionScope;
	TArray<FString> ErrorPrefixes;
	FNewFieldRule NewField;
};

} // namespace UE::A2UI
