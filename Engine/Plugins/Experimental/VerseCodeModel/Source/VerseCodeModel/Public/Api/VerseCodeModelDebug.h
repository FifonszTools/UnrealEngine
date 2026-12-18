// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/DateTime.h"
#include "Misc/Optional.h"
#include "UObject/NameTypes.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;

/** Memory held by one of the code model's caches. */
struct FVerseCodeModelCacheMemory
{
	/** Which cache, prefixed by its owner: "Reader." or "Model.". */
	FName Name;

	int32 Num = 0;

	/**
	 * Bytes the cache owns: its table, the string of every Verse path it holds, and any per-entry array. Compiler
	 * objects it points at belong to the Verse program and are not counted.
	 */
	SIZE_T AllocatedSize = 0;

	/**
	 * Entries nothing but the cache holds a shared reference to and that carry no unsaved work: what the next Verse
	 * build evicts while vce.CodeModel.EnableCacheEvictionOnVerseRebuild is on, since the model can extract them
	 * again. Weak references are not visible, so a client holding only one sees its entry expire. Unset for caches
	 * that are never evicted.
	 */
	TOptional<int32> EvictableNum;
};

/** The files of a source project, and the text it keeps in memory for them. */
struct FVerseCodeModelSourceProjectMemory
{
	int32 PackageNum = 0;

	/** Source files and package digests. */
	int32 FileNum = 0;

	/** Those whose text the project holds, rather than a path it reads the file from at each compile. */
	int32 InMemoryFileNum = 0;

	/** Bytes of that text. The packages, modules and file objects themselves are not sized. */
	SIZE_T TextSize = 0;
};

/**
 * Shallow memory report of the code model, for diagnostics.
 *
 * Counts what the caches themselves allocate. Class instances are counted by their object size only: the fields
 * and value trees an instance owns are not measured, and InstanceFieldNum stands in for them. Two kinds of tree an
 * instance holds are measured: the body trees of its functions, as BodySize, and the initializers its fields hold
 * as expressions, as InitializerExpressionSize.
 */
struct FVerseCodeModelMemoryReport
{
	TArray<FVerseCodeModelCacheMemory> Caches;

	/** Fields the class instances declare, as a measure of the instance memory the report does not size. */
	int32 InstanceFieldNum = 0;

	/** Functions and block clauses of the class instances that hold a body tree, whether or not GetBody hands it out. */
	int32 BodyNum = 0;

	/** Expression nodes across those trees. The original kept for an edited node is sized, not counted. */
	int32 BodyNodeNum = 0;

	/**
	 * Bytes those trees allocate: each node's object, texts and child arrays, originals included. The value a
	 * literal wraps and the shared-pointer control blocks are not counted.
	 */
	SIZE_T BodySize = 0;

	/** Initializers the class instances' own fields hold as an expression, at any depth of the field's value. */
	int32 InitializerExpressionNum = 0;

	/** Expression nodes across those initializers. */
	int32 InitializerExpressionNodeNum = 0;

	/** Bytes those expression trees allocate, counted as BodySize is. */
	SIZE_T InitializerExpressionSize = 0;

	// Why class instances are not evictable. Each reason is counted on its own, so one instance can count under several.

	/** Another owner holds a shared reference, as a caller does that pinned the instance for the length of a call. */
	int32 SharedInstanceNum = 0;

	/** The instance carries unsaved edits. */
	int32 ModifiedInstanceNum = 0;

	/** The class was added in the model and has not been saved. */
	int32 AddedInstanceNum = 0;

	/** Classes extracted into the cache since the last model change: evicted ones asked for again, or ones new to the cache. */
	int32 ExtractedSinceModelChangeNum = 0;

	/** The program reader plus its caches. */
	SIZE_T ReaderSize = 0;

	/** ReaderSize plus the model's caches, BodySize and InitializerExpressionSize. */
	SIZE_T TotalSize = 0;

	/**
	 * How long the sweep of the program that filled the reader's caches took. It follows every build of the program
	 * the model reads: a Verse build for the editor's model, a local compile for a model over a program of its own.
	 */
	double LastCacheBuildSeconds = 0.0;

	/**
	 * Whether that sweep ran on the thread that built the program, off the game thread, the reader taking its result:
	 * LastCacheBuildSeconds is then time the game thread did not spend.
	 */
	bool bLastCacheBuildOffGameThread = false;

	/** When the reader had its caches, in UTC. Zero ticks before the first time. */
	FDateTime LastCacheBuildTime;

	// What the model's compiler and program hold beside the model. Neither is part of TotalSize.

	/**
	 * The project source the model's compiler keeps for the local compiles of its program
	 * (FVerseCodeModelProjectSource). Unset for a compiler that keeps none, and until the first such compile
	 * assembles it.
	 */
	TOptional<FVerseCodeModelSourceProjectMemory> ProjectSource;

	/**
	 * The source project of the program the model reads, when that program was compiled from a copy of its own: a
	 * local compile's deep copy of a project source. Unset for a program that shares its source project, as the
	 * editor's does with Solaris.
	 */
	TOptional<FVerseCodeModelSourceProjectMemory> ProgramSourceProject;
};

/**
 * The code model's diagnostics for tools and the console: syntax-tree dumps, the classes it holds, its memory.
 *
 * Reached through FVerseCodeModel::Debug().
 */
class FVerseCodeModelDebug
{
public:
	UE_NONCOPYABLE(FVerseCodeModelDebug);

	UE_API FString PrintAst(const UE::Core::FVersePath& VersePath) const;

	UE_API FString PrintVst(const UE::Core::FVersePath& VersePath) const;

	/** Logs every class instance the model holds with its edit flags, for vce.CodeModel.ClassInstances. */
	UE_API void LogClassInstances() const;

	/** Measured on every call; see FVerseCodeModelMemoryReport for what it counts. */
	UE_API FVerseCodeModelMemoryReport GetMemoryReport() const;

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelDebug(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	FVerseCodeModel& CodeModel;
};

#undef UE_API
