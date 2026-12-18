// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "IO/PackageId.h"
#include "Misc/Optional.h"

#define UE_API VERSEIOSTOREGRAPH_API

class UVerseClass;

namespace UE::Verse::IoStore
{

/**
 * The reference graph nodes that stand for a cooked asset's reference to a Verse class, by the IDs that the graph of
 * the class's project gives them (FReferenceId::CalculateReferenceOnlyPackageId).
 */
struct FVerseClassReferenceIds
{
	/** The class's own node. A class is never package-private, so its project's graph always has that node. */
	FPackageId ClassId;

	/** The class's member functions that its node does not link (FindUnlinkedClassMembers). */
	TArray<FPackageId> UnlinkedMemberIds;

	/** False if the class's Verse package was not compiled from source in this process: its members are then unknown. */
	bool bMembersKnown = false;
};

/**
 * The FVerseClassReferenceIds of each of Classes, in the same order; unset for a class whose UPackage is not a Verse
 * package's.  Walks each Verse package's asset-usage graph once, however many of its classes are asked for.
 *
 * A class's path is derived as FCompiledPackageRegistry::FindClassNode derives it, which GetDefinitionPath in
 * VerseAssetUsageInjection.cpp is documented to match.
 */
UE_API TArray<TOptional<FVerseClassReferenceIds>> GetVerseClassReferenceIds(TConstArrayView<const UVerseClass*> Classes);

} // namespace UE::Verse::IoStore

#undef UE_API

#endif // WITH_EDITOR
