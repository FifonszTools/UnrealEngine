// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CollectionManagerTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "DataStorage/Handles.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"

class ICollectionContainer;

namespace UE::Editor::ContentBrowser
{
	class IContentSource;
}

/** The Content Browser collections in the views of the content sources. The content source reads and writes its items in a collection */
namespace TedsContentBrowser::Private::Collections
{
	/** Returns the given collection, then, with the given recursion mode of the children, its child collections at every level */
	TArray<FCollectionNameType> GetListedCollections(const FCollectionRef& Collection, ECollectionRecursionFlags::Flags RecursionMode);

	/**
	 * Returns the rows of the items of the given content source in the static collection, each row once. With the given recursion mode
	 * of the children, also returns the rows of the child collections at every level
	 */
	TArray<UE::Editor::DataStorage::RowHandle> GetRows(
		const UE::Editor::ContentBrowser::IContentSource& ContentSource,
		const FCollectionRef& Collection,
		ECollectionRecursionFlags::Flags RecursionMode);

	/** Returns the collections of the given container which the collection list of the Content Browser shows, sorted by name */
	TArray<FCollectionNameType> GetShownCollections(const ICollectionContainer& Container);

	/** Returns true if the given collection is the given parent collection, or a child collection of it at any level */
	bool IsSelfOrChild(const FCollectionRef& ParentCollection, const ICollectionContainer& Container, const FCollectionNameType& Collection);

	/** The revision control state of a collection, as the collection list of the Content Browser shows it */
	enum class EStatus : uint8
	{
		UpToDate,
		OutOfDate,
		CheckedOutByAnotherUser,
		Conflicted,
		MissingSourceControl,
		HasLocalChanges,
	};

	/** Returns the revision control state of the collection */
	EStatus GetStatus(const FCollectionRef& Collection);

	/** Asks the revision control provider for the state of the files of the given collections */
	void QueueStatusUpdate(TConstArrayView<FCollectionRef> Collections);

	/** Returns the warning of the given status, as the collection list of the Content Browser shows it, or an empty text for UpToDate */
	FText GetStatusWarning(EStatus Status);

	/** Returns the color of the collection, or the default color of the collections of the Content Browser */
	FLinearColor GetColor(const FCollectionRef& Collection);
}
