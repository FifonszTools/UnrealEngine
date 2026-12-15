// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsFeatureOrchestratorSpaceModel.h"

#include "Misc/Guid.h"
#include "Styling/AppStyle.h"
#include "Widgets/FeatureSpaceLayout.h"

#define LOCTEXT_NAMESPACE "FeatureSpaceModel"

DEFINE_LOG_CATEGORY_STATIC(LogFeatureSpaceModel, Log, All);

namespace UE::Editor::DataStorage::FeatureOrchestrator
{

FText GetLocationDisplayName(EFeatureSpaceLocation Location)
{
	switch (Location)
	{
	case EFeatureSpaceLocation::BuiltIn:
		return LOCTEXT("BuiltInLocation_Name", "Built-in");
	case EFeatureSpaceLocation::User:
		return LOCTEXT("UserLocation_Name", "User");
	case EFeatureSpaceLocation::ProjectLocal:
		return LOCTEXT("ProjectLocalLocation_Name", "Project (Local)");
	case EFeatureSpaceLocation::ProjectShared:
		return LOCTEXT("ProjectSharedLocation_Name", "Project (Shared)");
	}
	return FText::GetEmpty();
}

FText GetLocationTooltip(EFeatureSpaceLocation Location)
{
	switch (Location)
	{
	case EFeatureSpaceLocation::BuiltIn:
		return LOCTEXT("BuiltInLocation_Tooltip", "A default provided by your tools.");
	case EFeatureSpaceLocation::User:
		return LOCTEXT("UserLocation_Tooltip", "Saved on your machine and available across multiple projects.");
	case EFeatureSpaceLocation::ProjectLocal:
		return LOCTEXT("ProjectLocalLocation_Tooltip", "Saved on your machine for this project.");
	case EFeatureSpaceLocation::ProjectShared:
		return LOCTEXT("ProjectSharedLocation_Tooltip", "Shared for all users of this project.");
	}
	return FText::GetEmpty();
}

bool FFeatureSpaceSummary::operator==(const FFeatureSpaceSummary& Other) const
{
	return Ref == Other.Ref
		&& bAvailable == Other.bAvailable
		&& bCustomized == Other.bCustomized
		&& bBaseMissing == Other.bBaseMissing
		&& bModified == Other.bModified
		&& bPinned == Other.bPinned
		&& Icon == Other.Icon
		&& DisplayName.ToString() == Other.DisplayName.ToString()
		&& ToolTip.ToString() == Other.ToolTip.ToString()
		&& BasedOnName.ToString() == Other.BasedOnName.ToString()
		&& Capabilities == Other.Capabilities;
}
bool FFeatureSpaceCapabilities::operator==(const FFeatureSpaceCapabilities& Other) const
{
	return bCanSave == Other.bCanSave
		&& SaveLocation == Other.SaveLocation
		&& bCanSaveAs == Other.bCanSaveAs
		&& bCanRevert == Other.bCanRevert
		&& bCanReset == Other.bCanReset
		&& ResetToName.ToString() == Other.ResetToName.ToString()
		&& bCanRenameAndDelete == Other.bCanRenameAndDelete
		&& bCanMoveAndCopy == Other.bCanMoveAndCopy
		&& bCanChangeIcon == Other.bCanChangeIcon;
}

namespace SpaceSegments
{

FFeatureSpaceRef GetPinRef(const FFeatureSpaceSummary& Space)
{
	if (Space.Ref.Location == EFeatureSpaceLocation::BuiltIn || Space.bCustomized)
	{
		return FFeatureSpaceRef{ .SpaceId = Space.Ref.SpaceId, .Location = EFeatureSpaceLocation::BuiltIn };
	}
	return Space.Ref;
}

TArray<FFeatureSpaceSummary> ResolvePins(const TArray<FFeatureSpaceSummary>& Listed, const TArray<FFeatureSpaceRef>& Pins)
{
	TArray<FFeatureSpaceSummary> Pinned;
	for (const FFeatureSpaceRef& Pin : Pins)
	{
		const FFeatureSpaceSummary* Space = Listed.FindByPredicate([&Pin](const FFeatureSpaceSummary& Candidate) { return Candidate.bAvailable && GetPinRef(Candidate) == Pin; });
		if (Space && !Pinned.ContainsByPredicate([Space](const FFeatureSpaceSummary& Other) { return Other.Ref == Space->Ref; }))
		{
			Pinned.Add(*Space);
		}
	}
	return Pinned;
}

TArray<FFeatureSpaceSummary> MakeSegments(const TArray<FFeatureSpaceSummary>& Listed, const TArray<FFeatureSpaceRef>& Pins, const FFeatureSpaceRef& Active, int32 Slots)
{
	Slots = FMath::Max(Slots, 1);
	const auto Contains = [](const TArray<FFeatureSpaceSummary>& Spaces, const FFeatureSpaceRef& Ref)
	{
		return Spaces.ContainsByPredicate([&Ref](const FFeatureSpaceSummary& Space) { return Space.Ref == Ref; });
	};

	// The pins take the first slots, and the listed spaces fill the rest, so pinning one space never shrinks the bar.
	TArray<FFeatureSpaceSummary> Segments = ResolvePins(Listed, Pins);
	if (Segments.Num() > Slots)
	{
		Segments.SetNum(Slots);
	}
	for (const FFeatureSpaceSummary& Space : Listed)
	{
		if (Segments.Num() >= Slots)
		{
			break;
		}
		if (Space.bAvailable && !Contains(Segments, Space.Ref))
		{
			Segments.Add(Space);
		}
	}

	// The active space is always one click away: in the last slot, for as long as it is active. Nothing is saved.
	const FFeatureSpaceSummary* ActiveSpace = Active.IsSet()
		? Listed.FindByPredicate([&Active](const FFeatureSpaceSummary& Space) { return Space.Ref == Active; })
		: nullptr;
	if (ActiveSpace && ActiveSpace->bAvailable && !Contains(Segments, Active))
	{
		if (Segments.Num() < Slots)
		{
			Segments.Add(*ActiveSpace);
		}
		else
		{
			Segments.Last() = *ActiveSpace;
		}
	}
	return Segments;
}

}

/**
 * The rules of the spaces, as functions of the spaces registered. The model's computed signals and its operations both go
 * by them, so each rule is in one place.
 */
namespace SpaceModelPrivate
{
	using FSpaces = FFeatureSpaceModel::FSpaces;
	using FSpacePtr = TSharedPtr<const FFeatureSpaceDefinition>;

