// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMiscDefines.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;

/**
 * What the code model broadcasts: program and model changes, and edits and saves of classes.
 *
 * Reached through FVerseCodeModel::Event().
 */
class FVerseCodeModelEvent
{
public:
	UE_NONCOPYABLE(FVerseCodeModelEvent);

	UE_API FSimpleMulticastDelegate& OnModelChanged();

	/**
	 * Raised each time the model takes in a build result, failed builds included, before the open classes are refreshed
	 * from it: whatever a listener cached from the previous program has to be dropped here. OnModelChanged follows.
	 */
	UE_API FSimpleMulticastDelegate& OnProgramChanged();

	/**
	 * Raised as a Verse build starts, while the model still reads the program the build replaces: what the build should
	 * find in the model is declared here, read from that program or, before the first build, from the native packages.
	 * The one hook for that: it covers every build, which the editor's BuildScripts events do not, and nothing is read
	 * from the model once the build is under way.
	 */
	UE_API FSimpleMulticastDelegate& OnBuildStarting();

	UE_API TMulticastDelegate<void(const UE::Core::FVersePath&)>& OnClassSaved();

	/** Raised with a module's path when a save wrote its modified members: FVerseCodeModel::Save, or a save of a class whose file declares some. */
	UE_API TMulticastDelegate<void(const UE::Core::FVersePath&)>& OnModuleSaved();

	/**
	 * Raised with the path of a class or of a module when an action changed it. A module's path stands for the module's
	 * own data members and functions: its classes are announced with their own paths, and so are the modules under it.
	 * Raised by the edit scope the action was made in, once per path as it closes, by undo and redo, and by the model for
	 * the edits of its own to a class (added, removed, restored, renamed). The model raises it for no edit of its own to
	 * a module: adding or removing one raises nothing.
	 */
	UE_API TMulticastDelegate<void(const UE::Core::FVersePath&)>& OnModelEdited();

	UE_API TMulticastDelegate<void(const UE::Core::FVersePath&)>& OnClassAboutToChange();

	/**
	 * Raised by FVerseCodeModel::RenameClass with the path the class had and the one it has now, before OnModelEdited
	 * for the new path: what a listener keyed by the old path has to move, as an open transaction scope does.
	 */
	UE_API TMulticastDelegate<void(const UE::Core::FVersePath&, const UE::Core::FVersePath&)>& OnClassRenamed();

	/** Raises OnModelEdited, or, while it is held, keeps the path for whoever releases it. */
	UE_API void NotifyModelEdited(const UE::Core::FVersePath& VersePath);

	/**
	 * Holds OnModelEdited back, the model's own included, until the matching ReleaseModelEdited: what an edit scope does
	 * for the length of one user action, so that listeners hear of each path once, when the action is over.
	 */
	UE_API void HoldModelEdited();

	/**
	 * Ends a HoldModelEdited. The last one to end hands back the paths held, each once, in the order first held,
	 * without raising anything: the caller announces what it decides. An inner one hands back nothing.
	 */
	[[nodiscard]] UE_API TArray<UE::Core::FVersePath> ReleaseModelEdited();

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelEvent(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	FVerseCodeModel& CodeModel;
};

#undef UE_API
