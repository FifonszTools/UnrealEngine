// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelResult.h"

class FVerseCodeModel;
class FVerseCodeModelClass;
class FVerseCodeModelMember;
class FVerseCodeModelScope;

/**
 * The renames the model holds that a build has not seen yet: which classes are renamed away from the path the program
 * declares them at, which of those a save wrote, and which other classes each rename respelled. Translates between
 * the paths the model names things by and the paths the compiled program declares them at.
 *
 * Owned by FVerseCodeModel, whose class instances it reads and puts back.
 */
class FVerseCodeModelRenames
{
public:
	explicit FVerseCodeModelRenames(FVerseCodeModel& InCodeModel);

	UE_NONCOPYABLE(FVerseCodeModelRenames);

	/** Where the compiled program declares what VersePath names: under a renamed class's source path for the class and its members. */
	UE::Core::FVersePath ToProgramVersePath(const UE::Core::FVersePath& VersePath) const;

	/** The inverse of ToProgramVersePath. */
	UE::Core::FVersePath FromProgramVersePath(const UE::Core::FVersePath& ProgramVersePath) const;

	void FromProgramVersePaths(TArrayView<UE::Core::FVersePath> VersePaths) const;

	/** The path the model holds the class the program declares at ProgramVersePath under; null for a class not renamed. */
	const UE::Core::FVersePath* FindRenamedClassPath(const UE::Core::FVersePath& ProgramVersePath) const;

	/**
	 * Follows a class the model moved from OldVersePath to NewVersePath in everything kept by class path.
	 * @param SourceVersePath	Where the program declares the class; invalid for a class no build has seen.
	 */
	void RekeyClass(const UE::Core::FVersePath& SourceVersePath, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath);

	/**
	 * Records the renames among VersePaths as written, which the next build is then taken to have seen: after a swap
	 * the program declares both compiled paths, so the paths alone cannot tell a written swap from a discarded one.
	 */
	void RecordRenamesSaved(TConstArrayView<UE::Core::FVersePath> VersePaths);

	/** RecordRenamesSaved for every renamed class held: a test's stand-in for a save. */
	void RecordAllRenamesSaved();

	/**
	 * Puts back, among the model's class instances, every rename the program has not seen, and forgets everything
	 * recorded. A rename a save wrote is kept while bKeepSavedRenames, as a build does.
	 */
	void RevertRenamesNotBuilt(bool bKeepSavedRenames);

	/** Records every class instance the model holds away from its source path, once they are refreshed from the program. */
	void RecordRenamedClasses();

	/**
	 * Moves Class to NewVersePath, which FVerseCodeModel::RenameClass has checked is free, and respells every class
	 * that names it: those the model holds and those whose source spells the name. Listeners are told of each.
	 *
	 * @return NewVersePath
	 */
	UE::Core::FVersePath RenameClass(FVerseCodeModelClass& Class, const UE::Core::FVersePath& NewVersePath);

	/** Whether no implementor of Scope declares NewName itself, which Scope cannot tell from its own members. */
	FVerseCodeModelResult CanRenameMember(const FVerseCodeModelScope& Scope, const FVerseCodeModelMember& Member, FName NewName) const;

	/**
	 * Carries a rename Scope made to the overrides in its implementors and to the archetypes that set the member, and
	 * records what a save of Scope now writes.
	 */
	void PropagateMemberRename(const FVerseCodeModelScope& Scope, const FVerseCodeModelMember& Member, FName OldName);

	/** Records that Dependent spells a rename Member's class has not saved, so a save of either writes both. */
	void RecordRenameDependent(const FVerseCodeModelMember& Member, const FVerseCodeModelClass& Dependent);

	/** The classes a rename made from the class at VersePath respelled, which a save of it writes too; null when there is none. */
	const TSet<UE::Core::FVersePath>* FindPropagationTargets(const UE::Core::FVersePath& VersePath) const;

	/** Appends the classes whose rename reached the class at TargetVersePath. */
	void GatherPropagationSources(const UE::Core::FVersePath& TargetVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * Records a save of the class at VersePath: UnsavedTargets, those of its targets that did not save, stay recorded
	 * for its next save, and the class is no longer a target of any other.
	 */
	void RecordPropagationSaved(const UE::Core::FVersePath& VersePath, TSet<UE::Core::FVersePath> UnsavedTargets);

private:
	/** Every implementor of Scope, a class, extracted the way FindClass extracts: what renaming a member has to check and rewrite. None for a module. */
	void FindImplementorClasses(const FVerseCodeModelScope& Scope, TArray<TSharedPtr<FVerseCodeModelClass>>& OutImplementors) const;

	FVerseCodeModel& CodeModel;

	/** The renamed classes by their source path: what the program declares at the key, the model holds at the value. */
	TMap<UE::Core::FVersePath, UE::Core::FVersePath> RenamedClassPaths;

	/** The current paths of the renamed classes a save wrote since the last build; see RecordRenamesSaved. */
	TSet<UE::Core::FVersePath> SavedRenamedClassPaths;

	TMap<UE::Core::FVersePath, TSet<UE::Core::FVersePath>> RenamePropagationTargets;
};