	/** Which customization of a built-in is preferred when several locations keep one: the lowest. */
	int32 GetCustomizationRank(EFeatureSpaceLocation Location)
	{
		switch (Location)
		{
		case EFeatureSpaceLocation::ProjectLocal:
			return 0;
		case EFeatureSpaceLocation::User:
			return 1;
		case EFeatureSpaceLocation::ProjectShared:
			return 2;
		default:
			return 3;
		}
	}

	FName MakeSpaceId()
	{
		return FName(*FString::Printf(TEXT("Space.%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	}

	FSpacePtr FindSpace(const FSpaces& Spaces, const FFeatureSpaceRef& Ref)
	{
		if (Ref.IsSet())
		{
			for (const TSharedRef<const FFeatureSpaceDefinition>& Space : Spaces)
			{
				if (Space->GetRef() == Ref)
				{
					return Space;
				}
			}
		}
		return nullptr;
	}

	FSpacePtr FindBuiltIn(const FSpaces& Spaces, FName SpaceId)
	{
		return FindSpace(Spaces, FFeatureSpaceRef{ .SpaceId = SpaceId, .Location = EFeatureSpaceLocation::BuiltIn });
	}

	/** The customization of a built-in in use: the one of the preferred location, if any location keeps one. */
	FSpacePtr FindCustomization(const FSpaces& Spaces, FName BuiltInId)
	{
		FSpacePtr Preferred;
		for (const TSharedRef<const FFeatureSpaceDefinition>& Space : Spaces)
		{
			if (Space->SpaceId == BuiltInId
				&& Space->Location != EFeatureSpaceLocation::BuiltIn
				&& (!Preferred || GetCustomizationRank(Space->Location) < GetCustomizationRank(Preferred->Location)))
			{
				Preferred = Space;
			}
		}
		return Preferred;
	}

	bool IsCustomizationInUse(const FSpaces& Spaces, const FFeatureSpaceDefinition& Space)
	{
		return Space.Location != EFeatureSpaceLocation::BuiltIn && FindBuiltIn(Spaces, Space.SpaceId) && FindCustomization(Spaces, Space.SpaceId).Get() == &Space;
	}

	/** Whether a picker lists it: all but the built-ins that are customized. */
	bool IsListed(const FSpaces& Spaces, const FFeatureSpaceDefinition& Space)
	{
		return Space.Location != EFeatureSpaceLocation::BuiltIn || !FindCustomization(Spaces, Space.SpaceId);
	}

	/** The space, if it is one a picker lists: what the operations act on. */
	FSpacePtr FindListed(const FSpaces& Spaces, const FFeatureSpaceRef& Ref)
	{
		const FSpacePtr Space = FindSpace(Spaces, Ref);
		return Space && IsListed(Spaces, *Space) ? Space : nullptr;
	}

	/** What an ID stands for: a built-in's customization in its place, else the first space with the ID. */
	FSpacePtr ResolveSpaceId(const FSpaces& Spaces, FName SpaceId)
	{
		if (const FSpacePtr BuiltIn = FindBuiltIn(Spaces, SpaceId))
		{
			const FSpacePtr Customization = FindCustomization(Spaces, SpaceId);
			return Customization ? Customization : BuiltIn;
		}

		for (const TSharedRef<const FFeatureSpaceDefinition>& Space : Spaces)
		{
			if (Space->SpaceId == SpaceId)
			{
				return Space;
			}
		}
		return nullptr;
	}

	/** What the space came from: a customization's built-in, or what its BasedOn stands for. */
	FSpacePtr FindBase(const FSpaces& Spaces, const FFeatureSpaceDefinition& Space)
	{
		if (Space.Location == EFeatureSpaceLocation::BuiltIn)
		{
			return nullptr;
		}

		// A customization, whether in use or not, came from its built-in.
		if (const FSpacePtr BuiltIn = FindBuiltIn(Spaces, Space.SpaceId))
		{
			return BuiltIn;
		}

		const FSpacePtr Base = Space.BasedOn.IsNone() ? nullptr : ResolveSpaceId(Spaces, Space.BasedOn);
		return Base.Get() != &Space ? Base : nullptr;
	}

	/** What the space is shown as: a customization in use as its built-in, anything else as itself. */
	TSharedRef<const FFeatureSpaceDefinition> GetShownAs(const FSpaces& Spaces, const TSharedRef<const FFeatureSpaceDefinition>& Space)
	{
		if (IsCustomizationInUse(Spaces, *Space))
		{
			return FindBuiltIn(Spaces, Space->SpaceId).ToSharedRef();
		}
		return Space;
	}

	/** The spaces a picker lists: the built-ins, with their customizations in their place, then the rest. */
	FSpaces GetListed(const FSpaces& Spaces)
	{
		FSpaces Listed;
		Listed.Reserve(Spaces.Num());

		for (const TSharedRef<const FFeatureSpaceDefinition>& Space : Spaces)
		{
			if (Space->Location == EFeatureSpaceLocation::BuiltIn)
			{
				const FSpacePtr Customization = FindCustomization(Spaces, Space->SpaceId);
				Listed.Add(Customization ? Customization.ToSharedRef() : Space);
			}
		}

		for (const TSharedRef<const FFeatureSpaceDefinition>& Space : Spaces)
		{
			if (Space->Location != EFeatureSpaceLocation::BuiltIn && !IsCustomizationInUse(Spaces, *Space))
			{
				Listed.Add(Space);
			}
		}
		return Listed;
	}

	/** Whether the user arranged the space's tabs differently from its layout. */
	bool IsModified(const FFeatureSpaceDefinition& Space, const FFeatureSpaceModel::FArrangements& Arrangements)
	{
		const TSharedPtr<FTabManager::FLayout> Arrangement = Arrangements.FindRef(Space.GetRef());
		return Arrangement.IsValid() && (!Space.Layout.IsValid() || Arrangement->ToString() != Space.Layout->ToString());
	}

	/** What can be done to a listed space. */
	FFeatureSpaceCapabilities MakeCapabilities(const FSpaces& Spaces, const TSharedRef<const FFeatureSpaceDefinition>& Space, const FFeatureSpaceModel::FArrangements& Arrangements, bool bHasStore)
	{
		const bool bBuiltIn = Space->Location == EFeatureSpaceLocation::BuiltIn;
		const bool bCustomization = IsCustomizationInUse(Spaces, *Space);
		const bool bModified = IsModified(*Space, Arrangements);
		const FSpacePtr Base = FindBase(Spaces, *Space);

		FFeatureSpaceCapabilities Capabilities;
		// A built-in that can't be customized has nothing a save over it could keep.
		Capabilities.bCanSave = bHasStore && bModified && (!bBuiltIn || Space->bCanCustomize);
		Capabilities.SaveLocation = bBuiltIn ? EFeatureSpaceLocation::User : Space->Location;
		Capabilities.bCanSaveAs = bHasStore;
		Capabilities.bCanRevert = bModified;
		Capabilities.bCanReset = bHasStore && Base.IsValid();
		Capabilities.ResetToName = bCustomization
			? GetLocationDisplayName(EFeatureSpaceLocation::BuiltIn)
			: (Base.IsValid() ? GetShownAs(Spaces, Base.ToSharedRef())->DisplayName : FText::GetEmpty());
		Capabilities.bCanRenameAndDelete = bHasStore && !bBuiltIn && !bCustomization;
		Capabilities.bCanMoveAndCopy = bHasStore && !bBuiltIn;
		// A customization is shown with its built-in's icon, so an icon of its own would never be seen.
		Capabilities.bCanChangeIcon = bHasStore && !bBuiltIn && !bCustomization;
		return Capabilities;
	}

	/**
	 * The icon a space is shown with: its own, or, without one, that of what it came from, following what each came from in
	 * turn. A customization's is its built-in's. Spaces saved before they kept their icon get one that way.
	 */
	FSlateIcon GetShownIcon(const FSpaces& Spaces, const TSharedRef<const FFeatureSpaceDefinition>& Space)
	{
		FSpacePtr Current = Space;
		for (int32 Steps = 0; Current && Steps <= Spaces.Num(); ++Steps)
		{
			const TSharedRef<const FFeatureSpaceDefinition> ShownAs = GetShownAs(Spaces, Current.ToSharedRef());
			if (ShownAs->Icon.IsSet())
			{
				return ShownAs->Icon;
			}
			if (Current->Icon.IsSet())
			{
				return Current->Icon;
			}
			Current = FindBase(Spaces, *Current);
		}
		return FSlateIcon(FAppStyle::GetAppStyleSetName(), "MainFrame.LoadLayout");
	}

	FFeatureSpaceSummary MakeSummary(const FSpaces& Spaces, const TSharedRef<const FFeatureSpaceDefinition>& Space, const TSet<FName>& RegisteredTabIds, const FFeatureSpaceModel::FArrangements& Arrangements, bool bHasStore)
	{
		const TSharedRef<const FFeatureSpaceDefinition> ShownAs = GetShownAs(Spaces, Space);
		const bool bCustomized = ShownAs != Space;
		const FSpacePtr Base = bCustomized ? nullptr : FindBase(Spaces, *Space);

		return FFeatureSpaceSummary
		{
			.Ref = Space->GetRef(),
			.DisplayName = ShownAs->DisplayName,
			.ToolTip = ShownAs->ToolTip,
			.Icon = GetShownIcon(Spaces, Space),
			.bAvailable = SpaceLayout::IsAvailable(*Space, RegisteredTabIds),
			.bCustomized = bCustomized,
			.BasedOnName = Base.IsValid() ? GetShownAs(Spaces, Base.ToSharedRef())->DisplayName : (bCustomized || Space->BasedOn.IsNone() ? FText::GetEmpty() : FText::FromName(Space->BasedOn)),
			.bBaseMissing = !bCustomized && !Base.IsValid() && !Space->BasedOn.IsNone(),
			.bModified = IsModified(*Space, Arrangements),
			.Capabilities = MakeCapabilities(Spaces, Space, Arrangements, bHasStore),
		};
	}
}

FFeatureSpaceModel::FFeatureSpaceModel(
	const UE::Signals::TSignal<TSet<FName>>::FPtr& InRegisteredTabIds,
	const UE::Signals::TWritableSignal<FPins>::FPtr& InPinnedSpaces,
	const UE::Signals::TSignal<int32>::FPtr& InSegmentSlots)
	: Spaces(MakeShared<UE::Signals::TWritableSignal<FSpaces>>())
	, ActiveSpace(MakeShared<UE::Signals::TWritableSignal<FFeatureSpaceRef>>())
	, Arrangements(MakeShared<UE::Signals::TWritableSignal<FArrangements>>())
	, Store(MakeShared<UE::Signals::TWritableSignal<TSharedPtr<IFeatureSpaceStore>>>())
	, RegisteredTabIds(InRegisteredTabIds)
	, PinnedSpaces(InPinnedSpaces)
	, SegmentSlots(InSegmentSlots)
{
	using namespace UE::Signals;
	using namespace SpaceModelPrivate;

	if (!RegisteredTabIds.IsValid())
	{
		RegisteredTabIds = MakeShared<TWritableSignal<TSet<FName>>>();
	}
	if (!PinnedSpaces.IsValid())
	{
		PinnedSpaces = MakeShared<TWritableSignal<FPins>>();
	}
	if (!SegmentSlots.IsValid())
	{
		SegmentSlots = MakeShared<TWritableSignal<int32>>(SpaceSegments::DefaultSlots);
	}

	// The computed signals hold the data signals rather than the model, so they can outlive it in whatever is bound to them.
	// Each depends on the signals it reads, and is computed again, when next read, after one of them changes.

	ActiveDefinition = ComputedLambda([Spaces = Spaces, ActiveSpace = ActiveSpace]() -> TSharedPtr<const FFeatureSpaceDefinition>
	{
		return FindSpace(Spaces->Get(), ActiveSpace->Get());
	});

	ListedSpaces = ComputedLambda([Spaces = Spaces, Arrangements = Arrangements, RegisteredTabIds = RegisteredTabIds, Store = Store, PinnedSpaces = PinnedSpaces]() -> TArray<FFeatureSpaceSummary>
	{
		const FSpaces& AllSpaces = Spaces->Get();
		const FArrangements& AllArrangements = Arrangements->Get();
		const TSet<FName>& TabIds = RegisteredTabIds->Get();
		const bool bHasStore = Store->Get().IsValid();
		const FPins& Pins = PinnedSpaces->Get();

		TArray<FFeatureSpaceSummary> Summaries;
		for (const TSharedRef<const FFeatureSpaceDefinition>& Space : GetListed(AllSpaces))
		{
			FFeatureSpaceSummary& Summary = Summaries.Add_GetRef(MakeSummary(AllSpaces, Space, TabIds, AllArrangements, bHasStore));
			Summary.bPinned = Pins.Contains(SpaceSegments::GetPinRef(Summary));
		}
		return Summaries;
	});

	ActiveSummary = ComputedLambda([ListedSpaces = ListedSpaces, ActiveSpace = ActiveSpace]() -> FFeatureSpaceSummary
	{
		const FFeatureSpaceRef ActiveRef = ActiveSpace->Get();
		const FFeatureSpaceSummary* Found = ListedSpaces->Get().FindByPredicate([&ActiveRef](const FFeatureSpaceSummary& Summary) { return Summary.Ref == ActiveRef; });
		return Found && ActiveRef.IsSet() ? *Found : FFeatureSpaceSummary();
	});

	PinnedListedSpaces = ComputedLambda([ListedSpaces = ListedSpaces, PinnedSpaces = PinnedSpaces]() -> TArray<FFeatureSpaceSummary>
	{
		return SpaceSegments::ResolvePins(ListedSpaces->Get(), PinnedSpaces->Get());
	});

	SegmentSpaces = ComputedLambda([ListedSpaces = ListedSpaces, PinnedSpaces = PinnedSpaces, ActiveSpace = ActiveSpace, SegmentSlots = SegmentSlots]() -> TArray<FFeatureSpaceSummary>
	{
		return SpaceSegments::MakeSegments(ListedSpaces->Get(), PinnedSpaces->Get(), ActiveSpace->Get(), SegmentSlots->Get());
	});

	BestAvailableSpace = ComputedLambda([Spaces = Spaces, RegisteredTabIds = RegisteredTabIds]() -> FFeatureSpaceRef
	{
		const FSpaces& AllSpaces = Spaces->Get();
		const TSet<FName>& TabIds = RegisteredTabIds->Get();

		// Built-ins first, with their customizations in their place. The user's other spaces only start when none is available.
		const FSpaces Listed = GetListed(AllSpaces);
		for (const bool bBuiltInsOnly : { true, false })
		{
			FSpacePtr Best;
			for (const TSharedRef<const FFeatureSpaceDefinition>& Space : Listed)
			{
				const bool bStandsForBuiltIn = Space->Location == EFeatureSpaceLocation::BuiltIn || IsCustomizationInUse(AllSpaces, *Space);
				if (bStandsForBuiltIn == bBuiltInsOnly
					&& (!Best || GetShownAs(AllSpaces, Space)->Priority > GetShownAs(AllSpaces, Best.ToSharedRef())->Priority)
					&& SpaceLayout::IsAvailable(*Space, TabIds))
				{
					Best = Space;
				}
			}
			if (Best)
			{
				return Best->GetRef();
			}
		}
		return FFeatureSpaceRef();
	});

	LayoutToApply = ComputedLambda([ActiveDefinition = ActiveDefinition, Arrangements = Arrangements, RegisteredTabIds = RegisteredTabIds]() -> TSharedPtr<FTabManager::FLayout>
	{
		// All read first, so the signal depends on every one of them whichever way it goes.
		const TSharedPtr<const FFeatureSpaceDefinition> Active = ActiveDefinition->Get();
		const FArrangements& AllArrangements = Arrangements->Get();
		const TSet<FName>& TabIds = RegisteredTabIds->Get();

		if (!Active.IsValid())
		{
			return nullptr;
		}

		FFeatureSpaceDefinition ToApply = *Active;
		if (const TSharedPtr<FTabManager::FLayout> Arrangement = AllArrangements.FindRef(Active->GetRef()))
		{
			ToApply.Layout = Arrangement;
		}
		return SpaceLayout::MakeAppliedLayout(ToApply, TabIds);
	});
}

// Data
//
// A signal announces a change whenever it is set, so each is only set when its value changes. A signal's value can't be
// changed in place either: the containers are changed through a copy, which then replaces them.

void FFeatureSpaceModel::ModifySpaces(TFunctionRef<void(FSpaces&)> Modify)
{
	FSpaces NewSpaces = Spaces->Get();
	Modify(NewSpaces);
	Spaces->Set(MoveTemp(NewSpaces));
}

void FFeatureSpaceModel::SetActiveSpace(const FFeatureSpaceRef& Ref)
{
	if (!(ActiveSpace->Get() == Ref))
	{
		ActiveSpace->Set(Ref);
	}
}

void FFeatureSpaceModel::SetArrangement(const FFeatureSpaceRef& Ref, const TSharedRef<FTabManager::FLayout>& Layout)
{
	FArrangements NewArrangements = Arrangements->Get();
	NewArrangements.Add(Ref, Layout);
	Arrangements->Set(MoveTemp(NewArrangements));
}

void FFeatureSpaceModel::RemoveArrangement(const FFeatureSpaceRef& Ref)
{
	if (Arrangements->Get().Contains(Ref))
	{
		FArrangements NewArrangements = Arrangements->Get();
		NewArrangements.Remove(Ref);
		Arrangements->Set(MoveTemp(NewArrangements));
	}
}

void FFeatureSpaceModel::MoveArrangement(const FFeatureSpaceRef& From, const FFeatureSpaceRef& To)
{
	const TSharedPtr<FTabManager::FLayout> Arrangement = Arrangements->Get().FindRef(From);
	if (!Arrangement.IsValid() || From == To)
	{
		return;
	}

	FArrangements NewArrangements = Arrangements->Get();
	NewArrangements.Remove(From);
	if (!NewArrangements.Contains(To))
	{
		NewArrangements.Add(To, Arrangement);
	}
	Arrangements->Set(MoveTemp(NewArrangements));
}

void FFeatureSpaceModel::RegisterSpace(FFeatureSpaceDefinition Definition)
{
	if (Definition.SpaceId.IsNone() || !Definition.Layout.IsValid())
	{
		return;
	}

	const TSharedRef<const FFeatureSpaceDefinition> Space = MakeShared<FFeatureSpaceDefinition>(MoveTemp(Definition));
	ModifySpaces([&Space](FSpaces& InSpaces)
	{
		const FFeatureSpaceRef Ref = Space->GetRef();
		if (TSharedRef<const FFeatureSpaceDefinition>* Existing = InSpaces.FindByPredicate([&Ref](const TSharedRef<const FFeatureSpaceDefinition>& Other) { return Other->GetRef() == Ref; }))
		{
			*Existing = Space;
		}
		else
		{
			InSpaces.Add(Space);
		}
	});
	ReconcileActiveSpace();
}

void FFeatureSpaceModel::UnregisterSpace(FName SpaceId, EFeatureSpaceLocation Location)
{
	const FFeatureSpaceRef Ref{ .SpaceId = SpaceId, .Location = Location };
	if (!SpaceModelPrivate::FindSpace(Spaces->Get(), Ref))
	{
		return;
	}

	ModifySpaces([&Ref](FSpaces& InSpaces)
	{
		InSpaces.RemoveAll([&Ref](const TSharedRef<const FFeatureSpaceDefinition>& Space) { return Space->GetRef() == Ref; });
	});

	// Before its arrangement goes: if it was the active space, what stands for it now takes the arrangement.
	ReconcileActiveSpace();
	RemoveArrangement(Ref);
}

FFeatureSpaceModel::~FFeatureSpaceModel()
{
	UnsubscribeFromStore();
}

void FFeatureSpaceModel::SetStore(const TSharedPtr<IFeatureSpaceStore>& InStore)
{
	if (Store->Get() == InStore)
	{
		return;
	}

	UnsubscribeFromStore();
	Store->Set(InStore);
	if (InStore.IsValid())
	{
		if (FSimpleMulticastDelegate* Changed = InStore->OnSpacesChanged())
		{
			StoreChangedHandle = Changed->AddRaw(this, &FFeatureSpaceModel::SyncStoredSpaces);
			SubscribedStore = InStore;
		}
	}
	SyncStoredSpaces();
}

void FFeatureSpaceModel::UnsubscribeFromStore()
{
	if (const TSharedPtr<IFeatureSpaceStore> Subscribed = SubscribedStore.Pin())
	{
		if (FSimpleMulticastDelegate* Changed = Subscribed->OnSpacesChanged())
		{
			Changed->Remove(StoreChangedHandle);
		}
	}
	SubscribedStore.Reset();
	StoreChangedHandle.Reset();
}

void FFeatureSpaceModel::SyncStoredSpaces()
{
	const TSharedPtr<IFeatureSpaceStore> SpaceStore = Store->Get();

	TArray<FFeatureSpaceRef> Read;
	if (SpaceStore.IsValid())
	{
		for (FFeatureSpaceDefinition& Space : SpaceStore->ReadSpaces())
		{
			// Built-ins are registered by their features.
			if (Space.Location != EFeatureSpaceLocation::BuiltIn)
			{
				Read.Add(Space.GetRef());
				RegisterSpace(MoveTemp(Space));
			}
		}
	}

	// Unregister after registering, so a space moved between locations is never missing.
	for (const FFeatureSpaceRef& Previous : StoredSpaces)
	{
		if (!Read.Contains(Previous))
		{
			UnregisterSpace(Previous.SpaceId, Previous.Location);
		}
	}
	StoredSpaces = MoveTemp(Read);
}

void FFeatureSpaceModel::SetActiveArrangement(const FTabManager::FLayout& LiveLayout)
{
	if (const TSharedPtr<const FFeatureSpaceDefinition> Active = ActiveDefinition->Get())
	{
		SetArrangement(Active->GetRef(), SpaceLayout::MakeUpdatedLayout(LiveLayout, *Active, RegisteredTabIds->Get()));
	}
}

void FFeatureSpaceModel::StartInBestSpace()
{
	if (!ActiveSpace->Get().IsSet())
	{
		const FFeatureSpaceRef Best = BestAvailableSpace->Get();
		if (Best.IsSet())
		{
			SetActiveSpace(Best);
		}
	}
}

void FFeatureSpaceModel::ReconcileActiveSpace()
{
	using namespace SpaceModelPrivate;

	const FFeatureSpaceRef ActiveRef = ActiveSpace->Get();
	if (!ActiveRef.IsSet())
	{
		return;
	}

	const FSpaces& AllSpaces = Spaces->Get();
	const FSpacePtr Active = FindSpace(AllSpaces, ActiveRef);
	if (Active && IsListed(AllSpaces, *Active))
	{
		return;
	}

	// A built-in that was customized, or a customization that went, gives way to what now stands for the built-in. The
	// user's arrangement of the one is their arrangement of the other.
	if (const FSpacePtr Successor = FindBuiltIn(AllSpaces, ActiveRef.SpaceId) ? ResolveSpaceId(AllSpaces, ActiveRef.SpaceId) : nullptr)
	{
		const FFeatureSpaceRef SuccessorRef = Successor->GetRef();
		UE_LOGF(LogFeatureSpaceModel, Log, "Space '%ls' (%ls) now stands for '%ls'.",
			*SuccessorRef.SpaceId.ToString(), *GetLocationDisplayName(SuccessorRef.Location).ToString(), *ActiveRef.SpaceId.ToString());
		MoveArrangement(ActiveRef, SuccessorRef);
		SetActiveSpace(SuccessorRef);
		return;
	}

	if (!Active)
	{
		// There is no active space until one is started in.
		SetActiveSpace(FFeatureSpaceRef());
	}
}

bool FFeatureSpaceModel::KeepSpace(const FFeatureSpaceDefinition& Space)
{
	// Held here: the store may be replaced as it reports the change.
	const TSharedPtr<IFeatureSpaceStore> SpaceStore = Store->Get();
	if (!SpaceStore.IsValid() || Space.Location == EFeatureSpaceLocation::BuiltIn)
	{
		return false;
	}

	const FString Problems = SpaceStore->WriteSpace(Space);
	UE_CLOGF(!Problems.IsEmpty(), LogFeatureSpaceModel, Warning, "Space '%ls' could not be kept in %ls: %ls",
		*Space.SpaceId.ToString(), *GetLocationDisplayName(Space.Location).ToString(), *Problems);
	return Problems.IsEmpty();
}

bool FFeatureSpaceModel::ForgetSpace(const FFeatureSpaceRef& Ref)
{
	const TSharedPtr<IFeatureSpaceStore> SpaceStore = Store->Get();
	if (!SpaceStore.IsValid() || Ref.Location == EFeatureSpaceLocation::BuiltIn || !SpaceModelPrivate::FindSpace(Spaces->Get(), Ref))
	{
		return false;
	}

	const FString Problems = SpaceStore->RemoveSpace(Ref.SpaceId, Ref.Location);
	if (!Problems.IsEmpty())
	{
		UE_LOGF(LogFeatureSpaceModel, Warning, "Space '%ls' could not be deleted from %ls: %ls",
			*Ref.SpaceId.ToString(), *GetLocationDisplayName(Ref.Location).ToString(), *Problems);
		return false;
	}

	// The store may have unregistered it already, as it reported the change.
	if (SpaceModelPrivate::FindSpace(Spaces->Get(), Ref))
	{
		ModifySpaces([&Ref](FSpaces& InSpaces)
		{
			InSpaces.RemoveAll([&Ref](const TSharedRef<const FFeatureSpaceDefinition>& Other) { return Other->GetRef() == Ref; });
		});
	}
	RemoveArrangement(Ref);
	return true;
}

FFeatureSpaceCapabilities FFeatureSpaceModel::GetCapabilities(const FFeatureSpaceRef& Ref) const
{
	using namespace SpaceModelPrivate;

	const FSpaces& AllSpaces = Spaces->Get();
	const FSpacePtr Space = FindListed(AllSpaces, Ref);
	return Space.IsValid()
		? MakeCapabilities(AllSpaces, Space.ToSharedRef(), Arrangements->Get(), Store->Get().IsValid())
		: FFeatureSpaceCapabilities();
}

// Operations
//
// The space a definition was found for stays as it was, held here, whatever the store does to the spaces as it is written
// to. Whether the space was the active one is read before the store is, for the same reason.

void FFeatureSpaceModel::Select(const FFeatureSpaceRef& Ref)
{
	const TSharedPtr<const FFeatureSpaceDefinition> Space = SpaceModelPrivate::FindListed(Spaces->Get(), Ref);
	if (Space.IsValid() && SpaceLayout::IsAvailable(*Space, RegisteredTabIds->Get()))
	{
		SetActiveSpace(Ref);
	}
}

void FFeatureSpaceModel::Revert(const FFeatureSpaceRef& Ref)
{
	if (GetCapabilities(Ref).bCanRevert)
	{
		RemoveArrangement(Ref);
	}
}

void FFeatureSpaceModel::Save(const FFeatureSpaceRef& Ref)
{
	if (!GetCapabilities(Ref).bCanSave)
	{
		return;
	}

	const TSharedPtr<const FFeatureSpaceDefinition> Space = SpaceModelPrivate::FindListed(Spaces->Get(), Ref);
	const TSharedPtr<FTabManager::FLayout> Arrangement = Arrangements->Get().FindRef(Ref);
	const bool bWasActive = ActiveSpace->Get() == Ref;

	// Only the required tabs still open stay required.
	FFeatureSpaceDefinition Saved = *Space;
	Saved.Layout = Arrangement;
	Saved.OptionalTabs = SpaceLayout::MakeSavedOptionalTabs(*Arrangement, *Space);
	if (Space->Location == EFeatureSpaceLocation::BuiltIn)
	{
		// The built-in itself is never written: its customization takes its place.
		Saved.Location = EFeatureSpaceLocation::User;
		Saved.BasedOn = Space->SpaceId;
	}

	if (KeepSpace(Saved))
	{
		const FFeatureSpaceRef SavedRef = Saved.GetRef();
		RegisterSpace(MoveTemp(Saved));

		// The arrangement is the space's own layout now.
		RemoveArrangement(Ref);
		RemoveArrangement(SavedRef);
		if (bWasActive)
		{
			SetActiveSpace(SavedRef);
		}
	}
}

void FFeatureSpaceModel::SaveAs(const FFeatureSpaceRef& Ref, const FText& Name, EFeatureSpaceLocation Location)
{
	if (!GetCapabilities(Ref).bCanSaveAs || Name.IsEmptyOrWhitespace() || Location == EFeatureSpaceLocation::BuiltIn)
	{
		return;
	}

	const TSharedPtr<const FFeatureSpaceDefinition> Space = SpaceModelPrivate::FindListed(Spaces->Get(), Ref);
	const TSharedPtr<FTabManager::FLayout> Arrangement = Arrangements->Get().FindRef(Ref);
	const bool bWasActive = ActiveSpace->Get() == Ref;

	FFeatureSpaceDefinition Saved = *Space;
	if (Arrangement.IsValid())
	{
		Saved.Layout = Arrangement;
		Saved.OptionalTabs = SpaceLayout::MakeSavedOptionalTabs(*Arrangement, *Space);
	}
	Saved.SpaceId = SpaceModelPrivate::MakeSpaceId();
	Saved.Location = Location;
	Saved.DisplayName = Name;
	Saved.ToolTip = FText::GetEmpty();
	Saved.Priority = 0;
	Saved.BasedOn = Space->SpaceId;
	Saved.bCanCustomize = true;

	if (KeepSpace(Saved))
	{
		const FFeatureSpaceRef SavedRef = Saved.GetRef();
		RegisterSpace(MoveTemp(Saved));

		// The arrangement went with the new space, which holds it as its layout.
		RemoveArrangement(Ref);
		if (bWasActive)
		{
			SetActiveSpace(SavedRef);
		}
	}
}

void FFeatureSpaceModel::Reset(const FFeatureSpaceRef& Ref)
{
	using namespace SpaceModelPrivate;

	if (!GetCapabilities(Ref).bCanReset)
	{
		return;
	}

	const TSharedPtr<const FFeatureSpaceDefinition> Space = FindListed(Spaces->Get(), Ref);
	const bool bWasActive = ActiveSpace->Get() == Ref;

	if (IsCustomizationInUse(Spaces->Get(), *Space))
	{
		// Deleted, so what stands for the built-in now, which is the built-in unless another location customized it too, shows.
		if (ForgetSpace(Ref))
		{
			const FSpacePtr Successor = ResolveSpaceId(Spaces->Get(), Space->SpaceId);
			if (Successor.IsValid())
			{
				// As its own layout has it, not as the customization was arranged.
				RemoveArrangement(Successor->GetRef());
				if (bWasActive)
				{
					SetActiveSpace(Successor->GetRef());
				}
			}
			ReconcileActiveSpace();
		}
		return;
	}

	const FSpacePtr Base = FindBase(Spaces->Get(), *Space);
	FFeatureSpaceDefinition ResetSpace = *Space;
	ResetSpace.Layout = Base->Layout;
	ResetSpace.OptionalTabs = Base->OptionalTabs;
	ResetSpace.ContextualTabs = Base->ContextualTabs;
	if (KeepSpace(ResetSpace))
	{
		RegisterSpace(MoveTemp(ResetSpace));
		RemoveArrangement(Ref);
	}
}

void FFeatureSpaceModel::Rename(const FFeatureSpaceRef& Ref, const FText& Name)
{
	if (!GetCapabilities(Ref).bCanRenameAndDelete || Name.IsEmptyOrWhitespace())
	{
		return;
	}

	FFeatureSpaceDefinition Renamed = *SpaceModelPrivate::FindListed(Spaces->Get(), Ref);
	Renamed.DisplayName = Name;
	if (KeepSpace(Renamed))
	{
		RegisterSpace(MoveTemp(Renamed));
	}
}

TArray<FSlateIcon> FFeatureSpaceModel::GetOfferedIcons() const
{
	TArray<FSlateIcon> Offered = IconChoices;
	for (const TSharedRef<const FFeatureSpaceDefinition>& Space : Spaces->Get())
	{
		if (Space->Icon.IsSet())
		{
			Offered.AddUnique(Space->Icon);
		}
	}
	return Offered;
}

void FFeatureSpaceModel::SetIcon(const FFeatureSpaceRef& Ref, const FSlateIcon& Icon)
{
	if (!GetCapabilities(Ref).bCanChangeIcon)
	{
		return;
	}

	FFeatureSpaceDefinition Changed = *SpaceModelPrivate::FindListed(Spaces->Get(), Ref);
	if (Changed.Icon == Icon)
	{
		return;
	}

	Changed.Icon = Icon;
	if (KeepSpace(Changed))
	{
		RegisterSpace(MoveTemp(Changed));
	}
}

void FFeatureSpaceModel::Delete(const FFeatureSpaceRef& Ref)
{
	if (GetCapabilities(Ref).bCanRenameAndDelete && ForgetSpace(Ref))
	{
		// A space that can be deleted is neither a built-in nor a customization, so its pin names it as it is.
		FPins NewPins = PinnedSpaces->Get();
		if (NewPins.Remove(Ref) > 0)
		{
			SetPins(MoveTemp(NewPins));
		}
		ReconcileActiveSpace();
	}
}

void FFeatureSpaceModel::Move(const FFeatureSpaceRef& From, EFeatureSpaceLocation Location)
{
	if (!GetCapabilities(From).bCanMoveAndCopy || From.Location == Location || Location == EFeatureSpaceLocation::BuiltIn)
	{
		return;
	}

	const bool bWasActive = ActiveSpace->Get() == From;
	FFeatureSpaceDefinition Moved = *SpaceModelPrivate::FindListed(Spaces->Get(), From);
	Moved.Location = Location;
	if (!KeepSpace(Moved))
	{
		return;
	}

	// Registered before the old one goes, so an active space moves with it, arrangement and all, rather than giving way to another.
	const FFeatureSpaceRef MovedRef = Moved.GetRef();
	RegisterSpace(MoveTemp(Moved));
	MoveArrangement(From, MovedRef);
	if (bWasActive)
	{
		SetActiveSpace(MovedRef);
	}

	// Its pin goes with it, in the same place among the pins. A customization's pin names its built-in, which stays.
	if (PinnedSpaces->Get().Contains(From))
	{
		// A pin left over from a space with its ID that was at the new location before goes, so it isn't pinned twice.
		FPins NewPins = PinnedSpaces->Get();
		NewPins.Remove(MovedRef);
		NewPins[NewPins.IndexOfByKey(From)] = MovedRef;
		SetPins(MoveTemp(NewPins));
	}

	ForgetSpace(From);
	ReconcileActiveSpace();
}

void FFeatureSpaceModel::Copy(const FFeatureSpaceRef& Ref, EFeatureSpaceLocation Location)
{
	using namespace SpaceModelPrivate;

	if (!GetCapabilities(Ref).bCanMoveAndCopy || Location == EFeatureSpaceLocation::BuiltIn)
	{
		return;
	}

	// A copy of a customization doesn't customize its built-in a second time: it is a space of its own, based on the built-in.
	const FSpaces AllSpaces = Spaces->Get();
	const TSharedRef<const FFeatureSpaceDefinition> Space = FindListed(AllSpaces, Ref).ToSharedRef();
	FFeatureSpaceDefinition SpaceCopy = *Space;
	SpaceCopy.DisplayName = GetShownAs(AllSpaces, Space)->DisplayName;
	SpaceCopy.SpaceId = MakeSpaceId();
	SpaceCopy.Location = Location;
	SpaceCopy.BasedOn = FindBuiltIn(AllSpaces, Space->SpaceId) ? Space->SpaceId : Space->BasedOn;
	if (KeepSpace(SpaceCopy))
	{
		RegisterSpace(MoveTemp(SpaceCopy));
	}
}

// Pins
//
// A pin names a built-in, or a customization in its place, as the built-in, so it follows whatever stands for the built-in.

FFeatureSpaceRef FFeatureSpaceModel::FindPinRef(const FFeatureSpaceRef& Ref) const
{
	if (const FFeatureSpaceSummary* Listed = ListedSpaces->Get().FindByPredicate([&Ref](const FFeatureSpaceSummary& Summary) { return Summary.Ref == Ref; }))
	{
		return SpaceSegments::GetPinRef(*Listed);
	}
	return PinnedSpaces->Get().Contains(Ref) ? Ref : FFeatureSpaceRef();
}

void FFeatureSpaceModel::SetPins(FPins NewPins)
{
	if (NewPins != PinnedSpaces->Get())
	{
		PinnedSpaces->Set(MoveTemp(NewPins));
	}
}

void FFeatureSpaceModel::Pin(const FFeatureSpaceRef& Ref)
{
	const FFeatureSpaceSummary* Listed = ListedSpaces->Get().FindByPredicate([&Ref](const FFeatureSpaceSummary& Summary) { return Summary.Ref == Ref; });
	if (!Listed || !Ref.IsSet())
	{
		return;
	}

	const FFeatureSpaceRef PinRef = SpaceSegments::GetPinRef(*Listed);
	if (!PinnedSpaces->Get().Contains(PinRef))
	{
		FPins NewPins = PinnedSpaces->Get();
		NewPins.Add(PinRef);
		SetPins(MoveTemp(NewPins));
	}
}

void FFeatureSpaceModel::Unpin(const FFeatureSpaceRef& Ref)
{
	const FFeatureSpaceRef PinRef = FindPinRef(Ref);
	if (PinRef.IsSet())
	{
		FPins NewPins = PinnedSpaces->Get();
		NewPins.Remove(PinRef);
		SetPins(MoveTemp(NewPins));
	}
}

void FFeatureSpaceModel::MovePin(const FFeatureSpaceRef& Ref, int32 NewIndex)
{
	const FFeatureSpaceRef PinRef = FindPinRef(Ref);
	const int32 OldIndex = PinRef.IsSet() ? PinnedSpaces->Get().IndexOfByKey(PinRef) : INDEX_NONE;
	if (OldIndex == INDEX_NONE)
	{
		return;
	}

	FPins NewPins = PinnedSpaces->Get();
	NewPins.RemoveAt(OldIndex);
	NewPins.Insert(PinRef, FMath::Clamp(NewIndex, 0, NewPins.Num()));
	SetPins(MoveTemp(NewPins));
}

}

#undef LOCTEXT_NAMESPACE
