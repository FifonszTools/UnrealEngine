// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FVerseCodeModelVerseModule;
class SMultiLineEditableTextBox;
class SVerseCodePanel;
class SVerseDetailsPanel;
class SWidget;
class SWidgetSwitcher;

/**
 * A view into a module via a Verse path: a code pane beside the details panel on the module, which shows and edits
 * the module's own data members and functions, with the module panel, when one is given, before both and a toggle
 * that shows and hides it.
 *
 * The code pane shows the module's text, read-only: every file the module is spread over, one after the other under
 * a comment naming it. A file the model holds edits of is given as a save would write it, not as it is on disk;
 * that is also how a file no save has made yet is given. Asked for one of the module's own data members or
 * functions, the code pane shows the code panel of that member instead, at its declaration, and the details panel
 * opens the member's row.
 */
class SVerseModuleView : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseModuleView) {}
		/** Verse path of the module to show. */
		SLATE_ARGUMENT(UE::Core::FVersePath, VersePath)
		/** The file the module's text is scrolled to first. Empty for the top. */
		SLATE_ARGUMENT(FString, FilePath)
		/** One of the module's own data members or functions, to show in place of the module's text. Empty for the text. */
		SLATE_ARGUMENT(UE::Core::FVersePath, MemberVersePath)
		/** Laid out as the first panel. The view only hosts it: its owner keeps it across the views it makes. */
		SLATE_ARGUMENT(TSharedPtr<SWidget>, ModulePanel)
		/** Asked to show a class in place of this view. Unbound means class links do nothing. */
		SLATE_EVENT(FOnNavigateToVerseClass, OnNavigateToClass)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVerseModuleView() override;

	const UE::Core::FVersePath& GetVersePath() const;

	/** The member whose code panel is shown; empty while the module's text is. */
	const UE::Core::FVersePath& GetMemberVersePath() const;

	/** Shows the module's text where it was last scrolled to. */
	void ShowModuleText();

	/** Shows the module's text at the part that is InFilePath, if the module has that file. */
	void ShowFile(const FString& InFilePath);

	/** Shows the code panel of one of the module's own data members or functions, at its declaration. */
	void ShowMember(const UE::Core::FVersePath& InMemberVersePath);

	/** Reads the module, its files and their texts from the code model again, and has the details rebuilt. */
	void Refresh();

private:
	/** The text a save would write to InFilePath, or null when the model holds no edit of that file. */
	const FString* FindSavedText(const FString& InFilePath) const;

	/** Refresh without the details: the module's files and their texts alone. */
	void RefreshModuleText();

	void OnVersePathSaved(const UE::Core::FVersePath& InVersePath);

	void OnVersePathEdited(const UE::Core::FVersePath& InVersePath);

	void OnNavigateToClass(const UE::Core::FVersePath& InVersePath);

	UE::Core::FVersePath VersePath;

	UE::Core::FVersePath MemberVersePath;

	/** Null while VersePath names no module the model has. */
	TWeakPtr<const FVerseCodeModelVerseModule> WeakModule;

	TArray<FString> FilePaths;

	/** By index of FilePaths: the line of the module's text, zero-based, where the part of each file starts. */
	TArray<int32> FileStartLines;

	/** By file path: what Save would write to each file the model holds edits of. */
	TMap<FString, FString> SavedTexts;

	FOnNavigateToVerseClass NavigateToClassDelegate;

	/** The module's text first, the member's code panel second. */
	TSharedPtr<SWidgetSwitcher> CodeSwitcher;

	TSharedPtr<SMultiLineEditableTextBox> ModuleTextBox;
	TSharedPtr<SVerseCodePanel> MemberCodePanel;
	TSharedPtr<SVerseDetailsPanel> DetailsPanel;
};
