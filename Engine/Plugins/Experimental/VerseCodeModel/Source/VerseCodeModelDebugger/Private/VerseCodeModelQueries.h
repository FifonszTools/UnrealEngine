// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"

class FVerseCodeModel;
class FVerseCodeModelListing;
class FVerseCodeModelScope;
class FVerseCodeModelVerseModule;

namespace UE::VerseCodeModelDebugger
{

/** How many of the classes and modules a save of the class or the module at VersePath writes are modified in the model: it, or one saved along with it. */
int32 CountUnsavedScopes(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/** Whether a save of the class or the module at VersePath has anything to write: edits the model holds that no build has seen, on disk or not. */
bool HasUnsavedChanges(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/** Whether saving the class at VersePath would change its file: edits the model holds that are not on disk yet. */
bool HasUnwrittenChanges(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/** The module at RootVersePath and every module under it, as the model has them. Makes the model hold each; extracts no class. */
void GatherModuleVersePaths(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths);

/** The class or the module at VersePath, by its kind; null for anything else. */
TSharedPtr<FVerseCodeModelScope> FindScope(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/** FindScope that asks only for a class the model already holds, never extracting one. */
TSharedPtr<FVerseCodeModelScope> FindHeldScope(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/** Whether the members of the class or the module at VersePath may be edited: its source can be written. */
bool IsScopeEditable(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/**
 * The module that holds VersePath as one of its own data members or functions; empty when VersePath is anything else.
 * Not by the kind of the path alone: a parametric class has the kind of a function.
 */
UE::Core::FVersePath FindModuleOfMember(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/** VersePath when it names a module, else the nearest module above it; empty when there is none. */
UE::Core::FVersePath FindEnclosingModuleVersePath(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

/** Whether VersePath is RootVersePath or under it, by whole path steps. */
bool IsVersePathAtOrUnder(const UE::Core::FVersePath& VersePath, const UE::Core::FVersePath& RootVersePath);

/**
 * The files Module is spread over, as far as the model tells without extracting a class: those of its own members and
 * of its direct classes, then those its next save writes, which is where a file not made yet comes from. A file that
 * holds nothing of the module but a submodule is not among them.
 */
void GatherModuleFilePaths(const FVerseCodeModel& CodeModel, const FVerseCodeModelVerseModule& Module, TArray<FString>& OutFilePaths);

/**
 * GatherModuleFilePaths for the module at RootVersePath and every module under it: the whole of the module's source,
 * wherever a submodule is declared, in a file of its parent or in a folder. Makes the model hold each of those modules.
 */
void GatherModuleFilePathsWithSubmodules(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& RootVersePath, TArray<FString>& OutFilePaths);

/** A word for Kind, for a list that mixes kinds. */
FText GetVersePathKindText(EVersePathKind Kind);

/** Where the read of Listing is, as "4,096 / 1,000,000 paths read"; empty when it reads nothing. */
FText GetListingProgressText(const FVerseCodeModelListing& Listing);

/** The read of Listing as a fraction, for a progress bar; unset, which a bar shows as a marquee, while it has no total or sorts. */
TOptional<float> GetListingProgressFraction(const FVerseCodeModelListing& Listing);

} // namespace UE::VerseCodeModelDebugger
