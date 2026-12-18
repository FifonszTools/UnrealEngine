// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelProjectSource.h"
#include "Compiler/VerseCodeModelVerseProject.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "ISolarisModule.h"
#include "Misc/Optional.h"
#include "SolBuildDiagnostic.h"
#include "Templates/SharedPointer.h"

class ISolIdeSourceProject;
struct FVerseCodeModelSourceProjectMemory;

namespace uLang
{
class CSourceProject;
}

struct FVerseCodeModelProjectSource::FState
{
	/**
	 * Set when taken from the editor's Verse build: the source of its packages, which a compile that loads the .vproject
	 * compiles in place of the digests the file gives for the packages it does not show. Immutable once made. Unset, the
	 * compiles assemble their project on the game thread.
	 */
	TSharedPtr<const UE::VerseCodeModel::FPackageSources> PackageSources;

};

namespace UE::VerseCodeModel
{

struct FProjectSourceAccess
{
	/** A project source with no package sources: each compile over it assembles its project, on the game thread. */
	static TSharedRef<FVerseCodeModelProjectSource> Make();

	/**
	 * A project source taken from EditorProject, the project the editor's Verse build ran over: where each of its packages
	 * has its source, as plain values, so that the compiles over it load the .vproject and compile from source the
	 * packages the build marked external, as they do over a project assembled for them. Nothing of EditorProject is
	 * held.
	 */
	static TSharedRef<FVerseCodeModelProjectSource> MakeFromEditorBuild(const ISolIdeSourceProject& EditorProject);

	static FVerseCodeModelProjectSource::FState& GetState(FVerseCodeModelProjectSource& ProjectSource);
};

/**
 * Counts Project's files and the text it holds for them, for the memory report. The text of a file the project only
 * has a path to is not read.
 */
FVerseCodeModelSourceProjectMemory MeasureSourceProject(const uLang::CSourceProject& Project);

/** The same for the package sources a project source holds: its packages, and the files and text of those in memory. */
FVerseCodeModelSourceProjectMemory MeasurePackageSources(const FPackageSources& PackageSources);

} // namespace UE::VerseCodeModel
