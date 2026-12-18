// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Templates/SharedPointer.h"
#include "VerseScope.h"

class FVerseCodeModelProjectSource;

/** Where a local compile takes the project's Verse packages from. */
enum class EVerseCodeModelPackageMode : uint8
{
	/** Every package is compiled from its source. */
	CompileFromSource,

	/** Packages the editor has already built are read from their digests; only the others are compiled. */
	ReuseEditorDigests,

	/**
	 * Only the packages C++ modules declare, read from the digests the engine made of them as it loaded: nothing of the
	 * project's source, and no snippets or overrides. What can be read before the project is ever compiled.
	 */
	NativePackagesOnly,

	/**
	 * The packages of NativePackagesOnly with the snippets compiled over them: for source that names nothing the project
	 * declares. Nothing of the project's source is assembled, so its assets are not reflected, and an override can only
	 * replace a snippet's text.
	 */
	NativePackagesWithSnippets,

	/**
	 * NativePackagesWithSnippets with only the native packages the compile names: those declared at a Verse path that
	 * the text of a snippet or NativeVersePaths names, and the packages these depend on. Source that names none compiles
	 * over no native package at all. The program differs from a NativePackagesWithSnippets one by design: a native
	 * definition the source reaches without spelling its path is not in it unless NativeVersePaths names it, and source
	 * that uses one fails to compile. That covers what Verse brings into scope by itself, as `message` and `Print`, what
	 * a language feature stands on, as the task class of an async function, and a supertype a caller adds later.
	 */
	NamedNativePackagesWithSnippets,
};

/** Source text compiled beside the project's. Nothing of it is read from disk. */
struct FVerseCodeModelSourceSnippet
{
	/** The snippet's name in the compile: what diagnostics and the program's syntax trees call it. Not read from disk. */
	FString Path;

	FString Text;

	/**
	 * The modules of the package the snippet is in, outermost first, as the folders that hold a file are on disk. Empty
	 * for a snippet of the package's root.
	 */
	TArray<FString> ModuleSteps;
};

/** Text compiled in place of a file's. */
struct FVerseCodeModelSourceOverride
{
	/** The file's path as the compile knows it: one of the snippets, or a file of a project package. */
	FString Path;

	FString Text;
};

/** What a local compiler compiles: the project's packages, snippets beside them, and files whose text is replaced. */
struct FVerseCodeModelBuildInputs
{
	EVerseCodeModelPackageMode PackageMode = EVerseCodeModelPackageMode::CompileFromSource;

	/** Where the snippets live: every snippet compiles in one package at this Verse path, which depends on every project package. */
	FString VersePath = TEXT("/localhost");

	EVerseScope::Type VerseScope = EVerseScope::InternalUser;

	/** Source added to the project's, as text. */
	TArray<FVerseCodeModelSourceSnippet> Snippets;

	/** Text compiled in place of a project file's. */
	TArray<FVerseCodeModelSourceOverride> Overrides;

	/**
	 * NamedNativePackagesWithSnippets only: Verse paths of native modules or definitions the program must hold beside
	 * those the snippets' text names, as "/Verse.org/SceneGraph" or "/Verse.org/SceneGraph/mesh_component".
	 */
	TArray<FString> NativeVersePaths;

	/**
	 * What the editor's Verse build knows of the project's packages, with which the compile loads the project from the
	 * .vproject on the thread that builds instead of assembling it. Unset, the compile assembles its own. Read by the
	 * modes that compile the project's source only.
	 */
	TSharedPtr<FVerseCodeModelProjectSource> ProjectSource;
};
