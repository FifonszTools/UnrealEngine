// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "Types/VerseCodeModelListingRequest.h"
#include "Types/VerseCodeModelPath.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;
class FVerseCodeModelListings;
struct FVerseCodeModelClassHeader;

/** Whether a listing's rows are those it was asked for. */
enum class EVerseCodeModelListingState : uint8
{
	/** The rows asked for are still being read: the rows are those of the read before, or none. */
	Reading,

	/** The first rows asked for are there and stay where they are; the rest are being added behind them. See FVerseCodeModelListingRequest::FirstRowNum. */
	ReadingMore,

	Ready,
};

/** How far a listing's read is, in paths looked at: more than the rows it will have, most paths being filtered out. */
struct FVerseCodeModelListingProgress
{
	int32 ReadNum = 0;

	/** Zero when nothing is being read, and until the read knows what it has to look at. */
	int32 TotalNum = 0;
};

/**
 * A list of definitions that fills in over frames and follows the model: it reads again when its request or its row
 * filter changes, when an edit of the model may change its rows and when a build ends. With the listing cache on, an
 * edit inside a class or a module leaves a listing with no row filter and no subtype bound as it is: its rows are
 * paths and kinds, which such an edit does not change. Nothing is read while a build runs.
 *
 * Made by FVerseCodeModelListings::Open and owned by the caller. One that outlives its model has no rows and is Ready.
 * Game thread only, its destruction included.
 */
class FVerseCodeModelListing
{
public:
	UE_NONCOPYABLE(FVerseCodeModelListing);

	UE_API ~FVerseCodeModelListing();

	/** Reads the rows again, unless InRequest equals the request the listing has. */
	UE_API void SetRequest(FVerseCodeModelListingRequest InRequest);

	/**
	 * A check each row has to pass, run on the game thread a slice at a time, after the request's own filters: what
	 * FVerseCodeModelValidation answers for one path, say. Setting it reads the rows again. It must not call the listing.
	 */
	UE_API void SetRowFilter(TFunction<bool(const UE::Core::FVersePath&)> InRowFilter);

	UE_API EVerseCodeModelListingState GetState() const;

	/**
	 * How far the read under way is, for a progress bar: OnChanged does not announce it, a caller asks each frame.
	 * It goes on while ReadingMore. ReadNum reaches TotalNum before the state is Ready, the rows being sorted after they are read. With the listing
	 * cache on it counts the index's read while the listing waits for it, then starts again for the listing's own pass
	 * over the index.
	 */
	UE_API FVerseCodeModelListingProgress GetProgress() const;

	/**
	 * Goes up each time the rows are replaced: a row index is good for one generation. Not when rows are added behind
	 * the ones there, as they are while ReadingMore.
	 */
	UE_API int32 GetGeneration() const;

	/** The rows there now: it grows while ReadingMore. */
	UE_API int32 Num() const;

	UE_API UE::Core::FVersePath GetVersePath(int32 RowIndex) const;

	/** Class, Interface, Struct or Module. */
	UE_API EVersePathKind GetVersePathKind(int32 RowIndex) const;

	/**
	 * The row's class as FVerseCodeModelQuery::GatherClassHeaders has it now. With an invalid VersePath when it has none:
	 * a module's row, and a class that went since the rows were read.
	 */
	UE_API FVerseCodeModelClassHeader GetClassHeader(int32 RowIndex) const;

	/** INDEX_NONE when no row is at VersePath. */
	UE_API int32 FindRow(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Raised after the rows changed and after the state changed, never from inside a call on the listing: once a frame
	 * at most while ReadingMore adds rows. A listener may destroy the listing.
	 */
	UE_API FSimpleMulticastDelegate& OnChanged();

private:
	friend class FVerseCodeModelListings;

	struct FImpl;

	FVerseCodeModelListing(FVerseCodeModelListings& InOwner, FVerseCodeModelListingRequest InRequest);

	TUniquePtr<FImpl> Impl;
};

/**
 * Lists of definitions for a UI to show: what would freeze the editor when read in one call on a large program.
 *
 * With the console variable vce.CodeModel.EnableListingCache off, each listing reads the program by itself each time its
 * rows are asked again, and nothing is kept between two reads. With it on, the first listing to need it has one index of
 * the program's modules and classes made, over frames, which every listing then filters, until the model changes. A
 * listing with a subtype bound reads by itself either way. The variable is read as each read starts. A worker thread
 * walks the index for a request, so a search costs the game thread only its row filter.
 *
 * Reached through FVerseCodeModel::Listings().
 */
class FVerseCodeModelListings
{
public:
	UE_NONCOPYABLE(FVerseCodeModelListings);

	~FVerseCodeModelListings();

	/** A new listing, Reading at once. It stops when the caller destroys it. */
	[[nodiscard]] UE_API TUniquePtr<FVerseCodeModelListing> Open(FVerseCodeModelListingRequest Request);

	/**
	 * Reads for the open listings until BudgetSeconds are spent, as the model does by itself each frame. For a caller
	 * with no frames to wait for, a test or a commandlet say. Each listing with rows to read advances by one step at
	 * least, whatever the budget.
	 */
	UE_API void Advance(double BudgetSeconds);

private:
	friend class FVerseCodeModel;

	friend class FVerseCodeModelListing;

	struct FIndexState;

	explicit FVerseCodeModelListings(FVerseCodeModel& InCodeModel);

	void Register(FVerseCodeModelListing& Listing);

	void Unregister(FVerseCodeModelListing& Listing);

	/** Leaves every open listing with no rows, Ready and with no model to read. Called as the model goes. */
	void DetachAll();

	/** Has every listing read again, and drops the index: what it holds is of a model that changed. */
	void RestartAll();

	/** Reads for the index until DeadlineSeconds, as FPlatformTime::Seconds counts, and one step at least. */
	void AdvanceIndex(double DeadlineSeconds);

	/** How far the index's read is; zeroes when it is not being read. */
	FVerseCodeModelListingProgress GetIndexProgress() const;

	void HandleModelEdited(const UE::Core::FVersePath& VersePath);

	bool Tick(float DeltaSeconds);

	/** Starts listening to the model and ticking with the first open listing, and stops with the last. */
	void UpdateSubscriptions();

	FVerseCodeModel& CodeModel;

	TArray<FVerseCodeModelListing*> Listings;

	/** The listing the next Advance starts with, so that the budget is not always spent on the same one. */
	int32 FirstListingIndex = 0;

	/** Whether the last Advance found a build running: the listings read again once it is over. */
	bool bHeldForBuild = false;

	FTSTicker::FDelegateHandle TickerHandle;

	FDelegateHandle ModelChangedHandle;

	FDelegateHandle ModelEditedHandle;

	FDelegateHandle BuildStartingHandle;

	TUniquePtr<FIndexState> IndexState;
};

#undef UE_API
