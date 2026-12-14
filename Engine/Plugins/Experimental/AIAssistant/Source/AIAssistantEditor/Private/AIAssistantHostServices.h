// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Internationalization/Text.h"

#include "AIAssistantWebApplication.h"

struct FSoftObjectPath;

namespace UE::AIAssistant
{
	FWebHostServices CreateEditorWebApplicationHostServices();

	// Whether the agent undo queue tracks a conversation's pending files when the
	// EnableAgentUndoQueue dev option is absent or unusable.
	inline constexpr bool DefaultEnableAgentUndoQueue = true;

	// Names the settings module registered a section under, and whether the host shows it.
	struct FSettingsSectionPath
	{
		FName Container;
		FName Category;
		FName Section;
		// False when the host's permission list hides the section, as UEFN does for Editor
		// Preferences sections it has not allow-listed. The viewer selects nothing for one.
		bool bVisible = false;
	};

	// Show Notice in the editor's notification area for four seconds, as the assistant's link notices are shown.
	void ShowNotice(const FText& Notice);

	// The notice to show when ObjectPath's asset is loaded but the graph or node the path names is not in it, which leaves
	// the user on the asset's default graph. Empty when the path names no subobject, its asset is not loaded, or the
	// subobject exists.
	FText GetMissingSubobjectNotice(const FSoftObjectPath& ObjectPath);

	// Resolve the section a page names to the names the settings module registered it under. The
	// category and section match by registered name first, then by the name the settings window
	// shows, without regard to case. Return unset when the settings module has no such section.
	TOptional<FSettingsSectionPath> FindSettingsSection(const FOpenSettingsRequest& Request);

	// Whether FilePath holds text, judged by its first 8 KB: a UTF-16 byte-order mark, or no zero byte. False when the
	// file cannot be read.
	bool IsTextFile(const FString& FilePath);

	// Whether the absolute path FilePath starts at a local drive's root: not a network path, a device path, or, on Windows,
	// an alternate data stream. Opening or showing a file changes nothing, so any local file may be opened.
	bool IsLocalPath(const FString& FilePath);

	// Whether Path has no character that a command line could interpret, so it can be passed to a code editor.
	bool IsSafeOnCommandLine(const FString& Path);

	// Whether the code editor that SourceCodeAccessor names could run the file at Path. Visual Studio and Xcode can open a
	// file with its default application, which runs a script, so with those only known code and text types are safe.
	bool MightRunFromCodeEditor(const FString& Path, FName SourceCodeAccessor);

	// Whether OpenFile opens FullPath, an existing local file, in the default browser: a chat links an HTML file, such as
	// a report, for the user to view.
	bool ShouldOpenInBrowser(const FString& FullPath);

	// Whether OpenFile opens FullPath, an existing local file, in the code editor that SourceCodeAccessor names rather than
	// in the file browser: a text file whose path a command line can take, and which the code editor cannot run.
	bool ShouldOpenInCodeEditor(const FString& FullPath, FName SourceCodeAccessor);

	// Save a code snippet from the page to a new file under Saved/AIAssistant/Snippets, for the code editor that
	// SourceCodeAccessor names to open. The language picks the extension from a fixed list; a language whose files could
	// run, one that code editor could run, or an unknown one gets .txt. Return the file's absolute path, or empty when the
	// snippet is too large or the file cannot be written.
	FString WriteCodeEditorSnippet(const FString& Content, const FString& Language, FName SourceCodeAccessor = NAME_None);

	// Describe the editor's MCP server as a one-element ACP server array. Return unset when the
	// MCP module is not loaded or its server is not running. This does not start the server.
	TOptional<FString> FindEditorMcpServersRawJson();
}
