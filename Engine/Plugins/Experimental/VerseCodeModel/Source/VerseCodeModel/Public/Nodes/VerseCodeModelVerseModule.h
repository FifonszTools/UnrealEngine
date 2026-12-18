// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Templates/SharedPointer.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;
class FVerseCodeModelClass;
class FVerseCodeModelMember;

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

/**
 * The root above classes: a Verse module, whether a package, a folder or one declared inline with `name := module:`.
 *
 * Holds the data members and functions the module declares itself, as a class holds its own: FindModule reads them
 * when it makes the node, without extracting any class, and each build reads them again. Stores no path of its
 * submodules or classes: it asks the model for them each time, and resolves each on demand, so the model's cache
 * keeps owning the class instances and evicting them on rebuild. Nothing in it goes stale, so the model keeps it as it
 * keeps a class: while someone holds it or it carries an unsaved edit, and otherwise until a build evicts it.
 *
 * A walk from a module extracts every class it reaches, bodies included, before the visitor sees it: SkipChildren on a
 * class only skips its members, and GetSubmoduleVersePaths is the way to reach submodules without extracting any
 * class. There is no node above modules on purpose: a walk of the whole program would extract every class.
 */
class FVerseCodeModelVerseModule : public FVerseCodeModelScope
{
private:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Module;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	FVerseCodeModelVerseModule(FPrivateToken, FVerseCodeModel& InCodeModel, UE::Core::FVersePath InVersePath, bool bInEditable);

	virtual EVerseCodeModelNodeKind GetNodeKind() const final { return StaticKind; }

	/** Whether the module has source in this project; false for one a dependency digest declares. As the last build says. */
	bool IsEditable() const { return bEditable; }

	/**
	 * Paths only, nothing extracted, as the model has them: what the last build declares, less what RemoveModule took out,
	 * plus what AddModule made under this module. The program's part is empty while the model has no program to read.
	 */
	UE_API TArray<UE::Core::FVersePath> GetSubmoduleVersePaths() const;

	/** As GetSubmoduleVersePaths, for the classes the module declares directly: less those RemoveClass took out, plus those AddClass made. */
	UE_API TArray<UE::Core::FVersePath> GetClassVersePaths() const;

	/** Null for a path that is not a direct submodule. */
	UE_API TWeakPtr<FVerseCodeModelVerseModule> GetSubmodule(const UE::Core::FVersePath& VersePath) const;

	/** Through FindClass, which extracts the class when the cache does not have it. Null for a path that is not a direct class. */
	UE_API TWeakPtr<FVerseCodeModelClass> GetClass(const UE::Core::FVersePath& VersePath) const;

	/** The classes of this module (not its submodules) that are SupertypeVersePath or derive from it, extracting each. */
	UE_API TArray<TSharedRef<FVerseCodeModelClass>> GetClassesDerivedFrom(const UE::Core::FVersePath& SupertypeVersePath) const;

	/** Submodules, then classes, each resolved on demand, then the module's own members: see the class comment for what a walk extracts. */
	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

	/**
	 * What the next save owes the module's declaration: Insert for one FVerseCodeModel::AddModule made that no build has
	 * seen, Remove for one RemoveModule took out, Keep otherwise.
	 */
	UE_API EVerseCodeModelWriteIntent GetWriteIntent() const;

	/** Whether AddModule made the module and no build has seen it yet. */
	UE_API bool IsDeclarationAdded() const;

	/** Whether RemoveModule took the module out: absent to FindModule and every query until its save. */
	UE_API bool IsDeclarationRemoved() const;

	/**
	 * Whether a save has anything to do for the module: its declaration added or taken out, or its own members edited.
	 * Its classes and submodules report their own edits.
	 */
	UE_API virtual bool IsModified() const override;

protected:
	/** Refused for a module a digest declares, and for one with no file of its own to declare the member in. */
	UE_API virtual FVerseCodeModelResult CanDeclareNewMember() const override;

	UE_API virtual FVerseCodeModelResult CheckHeldForImport() const override;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	bool bEditable = false;

	EVerseCodeModelWriteIntent WriteIntent = EVerseCodeModelWriteIntent::Keep;
};

#undef UE_API
