// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;
class FVerseCodeModelClass;

/**
 * The classes and the modules the model holds now, never read from the program: nothing is extracted, so the answers are
 * the same while a build runs, with no program to read, as outside one. A class the model holds is one a caller extracted,
 * added, generated or edited; one the program declares and nobody asked for yet is not held. Ask here when only what the
 * model holds can matter, a class's authorship say, since generated classes are always held, or what a save has to write.
 *
 * Reached through FVerseCodeModel::Held().
 */
class FVerseCodeModelHeld
{
public:
	UE_NONCOPYABLE(FVerseCodeModelHeld);

	/**
	 * The class, interface or struct the model holds at VersePath, as FVerseCodeModel::FindClass hands it out: a class
	 * RemoveClass took out is null, and a renamed one is found at its compiled path too. Null for a class not held yet.
	 */
	UE_API TWeakPtr<FVerseCodeModelClass> FindClass(const UE::Core::FVersePath& VersePath) const;

	/**
	 * What the model holds at VersePath: Class, Interface or Struct for a class it holds, Module for a module it holds,
	 * Unknown for anything else, a member's path included. Unlike FVerseCodeModelQuery::GetVersePathKind, a class
	 * RemoveClass took out and a module RemoveModule took out still answer with their kind, until the save that writes
	 * their removal: they are held, and their removal is an edit like another. Nothing is read from the program.
	 */
	UE_API EVersePathKind GetVersePathKind(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The classes and the modules the model holds that a save has something to write for: each one whose IsModified is
	 * true, a class RemoveClass took out and a module RemoveModule took out included, since their removal is still to
	 * be written. Classes first, then modules; GetVersePathKind tells a path's kind, for one taken out too. Nothing is
	 * extracted, and a class generated from an asset, which has no file to save, is left out.
	 */
	UE_API void GatherModifiedVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const;

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelHeld(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	FVerseCodeModel& CodeModel;
};

#undef UE_API
