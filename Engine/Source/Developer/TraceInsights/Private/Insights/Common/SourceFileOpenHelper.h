// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Textures/SlateIcon.h"

class FMenuBuilder;
class FUICommandInfo;

namespace UE::Insights
{

class ISourceFileOpener;

enum class ESourceFileOpenResult : uint8
{
	Opened,
	/** No local file matches the traced path. */
	NoLocalFile,
	/** Several local files match; the Open Source submenu lists them. */
	Ambiguous,
	/** The opener could not open the single match. */
	OpenFailed,
};

ISourceFileOpener* FindSourceFileOpener(TConstArrayView<ISourceFileOpener*> Openers, FStringView TracedFile);

/** The first registered ISourceFileOpener that accepts TracedFile, or null when the source code accessor opens it. */
ISourceFileOpener* FindSourceFileOpener(FStringView TracedFile);

/** Opens TracedFile with Opener when exactly one of the opener's own local files matches it. */
ESourceFileOpenResult OpenWithSourceFileOpener(const ISourceFileOpener& Opener, FStringView TracedFile, uint32 Line);

/**
 * Whether OpenSourceFile can try TracedFile: the opener that handles it has a local file for it, or no opener handles it
 * and the source code accessor is available.
 */
bool CanOpenSourceFile(const FString& TracedFile);

/**
 * Opens a source location recorded in the trace, through the opener that handles it, else through the source code
 * accessor. An opener opens its own single local match or, when it has none, the file the source files search path gives
 * the traced path. Failures are reported through ISourceCodeAccessModule::OnOpenFileFailed.
 */
void OpenSourceFile(const FString& TracedFile, uint32 Line);

/**
 * Adds the Open Source entry for the selected timer's source location to a context menu. A file an opener handles gets
 * an entry that opens its single local match, or a submenu of the matches when there are several; when the opener has
 * none, the file the source files search path gives is its match. Other files get OpenSourceCommand, labelled for the
 * source code accessor.
 */
void AddOpenSourceMenuEntry(FMenuBuilder& MenuBuilder, TSharedPtr<const FUICommandInfo> OpenSourceCommand, bool bHasSourceLocation, const FString& TracedFile, uint32 Line);

/** How a menu entry can open a traced source file, found when the menu or submenu that shows the entry is built. */
struct FSourceFileMenuInfo
{
	/** The application the file opens in; empty when it can't be opened. */
	FText EditorName;

	/** Why the file can't be opened; empty when it can. */
	FText CannotOpenReason;

	/** The opener's local files for the traced path, as for OpenSourceFile; empty without an opener. */
	TArray<FString> LocalFiles;

	FSlateIcon Icon;

	bool CanOpen() const
	{
		return CannotOpenReason.IsEmpty();
	}
};

/** How OpenSourceFile would open TracedFile; CanOpenSourceFile is its CanOpen(). */
FSourceFileMenuInfo GetSourceFileMenuInfo(const FString& TracedFile);

/**
 * Adds an entry that opens TracedFile at Line through OpenSourceFile, with the given label and tooltip, for a file Info says can
 * be opened. A file an opener matches with several local files gets a submenu of them instead.
 */
void AddOpenSourceFileMenuEntry(FMenuBuilder& MenuBuilder, const FText& Label, const FText& ToolTip, const FString& TracedFile, uint32 Line, const FSourceFileMenuInfo& Info);

} // namespace UE::Insights
