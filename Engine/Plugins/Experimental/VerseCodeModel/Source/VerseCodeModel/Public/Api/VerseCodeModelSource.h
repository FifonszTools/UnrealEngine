// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;

/** A span of a source file. Lines are zero-based; columns are byte offsets into the UTF-8 line, as the compiler counts them. */
struct FVerseCodeModelTextRange
{
	int32 StartLine = 0;

	int32 StartColumn = 0;

	int32 EndLine = 0;

	int32 EndColumn = 0;
};

/**
 * The files classes are declared in: their text as last built, whether they may be written, what a save writes, and
 * what the model takes from a file's text held outside it.
 *
 * Reached through FVerseCodeModel::Source().
 */
class FVerseCodeModelSource
{
public:
	/**
	 * Saves the class at VersePath, of the adopted file at FilePath, in place of the model, which no longer reads that
	 * file as the model's own program has it. False when the file was not written.
	 */
	DECLARE_DELEGATE_RetVal_TwoParams(bool, FSaveAdoptedClass, const FString& /*FilePath*/, const UE::Core::FVersePath& /*VersePath*/);

	UE_NONCOPYABLE(FVerseCodeModelSource);

	/**
	 * The text of the class's source file as the last build read it, never the model's edits: those are what
	 * RegenerateClassSourceText renders. An added class, which has no file yet, reads empty.
	 */
	UE_API FString GetSourceText(const UE::Core::FVersePath& VersePath) const;

	/** Whether the file GetSourceText reads may be written by hand: a file still to be made always may. */
	UE_API bool IsSourceTextEditable(const UE::Core::FVersePath& VersePath) const;

	UE_API FString GetClassSourceFilePath(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The file that declares what VersePath names, which a save writes it to: a class, or a data member or a function of
	 * a module or of a class, or a module no build has seen, which one file declares. A member of a class is in its
	 * class's file; a built module is spread over files, so each of its members has its own. Empty for anything else,
	 * and for what no file declares yet.
	 *
	 * @param Signature Which of several functions of that name, as FVerseCodeModelFunction::GetSignature gives it. Empty names a function only when no other has its name.
	 */
	UE_API FString GetSourceFilePath(const UE::Core::FVersePath& VersePath, const FString& Signature = FString()) const;

	/**
	 * The text of the class's source file as a save would write it, the model's edits applied, of the module members it declares too. False for a class that is
	 * not open, for a generated class, which no file declares, or whose text cannot be built, and for a class of an
	 * adopted file, whose text the model does not hold: RegenerateClassSourceTextOver renders that one.
	 */
	UE_API bool RegenerateClassSourceText(const UE::Core::FVersePath& VersePath, FString& OutSourceText) const;

	/**
	 * The text of every file declaring a modified member of the module at VersePath, by file path, as Save would write
	 * them: each file whole, with the other modified classes and module members it declares. Empty for a module with nothing
	 * modified. False for a module the model does not hold, and for a file whose text cannot be built.
	 */
	UE_API bool RegenerateModuleSourceTexts(const UE::Core::FVersePath& VersePath, TMap<FString, FString>& OutSourceTexts) const;

	/**
	 * RegenerateClassSourceText over the file as Base's program has it instead of this model's: this model's edits of the
	 * class, and of the other modified classes of its file, applied to the text Base compiled. For a class of a file
	 * adopted from Base. Base is read during the call only.
	 */
	UE_API bool RegenerateClassSourceTextOver(const FVerseCodeModel& Base, const UE::Core::FVersePath& VersePath, FString& OutSourceText) const;

	/**
	 * Where the class sits in the text GetSourceText reads, as the last build parsed it: the span of its `class(...)`
	 * expression, which starts on the declaration's line after `name :=`. False for a class no build has seen, and for
	 * one the program holds without source.
	 */
	UE_API bool FindClassDeclarationRange(const UE::Core::FVersePath& VersePath, FVerseCodeModelTextRange& OutRange) const;

	/**
	 * What a local compiler compiles into a variant of the program the model reads, with Override's text in place of
	 * the file at its path, full as GetClassSourceFilePath gives it or as the compile knows it: the inputs of the
	 * model's compiler plus that override, which replaces any override the inputs already held for the file. Nothing
	 * is compiled or saved. Unset, with the reason logged, while the compiler holds no program to vary: before its
	 * first compile and while one is in flight.
	 */
	UE_API TOptional<FVerseCodeModelBuildInputs> DescribeInputsWithOverride(const FVerseCodeModelSourceOverride& Override) const;

	/**
	 * DescribeInputsWithOverride for several files at once, each with its own text: what compiles every file someone holds
	 * unsaved text for into one variant of the program, so that each is compiled against the others as they are typed.
	 */
	UE_API TOptional<FVerseCodeModelBuildInputs> DescribeInputsWithOverrides(TConstArrayView<FVerseCodeModelSourceOverride> Overrides) const;

	/**
	 * Takes the classes of the file at FilePath from Other, a model over a variant of this model's program with that
	 * file's text replaced, as DescribeInputsWithOverride describes: every class this model holds for the file is read
	 * again from Other's program, into the same node; a class Other declares there and this model's program does not is
	 * held, and found, listed and saved like any other; one Other no longer declares is gone, as RemoveClass leaves it.
	 * This model's edits of those classes are dropped: Other's text is taken as the whole of the file. Listeners hear
	 * OnClassAboutToChange for each class of the file before any of it changes, so that a transaction scope open around
	 * the call records the adoption for undo, then OnModelChanged.
	 *
	 * The classes are copied: nothing of Other is kept, which may be destroyed once the call returns. What this model
	 * remembers is that the file is adopted, until ReleaseAdoptedFile, DiscardEdits or the next build, each of which
	 * reads the file's classes from this model's own program again. While it is, a save of one of its classes goes to
	 * OnSaveAdoptedClass, and RegenerateClassSourceText answers for it only through RegenerateClassSourceTextOver.
	 *
	 * @return False, with the reason logged and nothing changed, while either model is not Available
	 */
	UE_API bool AdoptFileFrom(const FVerseCodeModel& Other, const FString& FilePath);

	/** Whether the model reads the file's classes as AdoptFileFrom last took them. */
	UE_API bool IsFileAdopted(const FString& FilePath) const;

	/**
	 * Ends the adoption of the file: its classes are read again from this model's program, as the file is on disk, and a
	 * class only the adopted text declared is forgotten. Nothing happens for a file that is not adopted.
	 */
	UE_API void ReleaseAdoptedFile(const FString& FilePath);

	/**
	 * Records that the file is adopted, or no longer is, and nothing more: no class is read again and nothing is
	 * announced. For whoever puts the file's classes back itself, as the undo of an adoption does through the records of
	 * its classes; AdoptFileFrom and ReleaseAdoptedFile are the ones that read the classes.
	 */
	UE_API void MarkFileAdopted(const FString& FilePath, bool bIsAdopted);

	/**
	 * Who saves the classes of adopted files: bound by whoever adopts, which holds the text the model does not. Unbound,
	 * Save refuses a class of an adopted file.
	 */
	UE_API FSaveAdoptedClass& OnSaveAdoptedClass();

	/**
	 * Writes Text as the file at FilePath, where the model's compiler reads it at its next compile: on disk for the
	 * editor's, in memory for a local one. The model itself is not told: its classes change with the compile of the
	 * text. False, with the reason logged, when the file cannot be written.
	 */
	UE_API bool SaveSourceText(const FString& FilePath, const FString& Text);

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelSource(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	FVerseCodeModel& CodeModel;
};

#undef UE_API
