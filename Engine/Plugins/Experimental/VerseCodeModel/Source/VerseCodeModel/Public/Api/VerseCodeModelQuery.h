// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"
#include "Types/VerseCodeModelPath.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;
struct FVerseCodeModelClassHeader;
struct FVerseCodeModelType;
enum class EVerseCodeModelNodeKind : uint8;

/**
 * What the code model answers about Verse paths: their kinds, the classes under a path, supertypes and implementors.
 *
 * Answers are as the model has them, not as the last build left them: a class added and not built yet is listed, and
 * a supertype added or removed on a class the model holds is followed. A class RemoveClass took out is absent at once,
 * built or not, as FindClass has it: its subclasses still name it as a supertype, as their source does, but nothing
 * above it is reached through it. Only the classes the model already holds are consulted, never extracted for the
 * purpose, since a class nobody extracted carries no edit. What the last build compiled, without the edits, is
 * FVerseCodeModel::Program()'s to answer.
 *
 * Reached through FVerseCodeModel::Query().
 */
class FVerseCodeModelQuery
{
public:
	UE_NONCOPYABLE(FVerseCodeModelQuery);

	/**
	 * What VersePath names as the model has it now. A class the model holds answers for its own path and its members',
	 * edits included: a class or member added, renamed or overridden answers at its new path, and a path a rename, a removal
	 * or a dropped override left names nothing. Any other path answers as the compiled program declares it. A class
	 * RemoveClass took out is Unknown, built or not, and so are its members.
	 */
	UE_API EVersePathKind GetVersePathKind(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Whether a class is at VersePath: one the build declares, or one added in the model. A class RemoveClass took out
	 * is not, built or not: its instance is held only until a save leaves it out of its file. A renamed class is at its new
	 * path only, built or not.
	 */
	UE_API bool HasVersePath(const UE::Core::FVersePath& VersePath) const;

	/** Every class, as HasVersePath counts them. */
	UE_API void GatherAllClassVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * A page of the classes GatherAllClassVersePaths lists, appended, for a caller that reads them all over several
	 * frames: a million classes take half a second in one call. A page covers MaxNum slots of the model's lists, so it
	 * can add fewer paths than MaxNum, none included. The pages follow no order.
	 *
	 * @param Cursor Zero for the first page, then what the page before returned. Good until the model changes or
	 * builds: a caller that hears of either starts again from zero.
	 * @return The cursor of the next page; INDEX_NONE once this page was the last.
	 */
	UE_API int32 GatherClassVersePathsPage(int32 Cursor, int32 MaxNum, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * How many slots GatherClassVersePathsPage's cursor counts in all: what a caller reading every page measures its
	 * progress against. It can be more than there are classes: a built class the model also holds counts twice. Good
	 * until the model changes or builds, as a cursor.
	 */
	UE_API int32 GetClassVersePathsSlotNum() const;

	/** The classes under RootVersePath, by whole path steps, RootVersePath itself excluded. As GatherAllClassVersePaths. */
	UE_API void GatherClassVersePaths(const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * The header of each class, interface or struct among VersePaths, appended in their order; a path that names none
	 * adds nothing. No class is extracted for it, so a caller may ask for every class of the program, a slice of the
	 * paths at a time: a class the model holds answers as it stands, edits included, any other as the last build
	 * declares it. As FindClass, a class the project's source declares has no header while the last build failed.
	 */
	UE_API void GatherClassHeaders(TConstArrayView<UE::Core::FVersePath> VersePaths, TArray<FVerseCodeModelClassHeader>& OutHeaders) const;

	/**
	 * Every module, as FindModule finds them: the ones the last build declares, without those RemoveModule took out,
	 * and the ones AddModule made that no build has seen. No module node is made for it. The paths follow no order.
	 */
	UE_API void GatherAllModuleVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * A page of the modules GatherAllModuleVersePaths lists, appended, for a caller that reads them all over several
	 * frames. As GatherClassVersePathsPage: a page covers MaxNum slots, so it can add fewer paths than MaxNum, none
	 * included, and the pages follow no order.
	 *
	 * @param Cursor Zero for the first page, then what the page before returned. Good until the model changes or
	 * builds: a caller that hears of either starts again from zero.
	 * @return The cursor of the next page; INDEX_NONE once this page was the last.
	 */
	UE_API int32 GatherModuleVersePathsPage(int32 Cursor, int32 MaxNum, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** As GetClassVersePathsSlotNum, for GatherModuleVersePathsPage's cursor. */
	UE_API int32 GetModuleVersePathsSlotNum() const;

	/** Every class and interface VersePath inherits from, however far up, VersePath itself excluded. */
	UE_API void GatherSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** Every class and interface that inherits from VersePath, however far down, VersePath itself excluded. */
	UE_API void GatherImplementors(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * What FVerseCodeModel::Save(VersePath) writes, VersePath first. What a caller checks out, or asks "is anything
	 * unsaved" of.
	 *
	 * For a class: every other modified class of its file, the classes a rename made from it reaches, then every module
	 * with a modified member in the file of one of those classes, then, for each member no build has seen that one of
	 * those classes names, what the file declaring it holds: its modified classes and every module with a modified member
	 * in it. Such a module is listed for those members alone: its modified members in other files are not written.
	 * For a module the model holds: every modified class and every other module with modified members that the files of
	 * its modified members declare, then the classes a rename of its members respelled, each with what its own save
	 * carries. For a class or a module no build has seen: the modules above it that no build has seen either and no save
	 * has written, which its save writes first. A module's path and a class's are told apart by GetVersePathKind.
	 */
	UE_API void GatherSavedWith(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * What a reference declared as Type may name: the classes under a `subtype(t)` bound, t included, as
	 * GatherImplementors has them, so an added class is among them and a removed one is not, less those a constraint
	 * (`castable_subtype(t)`, `concrete_subtype(t)`) does not admit, as the last build judges them; the enumerators of an
	 * enumeration. Empty for a type that holds no reference.
	 */
	UE_API void GatherReferenceCandidates(const FVerseCodeModelType& Type, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * The constants an initializer declared as Type may name from the class at ContextVersePath: the data definitions of a
	 * module, not var, declared as Type, that the class may read (FVerseCodeModelValidation::CanRead), sorted by path.
	 * What FVerseCodeModelExpressionValue::NameDefinition takes. As the model has them: a held module's constants answer
	 * as they stand, renamed, retyped, taken out or added; any other module's as the last build declares them.
	 * ContextVersePath may name a module too. Empty for a context the program cannot read from.
	 */
	UE_API void GatherConstantCandidates(const FVerseCodeModelType& Type, const UE::Core::FVersePath& ContextVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * The attribute classes a bare `@attribute` may name before the declaration of the class, struct or interface at
	 * TargetVersePath: those FVerseCodeModelValidation::CanApplyAttribute allows, among the implementors of `attribute`
	 * as GatherImplementors has them.
	 */
	UE_API void GatherAttributeCandidates(const UE::Core::FVersePath& TargetVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * The same for a member of the class at ClassVersePath: those FVerseCodeModelValidation::CanApplyMemberAttribute
	 * allows. Whether one member can take one more is FVerseCodeModelMember::CanAddAttribute.
	 *
	 * @param MemberKind	Field or Function; any other kind lists nothing.
	 */
	UE_API void GatherMemberAttributeCandidates(const UE::Core::FVersePath& ClassVersePath, EVerseCodeModelNodeKind MemberKind, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/**
	 * The classes whose declaration carries an `@attribute` of the class at AttributeClassVersePath, as the model has
	 * them: a class the model holds answers with its own attributes, any other with the program's. Nothing is loaded.
	 */
	UE_API void GatherClassVersePathsWithAttribute(const UE::Core::FVersePath& AttributeClassVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelQuery(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	/** Whether the model holds a class at VersePath that no build has seen. */
	bool IsUnbuiltClass(const UE::Core::FVersePath& VersePath) const;

	/** The classes the model holds that no build has seen, under RootVersePath, or all of them for an invalid root. */
	void GatherUnbuiltClassVersePaths(const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** VersePath's own supertypes: the held class's when the model holds one, the program's otherwise. */
	void GatherDirectSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	bool IsSubtypeOf(const UE::Core::FVersePath& VersePath, const UE::Core::FVersePath& SupertypeVersePath) const;

	/**
	 * Drops from InOutVersePaths, from FirstIndex on, the classes RemoveClass flagged: the last build still declares
	 * them, so the program's lists name them until the next build. Entries before FirstIndex are the caller's and
	 * stay.
	 */
	void DropClassesBeingRemoved(TArray<UE::Core::FVersePath>& InOutVersePaths, int32 FirstIndex) const;

	FVerseCodeModel& CodeModel;
};

#undef UE_API
