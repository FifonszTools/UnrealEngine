// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Internationalization/Text.h"
#include "IVerseDetailsCustomization.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FVerseCodeModel;
class SWidget;

/** Whether a class view extension applies to the class at the Verse path. Asked each time a class is shown, and again after each Verse build, each edit of a class of its file and each undo or redo. */
DECLARE_DELEGATE_RetVal_TwoParams(bool, FOnMatchVerseClassView, const FVerseCodeModel& /*CodeModel*/, const UE::Core::FVersePath& /*VersePath*/);

/** Shows another class in the view the caller is part of, as a class link in the details panel does. */
DECLARE_DELEGATE_OneParam(FOnNavigateToVerseClass, const UE::Core::FVersePath& /*VersePath*/);

/** What a class view extension's widget is built with. */
struct FVerseClassViewExtensionArgs
{
	/** The class the view shows. */
	UE::Core::FVersePath VersePath;

	/** Unbound means the widget has no way to navigate. */
	FOnNavigateToVerseClass OnNavigateToClass;

	/**
	 * Whether edits that change the class in the code model are refused for now, and why: the text editor holds edits
	 * of the file that the model has not seen. Unbound means never locked.
	 */
	TAttribute<bool> AreStructuralEditsLocked;

	TAttribute<FText> StructuralLockReason;
};

DECLARE_DELEGATE_RetVal_OneParam(TSharedRef<SWidget>, FOnMakeVerseClassViewExtension, const FVerseClassViewExtensionArgs& /*Args*/);

/**
 * A widget shown beside the code and details panels for the classes it claims: a state tree for a state
 * machine, a viewport for a mesh component.
 *
 * The match is asked per class shown, so it should answer from what the code model already has rather than
 * extract on its own account.
 */
struct FVerseClassViewExtension
{
	/** Identity: registering again under the same name replaces the earlier registration. */
	FName Name;

	/** What the class view's show and hide toggle for the widget reads. Empty shows Name. */
	FText DisplayName;

	FOnMatchVerseClassView Matches;

	FOnMakeVerseClassViewExtension MakeWidget;
};

/**
 * How the details panel frames a row it has handed to a customization.
 *
 * Given at registration, so these describe the customization rather than any one row.
 */
struct FVerseDetailsPanelCustomizationOptions
{
	/**
	 * Drops the rows for the members of the customized value.
	 *
	 * True where the customization already presents the whole value, as a swatch does for a color's R, G
	 * and B; the member rows would only repeat it. Leave it false where the customization is a summary and
	 * the members are still worth reaching.
	 */
	bool bHideChildren = false;

	/**
	 * Puts the field name on its own line above the widget, which then spans the whole row.
	 *
	 * For a customization too wide to sit in the value column beside a fixed-width name - a grid of entry
	 * boxes, say. The name and the edited marker stay on the line above, so the row is still identifiable.
	 */
	bool bNameAboveValue = false;
};

/** Public face of the Verse Code Model Debugger: how another module changes the way a Verse type is shown. */
class IVerseCodeModelDebuggerModule : public IModuleInterface
{
public:
	static IVerseCodeModelDebuggerModule& Get()
	{
		return FModuleManager::LoadModuleChecked<IVerseCodeModelDebuggerModule>("VerseCodeModelDebugger");
	}

	/**
	 * Takes over the widget for details panel rows whose value instantiates the given Verse type.
	 *
	 * Registering a type twice replaces the first registration.
	 *
	 * @param TypeVersePath	Verse path of the type as an archetype value reports it, such as
	 *						`/Verse.org/Colors/color`. An FName, which makes the match case-insensitive
	 *						where Verse is not - no realistic pair of Verse type paths differs only by case.
	 * @param Factory		Makes the customization. Called per row, so a customization may hold row state.
	 * @param InOptions		How the panel frames the rows this draws.
	 */
	virtual void RegisterDetailsPanelCustomization(
		FName TypeVersePath,
		FOnGetVerseDetailsCustomization Factory,
		const FVerseDetailsPanelCustomizationOptions& InOptions) = 0;

	virtual void UnregisterDetailsPanelCustomization(FName TypeVersePath) = 0;

	/**
	 * Makes the customization registered for a Verse type, if there is one.
	 *
	 * @return A new customization, or null when the type has none registered.
	 */
	virtual TSharedPtr<IVerseDetailsCustomization> MakeDetailsPanelCustomization(FName TypeVersePath) const = 0;

	/**
	 * The options a Verse type's customization was registered with.
	 *
	 * Separate from making one, so a caller that only needs to know how a row is framed - whether its
	 * members are offered, say - does not instantiate a customization to find out.
	 *
	 * @return The options, or unset when the type has no customization registered.
	 */
	virtual TOptional<FVerseDetailsPanelCustomizationOptions> FindDetailsPanelCustomizationOptions(
		FName TypeVersePath) const = 0;

	/** Shows Extension's widget beside the code and details panels of every class its match claims. */
	virtual void RegisterClassViewExtension(FVerseClassViewExtension Extension) = 0;

	virtual void UnregisterClassViewExtension(FName Name) = 0;

	/** The registered extensions claiming the class at VersePath, in registration order. */
	virtual TArray<FVerseClassViewExtension> FindClassViewExtensions(
		const FVerseCodeModel& CodeModel,
		const UE::Core::FVersePath& VersePath) const = 0;

	/**
	 * Broadcast after the Verse Code Model Debugger writes a Verse source file.
	 * @param FilePath	Absolute path of the file written.
	 */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnVerseSourceFileWritten, const FString& /*FilePath*/);
	virtual FOnVerseSourceFileWritten& OnVerseSourceFileWritten() = 0;

	/** Records that the text editor wrote FilePath: until the next Verse build, the compiled program is behind the file. */
	virtual void NoteSourceFileWrittenAsText(const FString& FilePath) = 0;

	/**
	 * Whether FilePath was written as text since the last Verse build. A save from the code model would then regenerate
	 * the file from a tree it has moved past, so structural edits wait for the build.
	 */
	virtual bool IsSourceFileWrittenAsTextSinceBuild(const FString& FilePath) const = 0;

	/** Records that the code model wrote FilePath: its edits are on disk until the next edit of a class of the file. */
	virtual void NoteSourceFileWrittenFromModel(const FString& FilePath) = 0;

	/** Records an edit of a class of FilePath in the code model: the file no longer holds the model's edits. */
	virtual void NoteSourceFileEditedInModel(const FString& FilePath) = 0;

	/**
	 * Whether the code model's edits of FilePath are on disk: written, and nothing edited since. The model still counts
	 * them as modified until a build, but a save would write what the file already holds.
	 */
	virtual bool IsSourceFileWrittenFromModelSinceEdit(const FString& FilePath) const = 0;
};
