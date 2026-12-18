// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/SetUtilities.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"

namespace uLang
{
class CClass;
class CDataDefinition;
class CDefinition;
class CSemanticProgram;
}

namespace UE::VerseCodeModel
{

/** What the program declares at one Verse path. Any of the three may be null: a path can be named before, or without, being declared. */
struct FProgramPathEntry
{
	const uLang::CDefinition* Definition = nullptr;

	const uLang::CClass* Class = nullptr;

	/** Set for a data member of a class only; a module's is found through Definition. */
	const uLang::CDataDefinition* Field = nullptr;
};

/** A module's direct submodules and classes, by path id. */
struct FProgramModuleChildren
{
	TArray<int32> Submodules;

	TArray<int32> Classes;
};

/**
 * What a reader derives from a program by one sweep of it. It points into the program, and is of no use past it.
 *
 * Paths holds the text of every Verse path once. Everything else names a path by its id, its place in Paths, which
 * holds for as long as no path is removed: paths are only ever added, or emptied all at once.
 */
struct FProgramMaps
{
	TMap<UE::Core::FVersePath, FProgramPathEntry> Paths;

	/** The id of every path that has a class, in the order the sweep met them. */
	TArray<int32> ClassIds;

	/** Every module's direct submodules and classes, keyed by the module's path id. */
	TMap<int32, FProgramModuleChildren> ModuleChildren;

	TMap<int32, TArray<int32>> DirectSubtypes;

	TMap<int32, TArray<int32>> DirectSupertypes;

	/**
	 * The classes each file declares, keyed by MakeProgramFileKey of the file's path. A class the program did not
	 * compile from a syntax tree is under no file.
	 */
	TMap<FString, TArray<int32>> ClassesByFile;

	/** INDEX_NONE for a path the sweep never met. */
	int32 FindPathId(const UE::Core::FVersePath& VersePath) const
	{
		return Paths.FindId(VersePath).AsInteger();
	}

	const UE::Core::FVersePath& GetPath(int32 PathId) const
	{
		return Paths.Get(FSetElementId::FromInteger(PathId)).Key;
	}

	const FProgramPathEntry& GetEntry(int32 PathId) const
	{
		return Paths.Get(FSetElementId::FromInteger(PathId)).Value;
	}

	const FProgramPathEntry* FindEntry(const UE::Core::FVersePath& VersePath) const
	{
		return Paths.Find(VersePath);
	}

	void AppendPaths(TConstArrayView<int32> PathIds, TArray<UE::Core::FVersePath>& OutVersePaths) const
	{
		OutVersePaths.Reserve(OutVersePaths.Num() + PathIds.Num());
		for (const int32 PathId : PathIds)
		{
			OutVersePaths.Add(GetPath(PathId));
		}
	}

	void EmptyMaps()
	{
		Paths.Empty();
		ClassIds.Empty();
		ModuleChildren.Empty();
		DirectSubtypes.Empty();
		DirectSupertypes.Empty();
		ClassesByFile.Empty();
	}
};

/** The key of FProgramMaps::ClassesByFile for a file: the one spelling of its path that both the sweep and a lookup use. */
FString MakeProgramFileKey(const FString& FilePath);

/**
 * Fills OutMaps, which is empty, from Program. It reads the program and nothing else, so the thread that built a
 * program can run it before any other thread has seen that program.
 */
void BuildProgramMaps(const uLang::CSemanticProgram& Program, FProgramMaps& OutMaps);

} // namespace UE::VerseCodeModel
