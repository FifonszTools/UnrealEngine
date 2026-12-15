// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Framework/Docking/TabManager.h"
#include "Styling/AppStyle.h"
#include "TedsFeatureOrchestratorSpaceModel.h"
#include "TedsFeatureOrchestratorSpaces.h"
#include "Widgets/FeatureSpaceLayout.h"
#include "Widgets/FeatureSpacePicker.h"
#include "WritableSignal.h"

namespace UE::Editor::DataStorage::FeatureOrchestrator::Tests
{
	/** A store that records what the model asks it to keep and delete, and can be made to fail. */
	class FMockSpaceStore final : public IFeatureSpaceStore
	{
	public:
		virtual FString WriteSpace(const FFeatureSpaceDefinition& Space) override
		{
			if (Problems.IsEmpty())
			{
				Written.Add(Space);
			}
			return Problems;
		}

		virtual FString RemoveSpace(FName SpaceId, EFeatureSpaceLocation Location) override
		{
			if (Problems.IsEmpty())
			{
				Removed.Add(FFeatureSpaceRef{ .SpaceId = SpaceId, .Location = Location });
			}
			return Problems;
		}

		virtual TArray<FFeatureSpaceDefinition> ReadSpaces() const override
		{
			return Kept;
		}

		virtual FSimpleMulticastDelegate* OnSpacesChanged() override
		{
			return &Changed;
		}

		TArray<FFeatureSpaceDefinition> Written;
		TArray<FFeatureSpaceRef> Removed;

		/** What every call returns. Empty for success. */
		FString Problems;

		/** Returned by ReadSpaces. Set directly by tests. */
		TArray<FFeatureSpaceDefinition> Kept;
		FSimpleMulticastDelegate Changed;
	};

	BEGIN_DEFINE_SPEC(FFeatureSpaceModelSpec,
		"Editor.DataStorage.FeatureOrchestrator.SpaceModel",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		const FName TabA = TEXT("SpaceModelSpec.TabA");
		const FName TabB = TEXT("SpaceModelSpec.TabB");
		/** Not registered at first. */
		const FName TabC = TEXT("SpaceModelSpec.TabC");

		const FName SpaceId = TEXT("SpaceModelSpec.Space");
		const FName OtherSpaceId = TEXT("SpaceModelSpec.OtherSpace");

		/** The tabs registered, which the model reads. */
		UE::Signals::TWritableSignal<TSet<FName>>::FPtr TabIds;
		TSharedPtr<FFeatureSpaceModel> Model;
		TSharedPtr<FMockSpaceStore> Store;

		/** A layout of one stack, with the tabs in the states given. */
		static TSharedRef<FTabManager::FLayout> MakeLayout(std::initializer_list<FName> OpenTabs, std::initializer_list<FName> ClosedTabs = {})
		{
			const TSharedRef<FTabManager::FStack> Stack = FTabManager::NewStack();
			for (const FName Tab : OpenTabs)
			{
				Stack->AddTab(Tab, ETabState::OpenedTab);
			}
			for (const FName Tab : ClosedTabs)
			{
				Stack->AddTab(Tab, ETabState::ClosedTab);
			}
			return FTabManager::NewLayout("FeatureSpaceModelSpec")->AddArea(FTabManager::NewPrimaryArea()->Split(Stack));
		}

		static FFeatureSpaceDefinition MakeSpace(FName Id, const TSharedRef<FTabManager::FLayout>& Layout, int32 Priority = 0)
		{
			FFeatureSpaceDefinition Space;
			Space.SpaceId = Id;
			Space.DisplayName = FText::FromName(Id);
			Space.Priority = Priority;
			Space.Layout = Layout;
			return Space;
		}

		/** Registers a built-in opening TabA and TabB, and starts in it. */
		void StartInSpace()
		{
			Model->RegisterSpace(MakeSpace(SpaceId, MakeLayout({ TabA, TabB })));
			Model->StartInBestSpace();
		}

		/** Has the user close TabB in the active space. */
		void ArrangeWithTabBClosed()
		{
			Model->SetActiveArrangement(*MakeLayout({ TabA }, { TabB }));
		}

		FFeatureSpaceRef GetActiveRef() const
		{
			return Model->GetActiveSpace()->Get();
		}

		/** What can be done to the active space. */
		FFeatureSpaceCapabilities GetActiveCapabilities() const
		{
			return Model->GetActiveSummary()->Get().Capabilities;
		}

		/** The model's summary of a listed space. A default one, with an unset Ref, if it doesn't list it. */
		FFeatureSpaceSummary GetSummary(const FFeatureSpaceRef& Ref) const
		{
			const FFeatureSpaceSummary* Found = FindListed(Model->GetListedSpaces()->Get(), Ref);
			return Found ? *Found : FFeatureSpaceSummary();
		}

		/** The state of a tab in the layout the model wants applied, or InvalidTab if it has none or doesn't name the tab. */
		ETabState::Type GetAppliedTabState(FName Tab) const
		{
			const TSharedPtr<FTabManager::FLayout> Layout = Model->GetLayoutToApply()->Get();
			const ETabState::Type* State = Layout.IsValid() ? SpaceLayout::GetTabStates(*Layout).Find(Tab) : nullptr;
			return State ? *State : ETabState::InvalidTab;
		}

		const FFeatureSpaceSummary* FindListed(const TArray<FFeatureSpaceSummary>& Listed, const FFeatureSpaceRef& Ref) const
		{
			return Listed.FindByPredicate([&Ref](const FFeatureSpaceSummary& Summary) { return Summary.Ref == Ref; });
		}

		// Segments

		/** The pins the model is given, and how many segments it shows, for the segments' tests. */
		UE::Signals::TWritableSignal<FFeatureSpaceModel::FPins>::FPtr Pins;
		UE::Signals::TWritableSignal<int32>::FPtr Slots;

		static FName GetNumberedId(int32 Index)
		{
			return FName(*FString::Printf(TEXT("SpaceModelSpec.Space%d"), Index));
		}

		static FFeatureSpaceRef GetNumberedRef(int32 Index)
		{
			return FFeatureSpaceRef{ .SpaceId = GetNumberedId(Index) };
		}

		/** Registers built-ins Space0 to Space<Count - 1>, in order, each opening TabA and TabB, and starts in the first. */
		void RegisterNumberedSpaces(int32 Count)
		{
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Model->RegisterSpace(MakeSpace(GetNumberedId(Index), MakeLayout({ TabA, TabB })));
			}
			Model->StartInBestSpace();
		}

		/** The segments' spaces, by the numbers of the numbered spaces: -1 for any other. */
		TArray<int32> GetSegmentNumbers() const
		{
			TArray<int32> Numbers;
			for (const FFeatureSpaceSummary& Segment : Model->GetSegmentSpaces()->Get())
			{
				int32 Number = INDEX_NONE;
				for (int32 Index = 0; Index < 16 && Number == INDEX_NONE; ++Index)
				{
					Number = Segment.Ref.SpaceId == GetNumberedId(Index) ? Index : INDEX_NONE;
				}
				Numbers.Add(Number);
			}
			return Numbers;
		}

		void TestSegments(const TCHAR* What, std::initializer_list<int32> Expected)
		{
			const TArray<int32> Actual = GetSegmentNumbers();
			const auto Join = [](const TArray<int32>& Numbers)
			{
				return FString::JoinBy(Numbers, TEXT(", "), [](int32 Number) { return FString::FromInt(Number); });
			};
			TestEqual(What, Join(Actual), Join(TArray<int32>(Expected)));
		}

	END_DEFINE_SPEC(FFeatureSpaceModelSpec)

	void FFeatureSpaceModelSpec::Define()
	{
		BeforeEach([this]
		{
			TabIds = MakeShared<UE::Signals::TWritableSignal<TSet<FName>>>();
			TabIds->Set(TSet<FName>{ TabA, TabB });
			Model = MakeShared<FFeatureSpaceModel>(TabIds);
			Store = MakeShared<FMockSpaceStore>();
		});

		AfterEach([this]
		{
			Model.Reset();
			Store.Reset();
			TabIds.Reset();
		});

		Describe("Starting", [this]
		{
			It("Has no active space until it is started in one", [this]
			{
				Model->RegisterSpace(MakeSpace(SpaceId, MakeLayout({ TabA })));

				TestFalse(TEXT("There is no active space"), GetActiveRef().IsSet());
				TestNull(TEXT("There is no layout to apply"), Model->GetLayoutToApply()->Get().Get());

				Model->StartInBestSpace();

				TestTrue(TEXT("The space is active"), GetActiveRef().SpaceId == SpaceId);
				TestNotNull(TEXT("There is a layout to apply"), Model->GetLayoutToApply()->Get().Get());
			});

			It("Starts in the available built-in with the highest priority", [this]
			{
				Model->RegisterSpace(MakeSpace(SpaceId, MakeLayout({ TabA }), 0));
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabB }), 10));

				Model->StartInBestSpace();

				TestTrue(TEXT("The space with the higher priority is active"), GetActiveRef().SpaceId == OtherSpaceId);
			});

			It("Passes over a space whose required tab isn't registered", [this]
			{
				Model->RegisterSpace(MakeSpace(SpaceId, MakeLayout({ TabA }), 0));
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabC }), 10));

				Model->StartInBestSpace();

				TestTrue(TEXT("The available space is active"), GetActiveRef().SpaceId == SpaceId);
				const TArray<FFeatureSpaceSummary> Listed = Model->GetListedSpaces()->Get();
				const FFeatureSpaceSummary* Other = FindListed(Listed, FFeatureSpaceRef{ .SpaceId = OtherSpaceId });
				if (TestNotNull(TEXT("The other space is listed"), Other))
				{
					TestFalse(TEXT("The other space is unavailable"), Other->bAvailable);
				}
			});

			It("Makes a space available when its required tab registers", [this]
			{
				Model->RegisterSpace(MakeSpace(SpaceId, MakeLayout({ TabA }), 0));
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabC }), 10));
				TestTrue(TEXT("The best space is the available one at first"), Model->GetBestAvailableSpace()->Get().SpaceId == SpaceId);

				TabIds->Set(TSet<FName>{ TabA, TabB, TabC });

				TestTrue(TEXT("The best space is now the one with the higher priority"), Model->GetBestAvailableSpace()->Get().SpaceId == OtherSpaceId);
			});

			It("Doesn't need a space's optional tabs to be registered", [this]
			{
				FFeatureSpaceDefinition Space = MakeSpace(SpaceId, MakeLayout({ TabA, TabC }));
				Space.OptionalTabs.Add(TabC);
				Model->RegisterSpace(MoveTemp(Space));

				Model->StartInBestSpace();

				TestTrue(TEXT("The space is active"), GetActiveRef().SpaceId == SpaceId);
				TestTrue(TEXT("The optional tab that isn't registered is closed in the layout to apply"), GetAppliedTabState(TabC) == ETabState::ClosedTab);

				TabIds->Set(TSet<FName>{ TabA, TabB, TabC });

				TestTrue(TEXT("The optional tab is open once it is registered"), GetAppliedTabState(TabC) == ETabState::OpenedTab);
			});
		});

		Describe("Arranging", [this]
		{
			It("Applies the space's own layout while the user hasn't arranged it", [this]
			{
				StartInSpace();

				TestFalse(TEXT("The space isn't modified"), Model->GetActiveSummary()->Get().bModified);
				TestFalse(TEXT("There is nothing to revert"), GetActiveCapabilities().bCanRevert);
				TestTrue(TEXT("TabB is open in the layout to apply"), GetAppliedTabState(TabB) == ETabState::OpenedTab);
			});

			It("Marks the active space modified, and applies the user's arrangement", [this]
			{
				StartInSpace();

				ArrangeWithTabBClosed();

				TestTrue(TEXT("The space is modified"), Model->GetActiveSummary()->Get().bModified);
				TestTrue(TEXT("The arrangement can be reverted"), GetActiveCapabilities().bCanRevert);
				TestTrue(TEXT("TabB is closed in the layout to apply"), GetAppliedTabState(TabB) == ETabState::ClosedTab);
			});

			It("Isn't modified by an arrangement that is the space's own layout", [this]
			{
				StartInSpace();

				Model->SetActiveArrangement(*MakeLayout({ TabA, TabB }));

				TestFalse(TEXT("The space isn't modified"), Model->GetActiveSummary()->Get().bModified);
			});

			It("Goes back to the space's own layout on Revert", [this]
			{
				StartInSpace();
				ArrangeWithTabBClosed();

				Model->Revert(GetActiveRef());

				TestFalse(TEXT("The space isn't modified"), Model->GetActiveSummary()->Get().bModified);
				TestTrue(TEXT("TabB is open in the layout to apply"), GetAppliedTabState(TabB) == ETabState::OpenedTab);
			});

			It("Keeps each space's arrangement while another is selected", [this]
			{
				StartInSpace();
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabA })));
				ArrangeWithTabBClosed();

				Model->Select(FFeatureSpaceRef{ .SpaceId = OtherSpaceId });

				TestTrue(TEXT("The other space is active"), GetActiveRef().SpaceId == OtherSpaceId);
				TestFalse(TEXT("The other space isn't modified"), Model->GetActiveSummary()->Get().bModified);
				const TArray<FFeatureSpaceSummary> Listed = Model->GetListedSpaces()->Get();
				const FFeatureSpaceSummary* First = FindListed(Listed, FFeatureSpaceRef{ .SpaceId = SpaceId });
				if (TestNotNull(TEXT("The first space is listed"), First))
				{
					TestTrue(TEXT("The first space is still modified"), First->bModified);
				}

				Model->Select(FFeatureSpaceRef{ .SpaceId = SpaceId });

				TestTrue(TEXT("The first space is modified when it is selected again"), Model->GetActiveSummary()->Get().bModified);
				TestTrue(TEXT("TabB is closed in the layout to apply"), GetAppliedTabState(TabB) == ETabState::ClosedTab);
			});

			It("Doesn't select a space that isn't available", [this]
			{
				StartInSpace();
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabC })));

				Model->Select(FFeatureSpaceRef{ .SpaceId = OtherSpaceId });

				TestTrue(TEXT("The first space is still active"), GetActiveRef().SpaceId == SpaceId);
			});

			It("Gives the active space's definition, which stays as it was once held", [this]
			{
				TestNull(TEXT("There is no active definition without an active space"), Model->GetActiveDefinition()->Get().Get());

				StartInSpace();

				const TSharedPtr<const FFeatureSpaceDefinition> Held = Model->GetActiveDefinition()->Get();
				if (!TestTrue(TEXT("There is an active definition"), Held.IsValid()))
				{
					return;
				}
				TestTrue(TEXT("It is the active space's"), Held->SpaceId == SpaceId);

				// Registered again, with another name.
				FFeatureSpaceDefinition Renamed = MakeSpace(SpaceId, MakeLayout({ TabA, TabB }));
				Renamed.DisplayName = FText::FromString(TEXT("Renamed"));
				Model->RegisterSpace(MoveTemp(Renamed));

				TestEqual(TEXT("The definition held has the name it had"), Held->DisplayName.ToString(), SpaceId.ToString());
				TestEqual(TEXT("The active definition has the new name"), Model->GetActiveDefinition()->Get()->DisplayName.ToString(), FString(TEXT("Renamed")));
			});

			It("Drops the active space when it is unregistered", [this]
			{
				StartInSpace();

				Model->UnregisterSpace(SpaceId);

				TestFalse(TEXT("There is no active space"), GetActiveRef().IsSet());
				TestTrue(TEXT("No space is listed"), Model->GetListedSpaces()->Get().IsEmpty());
			});
		});

		Describe("Saving", [this]
		{
			It("Can't save anything without a store", [this]
			{
				StartInSpace();
				ArrangeWithTabBClosed();

				TestFalse(TEXT("Save isn't possible"), GetActiveCapabilities().bCanSave);
				TestFalse(TEXT("Save As isn't possible"), GetActiveCapabilities().bCanSaveAs);

				Model->SetStore(Store);

				TestTrue(TEXT("Save is possible with a store"), GetActiveCapabilities().bCanSave);
				TestTrue(TEXT("Save As is possible with a store"), GetActiveCapabilities().bCanSaveAs);
			});

			It("Can't save a space the user hasn't arranged", [this]
			{
				Model->SetStore(Store);
				StartInSpace();

				TestFalse(TEXT("Save isn't possible"), GetActiveCapabilities().bCanSave);
			});

			It("Saves a built-in as its customization in User, which takes its place", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				ArrangeWithTabBClosed();
				TestTrue(TEXT("Save keeps it in User"), GetActiveCapabilities().SaveLocation == EFeatureSpaceLocation::User);

				Model->Save(GetActiveRef());

				if (TestEqual(TEXT("One space was written"), Store->Written.Num(), 1))
				{
					TestTrue(TEXT("It has the built-in's ID"), Store->Written[0].SpaceId == SpaceId);
					TestTrue(TEXT("It is kept in User"), Store->Written[0].Location == EFeatureSpaceLocation::User);
					TestTrue(TEXT("It is based on the built-in"), Store->Written[0].BasedOn == SpaceId);
				}

				TestTrue(TEXT("The customization is active"), GetActiveRef() == FFeatureSpaceRef{ .SpaceId = SpaceId, .Location = EFeatureSpaceLocation::User });
				const FFeatureSpaceSummary Active = Model->GetActiveSummary()->Get();
				TestTrue(TEXT("It is shown as customized"), Active.bCustomized);
				TestFalse(TEXT("It isn't modified"), Active.bModified);
				TestEqual(TEXT("It has the built-in's name"), Active.DisplayName.ToString(), SpaceId.ToString());
				TestEqual(TEXT("It is listed in the built-in's place"), Model->GetListedSpaces()->Get().Num(), 1);
				TestTrue(TEXT("TabB is closed in the layout to apply"), GetAppliedTabState(TabB) == ETabState::ClosedTab);
			});

			It("Deletes the customization on Reset, so the built-in shows again", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				ArrangeWithTabBClosed();
				Model->Save(GetActiveRef());
				TestTrue(TEXT("The customization can be reset"), GetActiveCapabilities().bCanReset);

				Model->Reset(GetActiveRef());

				TestTrue(TEXT("The customization was deleted from User"), Store->Removed.Contains(FFeatureSpaceRef{ .SpaceId = SpaceId, .Location = EFeatureSpaceLocation::User }));
				TestTrue(TEXT("The built-in is active"), GetActiveRef() == FFeatureSpaceRef{ .SpaceId = SpaceId });
				TestFalse(TEXT("It isn't shown as customized"), Model->GetActiveSummary()->Get().bCustomized);
				TestTrue(TEXT("TabB is open in the layout to apply"), GetAppliedTabState(TabB) == ETabState::OpenedTab);
			});

			It("Can't save over a built-in that can't be customized, but can save it as a new space", [this]
			{
				Model->SetStore(Store);
				FFeatureSpaceDefinition Space = MakeSpace(SpaceId, MakeLayout({ TabA, TabB }));
				Space.bCanCustomize = false;
				Model->RegisterSpace(MoveTemp(Space));
				Model->StartInBestSpace();
				ArrangeWithTabBClosed();

				TestFalse(TEXT("Save isn't possible"), GetActiveCapabilities().bCanSave);
				TestTrue(TEXT("Save As is possible"), GetActiveCapabilities().bCanSaveAs);

				Model->SaveAs(GetActiveRef(), FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);

				const FFeatureSpaceSummary Active = Model->GetActiveSummary()->Get();
				TestEqual(TEXT("The new space is active"), Active.DisplayName.ToString(), FString(TEXT("Mine")));
				TestTrue(TEXT("It is kept in User"), Active.Ref.Location == EFeatureSpaceLocation::User);
				TestTrue(TEXT("It has an ID of its own"), Active.Ref.SpaceId != SpaceId);
				TestFalse(TEXT("It isn't modified"), Active.bModified);
				TestEqual(TEXT("It is listed beside the built-in"), Model->GetListedSpaces()->Get().Num(), 2);
				if (TestEqual(TEXT("One space was written"), Store->Written.Num(), 1))
				{
					TestTrue(TEXT("It is based on the built-in"), Store->Written[0].BasedOn == SpaceId);
				}
				TestTrue(TEXT("TabB is closed in the layout to apply"), GetAppliedTabState(TabB) == ETabState::ClosedTab);
			});

			It("Renames and deletes a saved space, but not a built-in", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				TestFalse(TEXT("The built-in can't be renamed or deleted"), GetActiveCapabilities().bCanRenameAndDelete);

				Model->SaveAs(GetActiveRef(), FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Saved = GetActiveRef();
				TestTrue(TEXT("The saved space can be renamed and deleted"), GetActiveCapabilities().bCanRenameAndDelete);

				Model->Rename(GetActiveRef(), FText::FromString(TEXT("Renamed")));

				TestEqual(TEXT("The space has its new name"), Model->GetActiveSummary()->Get().DisplayName.ToString(), FString(TEXT("Renamed")));

				Model->Delete(GetActiveRef());

				TestTrue(TEXT("The space was deleted through the store"), Store->Removed.Contains(Saved));
				TestFalse(TEXT("There is no active space"), GetActiveRef().IsSet());
				TestEqual(TEXT("Only the built-in is listed"), Model->GetListedSpaces()->Get().Num(), 1);

				Model->StartInBestSpace();

				TestTrue(TEXT("The built-in is started in again"), GetActiveRef() == FFeatureSpaceRef{ .SpaceId = SpaceId });
			});

			It("Moves a saved space to another location, where it stays active", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				Model->SaveAs(GetActiveRef(), FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Saved = GetActiveRef();
				TestTrue(TEXT("The saved space can be moved"), GetActiveCapabilities().bCanMoveAndCopy);

				Model->Move(GetActiveRef(), EFeatureSpaceLocation::ProjectLocal);

				TestTrue(TEXT("The space is active at its new location"), GetActiveRef() == FFeatureSpaceRef{ .SpaceId = Saved.SpaceId, .Location = EFeatureSpaceLocation::ProjectLocal });
				TestTrue(TEXT("It was deleted from its old location"), Store->Removed.Contains(Saved));
				TestEqual(TEXT("It is listed once, beside the built-in"), Model->GetListedSpaces()->Get().Num(), 2);
			});

			It("Copies a saved space as a space of its own", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				Model->SaveAs(GetActiveRef(), FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Saved = GetActiveRef();

				Model->Copy(GetActiveRef(), EFeatureSpaceLocation::ProjectShared);

				TestTrue(TEXT("The space copied is still active"), GetActiveRef() == Saved);
				TestEqual(TEXT("The copy is listed too"), Model->GetListedSpaces()->Get().Num(), 3);
			});

			It("Leaves the space as it was when the store fails", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				ArrangeWithTabBClosed();
				Store->Problems = TEXT("The store is read-only.");

				Model->Save(GetActiveRef());

				TestTrue(TEXT("The built-in is still active"), GetActiveRef() == FFeatureSpaceRef{ .SpaceId = SpaceId });
				TestTrue(TEXT("It is still modified"), Model->GetActiveSummary()->Get().bModified);
				TestEqual(TEXT("It is still the only space listed"), Model->GetListedSpaces()->Get().Num(), 1);
			});
		});

		Describe("Reading back", [this]
		{
			It("Registers the spaces the store keeps when it is given the store", [this]
			{
				FFeatureSpaceDefinition Kept = MakeSpace(OtherSpaceId, MakeLayout({ TabA }));
				Kept.Location = EFeatureSpaceLocation::ProjectLocal;
				Store->Kept.Add(Kept);

				Model->SetStore(Store);

				TestTrue(TEXT("The kept space is listed"), GetSummary(Kept.GetRef()).Ref == Kept.GetRef());
			});

			It("Never registers a built-in the store reads back", [this]
			{
				Store->Kept.Add(MakeSpace(OtherSpaceId, MakeLayout({ TabA })));

				Model->SetStore(Store);

				TestTrue(TEXT("Nothing is registered"), Model->GetSpaces()->Get().IsEmpty());
			});

			It("Follows the store's reports: spaces kept since are registered, and ones gone are withdrawn", [this]
			{
				Model->SetStore(Store);
				FFeatureSpaceDefinition Kept = MakeSpace(OtherSpaceId, MakeLayout({ TabA }));
				Kept.Location = EFeatureSpaceLocation::User;

				Store->Kept.Add(Kept);
				Store->Changed.Broadcast();
				TestTrue(TEXT("The space kept since is listed"), GetSummary(Kept.GetRef()).Ref == Kept.GetRef());

				Store->Kept.Reset();
				Store->Changed.Broadcast();
				TestFalse(TEXT("The space gone is withdrawn"), GetSummary(Kept.GetRef()).Ref.IsSet());
			});

			It("Never withdraws a space something else registered", [this]
			{
				StartInSpace();
				Model->SetStore(Store);

				Store->Changed.Broadcast();

				TestTrue(TEXT("The built-in is still active"), GetActiveRef() == FFeatureSpaceRef{ .SpaceId = SpaceId });
			});

			It("Withdraws the previous store's spaces, and stops following it, when given another", [this]
			{
				FFeatureSpaceDefinition Kept = MakeSpace(OtherSpaceId, MakeLayout({ TabA }));
				Kept.Location = EFeatureSpaceLocation::User;
				Store->Kept.Add(Kept);
				Model->SetStore(Store);

				Model->SetStore(MakeShared<FMockSpaceStore>());
				TestFalse(TEXT("The previous store's space is withdrawn"), GetSummary(Kept.GetRef()).Ref.IsSet());

				Store->Changed.Broadcast();
				TestFalse(TEXT("The previous store's report changes nothing"), GetSummary(Kept.GetRef()).Ref.IsSet());
			});

			It("Lets go of the store's report when the model goes", [this]
			{
				Model->SetStore(Store);
				Model.Reset();

				TestFalse(TEXT("Nothing follows the report"), Store->Changed.IsBound());
			});
		});

		Describe("Segments", [this]
		{
			BeforeEach([this]
			{
				Pins = MakeShared<UE::Signals::TWritableSignal<FFeatureSpaceModel::FPins>>();
				Slots = MakeShared<UE::Signals::TWritableSignal<int32>>(SpaceSegments::DefaultSlots);
				Model = MakeShared<FFeatureSpaceModel>(TabIds, Pins, Slots);
			});

			It("Are the first listed spaces while nothing is pinned", [this]
			{
				RegisterNumberedSpaces(7);

				TestSegments(TEXT("The first five, in listed order"), { 0, 1, 2, 3, 4 });
			});

			It("Are the pins first, in pin order, then the listed spaces that aren't pinned", [this]
			{
				RegisterNumberedSpaces(7);

				Model->Pin(GetNumberedRef(3));
				TestSegments(TEXT("Pinning one space doesn't shrink the bar"), { 3, 0, 1, 2, 4 });

				Model->Pin(GetNumberedRef(6));
				TestSegments(TEXT("Pins in the order they were pinned"), { 3, 6, 0, 1, 2 });
				TestTrue(TEXT("The pinned space is listed as pinned"), GetSummary(GetNumberedRef(6)).bPinned);
				TestFalse(TEXT("A space that only fills a slot isn't pinned"), GetSummary(GetNumberedRef(0)).bPinned);

				Model->MovePin(GetNumberedRef(6), 0);
				TestSegments(TEXT("A moved pin moves its segment"), { 6, 3, 0, 1, 2 });

				Model->Unpin(GetNumberedRef(6));
				TestSegments(TEXT("An unpinned space goes back to its listed place"), { 3, 0, 1, 2, 4 });
			});

			It("Are the first pins when there are more pins than slots", [this]
			{
				RegisterNumberedSpaces(8);
				for (const int32 Index : { 7, 6, 5, 4, 3, 2 })
				{
					Model->Pin(GetNumberedRef(Index));
				}
				// So the active space is one of the pins shown, and takes no slot of its own.
				Model->Select(GetNumberedRef(7));

				TestSegments(TEXT("The first five pins"), { 7, 6, 5, 4, 3 });
				TestEqual(TEXT("Every pin is kept"), Model->GetPinnedSpaces()->Get().Num(), 6);
				TestEqual(TEXT("The menu lists every pin"), Model->GetPinnedListedSpaces()->Get().Num(), 6);
			});

			It("Follow the number of slots", [this]
			{
				RegisterNumberedSpaces(7);
				Model->Pin(GetNumberedRef(5));
				Model->Select(GetNumberedRef(5));

				Slots->Set(2);
				TestSegments(TEXT("Two slots"), { 5, 0 });

				Slots->Set(7);
				TestSegments(TEXT("Seven slots"), { 5, 0, 1, 2, 3, 4, 6 });

				Slots->Set(0);
				TestSegments(TEXT("Never fewer than one slot"), { 5 });
			});

			It("Skip a pin of a space that isn't registered", [this]
			{
				RegisterNumberedSpaces(3);
				Pins->Set(FFeatureSpaceModel::FPins{ GetNumberedRef(9), GetNumberedRef(2) });

				TestSegments(TEXT("The missing pin is skipped"), { 2, 0, 1 });
				TestEqual(TEXT("Its pin is kept"), Model->GetPinnedSpaces()->Get().Num(), 2);
			});

			It("Keep a built-in's pin for the customization in its place", [this]
			{
				Model->SetStore(Store);
				RegisterNumberedSpaces(3);
				Model->Pin(GetNumberedRef(2));
				Model->Select(GetNumberedRef(2));
				ArrangeWithTabBClosed();

				Model->Save(GetNumberedRef(2));

				const FFeatureSpaceRef Customization{ .SpaceId = GetNumberedId(2), .Location = EFeatureSpaceLocation::User };
				const TArray<FFeatureSpaceSummary> Segments = Model->GetSegmentSpaces()->Get();
				TestTrue(TEXT("The customization is the first segment"), !Segments.IsEmpty() && Segments[0].Ref == Customization);
				TestTrue(TEXT("The customization is listed as pinned"), GetSummary(Customization).bPinned);
				TestTrue(TEXT("The pin still names the built-in"), Model->GetPinnedSpaces()->Get() == FFeatureSpaceModel::FPins{ GetNumberedRef(2) });

				Model->Unpin(Customization);
				TestTrue(TEXT("Unpinning the customization unpins the built-in"), Model->GetPinnedSpaces()->Get().IsEmpty());
			});

			It("Put the active space in the last slot while it is active, then give the slot back", [this]
			{
				RegisterNumberedSpaces(7);
				Model->Pin(GetNumberedRef(1));

				Model->Select(GetNumberedRef(6));
				TestSegments(TEXT("The active space takes the last slot"), { 1, 0, 2, 3, 6 });
				TestFalse(TEXT("It isn't pinned for it"), GetSummary(GetNumberedRef(6)).bPinned);

				Model->Select(GetNumberedRef(2));
				TestSegments(TEXT("Selecting a segment gives the slot back"), { 1, 0, 2, 3, 4 });
			});

			It("Leave out unavailable spaces, pinned or not, and keep their pins", [this]
			{
				RegisterNumberedSpaces(3);
				// Space7 needs TabC, which isn't registered; Space8 too, and is pinned.
				Model->RegisterSpace(MakeSpace(GetNumberedId(7), MakeLayout({ TabA, TabC })));
				Model->RegisterSpace(MakeSpace(GetNumberedId(8), MakeLayout({ TabA, TabC })));
				Model->Pin(GetNumberedRef(8));

				TestSegments(TEXT("Neither unavailable space is a segment"), { 0, 1, 2 });
				TestTrue(TEXT("The menu doesn't list the unavailable pin"), Model->GetPinnedListedSpaces()->Get().IsEmpty());
				TestTrue(TEXT("Its pin is kept"), Model->GetPinnedSpaces()->Get() == FFeatureSpaceModel::FPins{ GetNumberedRef(8) });

				TabIds->Set(TSet<FName>{ TabA, TabB, TabC });
				TestSegments(TEXT("Once available, the pinned space is first again"), { 8, 0, 1, 2, 7 });
			});

			It("Show a single space as a segment", [this]
			{
				RegisterNumberedSpaces(1);

				TestSegments(TEXT("One segment"), { 0 });
			});

			It("Are none without spaces", [this]
			{
				TestTrue(TEXT("No segments"), Model->GetSegmentSpaces()->Get().IsEmpty());
			});
		});

		Describe("Pins", [this]
		{
			It("Don't pin a space twice, or a space that isn't listed", [this]
			{
				RegisterNumberedSpaces(2);
				Model->Pin(GetNumberedRef(1));
				Model->Pin(GetNumberedRef(1));
				Model->Pin(GetNumberedRef(9));

				TestTrue(TEXT("Pinned once"), Model->GetPinnedSpaces()->Get() == FFeatureSpaceModel::FPins{ GetNumberedRef(1) });
			});

			It("Go when their space is deleted, and with it when it is moved", [this]
			{
				Model->SetStore(Store);
				RegisterNumberedSpaces(2);
				Model->SaveAs(GetNumberedRef(0), FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Mine = GetActiveRef();
				Model->SaveAs(Mine, FText::FromString(TEXT("Other")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Other = GetActiveRef();
				Model->Pin(Mine);
				Model->Pin(GetNumberedRef(1));
				Model->Pin(Other);

				Model->Move(Mine, EFeatureSpaceLocation::ProjectLocal);
				const FFeatureSpaceRef Moved{ .SpaceId = Mine.SpaceId, .Location = EFeatureSpaceLocation::ProjectLocal };
				TestTrue(TEXT("The pin moved with the space, in its place"), Model->GetPinnedSpaces()->Get() == FFeatureSpaceModel::FPins{ Moved, GetNumberedRef(1), Other });

				Model->Delete(Other);
				TestTrue(TEXT("The deleted space's pin went"), Model->GetPinnedSpaces()->Get() == FFeatureSpaceModel::FPins{ Moved, GetNumberedRef(1) });
			});
		});

		Describe("Icons", [this]
		{
			It("Shows a space without an icon with the icon of what it came from, or a generic one", [this]
			{
				const FSlateIcon Icon(FAppStyle::GetAppStyleSetName(), "Icons.Layout");
				FFeatureSpaceDefinition BuiltIn = MakeSpace(SpaceId, MakeLayout({ TabA }));
				BuiltIn.Icon = Icon;
				Model->RegisterSpace(BuiltIn);

				FFeatureSpaceDefinition Saved = MakeSpace(OtherSpaceId, MakeLayout({ TabA }));
				Saved.Location = EFeatureSpaceLocation::User;
				Saved.BasedOn = SpaceId;
				Model->RegisterSpace(Saved);

				FFeatureSpaceDefinition Orphan = MakeSpace(TEXT("SpaceModelSpec.Orphan"), MakeLayout({ TabA }));
				Orphan.Location = EFeatureSpaceLocation::User;
				Model->RegisterSpace(Orphan);

				TestTrue(TEXT("The saved space has its base's icon"), GetSummary(Saved.GetRef()).Icon == Icon);
				TestTrue(TEXT("A space based on nothing has the generic icon"), GetSummary(Orphan.GetRef()).Icon == FSlateIcon(FAppStyle::GetAppStyleSetName(), "MainFrame.LoadLayout"));
			});

			It("Offers the icon choices, then the spaces' icons that aren't among them", [this]
			{
				const FName AppStyle = FAppStyle::GetAppStyleSetName();
				const FSlateIcon Star(AppStyle, "Icons.Star");
				const FSlateIcon Layout(AppStyle, "Icons.Layout");
				const FSlateIcon Search(AppStyle, "Icons.Search");
				Model->SetIconChoices({ Star, Layout });

				FFeatureSpaceDefinition BuiltIn = MakeSpace(SpaceId, MakeLayout({ TabA }));
				BuiltIn.Icon = Layout;
				Model->RegisterSpace(BuiltIn);

				FFeatureSpaceDefinition Saved = MakeSpace(OtherSpaceId, MakeLayout({ TabA }));
				Saved.Location = EFeatureSpaceLocation::User;
				Saved.Icon = Search;
				Model->RegisterSpace(Saved);

				FFeatureSpaceDefinition NoIcon = MakeSpace(TEXT("SpaceModelSpec.NoIcon"), MakeLayout({ TabA }));
				NoIcon.Location = EFeatureSpaceLocation::User;
				Model->RegisterSpace(NoIcon);

				const TArray<FSlateIcon> Offered = Model->GetOfferedIcons();
				if (TestEqual(TEXT("Three icons are offered"), Offered.Num(), 3))
				{
					TestTrue(TEXT("The choices come first, in order"), Offered[0] == Star && Offered[1] == Layout);
					TestTrue(TEXT("Then the saved space's icon"), Offered[2] == Search);
				}
			});

			It("Keeps a saved space with the icon it is given", [this]
			{
				const FSlateIcon Icon(FAppStyle::GetAppStyleSetName(), "Icons.Star");
				Model->SetStore(Store);
				StartInSpace();
				Model->SaveAs(GetActiveRef(), FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Saved = GetActiveRef();
				TestTrue(TEXT("The saved space's icon can be changed"), GetActiveCapabilities().bCanChangeIcon);
				Store->Written.Reset();

				Model->SetIcon(Saved, Icon);

				if (TestEqual(TEXT("One space was written"), Store->Written.Num(), 1))
				{
					TestTrue(TEXT("It is the saved space"), Store->Written[0].GetRef() == Saved);
					TestTrue(TEXT("It has the icon"), Store->Written[0].Icon == Icon);
				}
				TestTrue(TEXT("The space is shown with the icon"), GetSummary(Saved).Icon == Icon);
				TestTrue(TEXT("It is still the active space"), GetActiveRef() == Saved);

				Model->SetIcon(Saved, Icon);

				TestEqual(TEXT("The same icon again writes nothing"), Store->Written.Num(), 1);
			});

			It("Doesn't change the icon of a built-in or a customization", [this]
			{
				const FSlateIcon Icon(FAppStyle::GetAppStyleSetName(), "Icons.Star");
				Model->SetStore(Store);
				StartInSpace();
				TestFalse(TEXT("The built-in's icon can't be changed"), GetActiveCapabilities().bCanChangeIcon);

				Model->SetIcon(GetActiveRef(), Icon);

				TestEqual(TEXT("Nothing was written for the built-in"), Store->Written.Num(), 0);

				ArrangeWithTabBClosed();
				Model->Save(GetActiveRef());
				Store->Written.Reset();
				TestFalse(TEXT("The customization's icon can't be changed"), GetActiveCapabilities().bCanChangeIcon);

				Model->SetIcon(GetActiveRef(), Icon);

				TestEqual(TEXT("Nothing was written for the customization"), Store->Written.Num(), 0);
			});

			It("Shows a saved space whose icon is cleared with its base's icon", [this]
			{
				const FSlateIcon BaseIcon(FAppStyle::GetAppStyleSetName(), "Icons.Layout");
				Model->SetStore(Store);
				FFeatureSpaceDefinition BuiltIn = MakeSpace(SpaceId, MakeLayout({ TabA, TabB }));
				BuiltIn.Icon = BaseIcon;
				Model->RegisterSpace(BuiltIn);
				Model->StartInBestSpace();
				Model->SaveAs(GetActiveRef(), FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Saved = GetActiveRef();
				Model->SetIcon(Saved, FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Star"));

				Model->SetIcon(Saved, FSlateIcon());

				TestTrue(TEXT("The space is shown with its base's icon"), GetSummary(Saved).Icon == BaseIcon);
			});
		});

		Describe("Narrow widths", [this]
		{
			// Three segments of 30 wide with their icons only, 80 with their names, the second active, and a dropdown of 20.
			const auto MakeSegments = []
			{
				TArray<SFeatureSpaceSegmentBar::FSegment> Segments;
				for (int32 Index = 0; Index < 3; ++Index)
				{
					Segments.Add(SFeatureSpaceSegmentBar::FSegment{ .Widget = SNullWidget::NullWidget, .CompactWidth = 30.0f, .FullWidth = 80.0f, .bActive = Index == 1 });
				}
				return Segments;
			};

			It("Shows every name while they all fit", [this, MakeSegments]
			{
				bool bShowNames = false;
				const TBitArray<> Shown = SFeatureSpaceSegmentBar::GetShownSegments(MakeSegments(), 20.0f, 260.0f, bShowNames);
				TestTrue(TEXT("Names shown"), bShowNames);
				TestEqual(TEXT("Every segment shown"), Shown.CountSetBits(), 3);
			});

			It("Drops every name at once before any segment", [this, MakeSegments]
			{
				bool bShowNames = true;
				const TBitArray<> Shown = SFeatureSpaceSegmentBar::GetShownSegments(MakeSegments(), 20.0f, 259.0f, bShowNames);
				TestFalse(TEXT("Names dropped"), bShowNames);
				TestEqual(TEXT("Every segment shown"), Shown.CountSetBits(), 3);
			});

			It("Then leaves out segments from the right, but never the active one", [this, MakeSegments]
			{
				bool bShowNames = true;
				TBitArray<> Shown = SFeatureSpaceSegmentBar::GetShownSegments(MakeSegments(), 20.0f, 85.0f, bShowNames);
				TestTrue(TEXT("The last segment is left out first"), Shown[0] && Shown[1] && !Shown[2]);

				Shown = SFeatureSpaceSegmentBar::GetShownSegments(MakeSegments(), 20.0f, 10.0f, bShowNames);
				TestTrue(TEXT("Only the active segment is left"), !Shown[0] && Shown[1] && !Shown[2]);
			});
		});

		Describe("A space that isn't active", [this]
		{
			It("Has capabilities of its own", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				const FFeatureSpaceRef BuiltIn = GetActiveRef();
				Model->SaveAs(BuiltIn, FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Saved = GetActiveRef();

				TestTrue(TEXT("The saved space, which is active, can be renamed and deleted"), GetSummary(Saved).Capabilities.bCanRenameAndDelete);
				TestFalse(TEXT("The built-in, which isn't, can't"), GetSummary(BuiltIn).Capabilities.bCanRenameAndDelete);
				TestTrue(TEXT("The built-in can be saved as a new space"), GetSummary(BuiltIn).Capabilities.bCanSaveAs);
				TestFalse(TEXT("The built-in has nothing to revert"), GetSummary(BuiltIn).Capabilities.bCanRevert);
			});

			It("Can be reverted", [this]
			{
				StartInSpace();
				const FFeatureSpaceRef First = GetActiveRef();
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabA })));
				ArrangeWithTabBClosed();
				Model->Select(FFeatureSpaceRef{ .SpaceId = OtherSpaceId });
				TestTrue(TEXT("The first space can be reverted while another is active"), GetSummary(First).Capabilities.bCanRevert);

				Model->Revert(First);

				TestFalse(TEXT("The first space isn't modified"), GetSummary(First).bModified);
				TestTrue(TEXT("The other space is still active"), GetActiveRef().SpaceId == OtherSpaceId);
			});

			It("Can be saved, which leaves the active space alone", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				const FFeatureSpaceRef First = GetActiveRef();
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabA })));
				ArrangeWithTabBClosed();
				Model->Select(FFeatureSpaceRef{ .SpaceId = OtherSpaceId });
				TestTrue(TEXT("The first space can be saved while another is active"), GetSummary(First).Capabilities.bCanSave);

				Model->Save(First);

				TestEqual(TEXT("One space was written"), Store->Written.Num(), 1);
				TestTrue(TEXT("The other space is still active"), GetActiveRef().SpaceId == OtherSpaceId);
				const FFeatureSpaceSummary Customization = GetSummary(FFeatureSpaceRef{ .SpaceId = SpaceId, .Location = EFeatureSpaceLocation::User });
				TestTrue(TEXT("The first space is listed as customized"), Customization.Ref.IsSet() && Customization.bCustomized);
				TestFalse(TEXT("It isn't modified"), Customization.bModified);
			});

			It("Can be deleted, which leaves the active space alone", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				const FFeatureSpaceRef BuiltIn = GetActiveRef();
				Model->SaveAs(BuiltIn, FText::FromString(TEXT("Mine")), EFeatureSpaceLocation::User);
				const FFeatureSpaceRef Saved = GetActiveRef();
				Model->Select(BuiltIn);

				Model->Delete(Saved);

				TestTrue(TEXT("The saved space was deleted through the store"), Store->Removed.Contains(Saved));
				TestTrue(TEXT("The built-in is still active"), GetActiveRef() == BuiltIn);
				TestEqual(TEXT("Only the built-in is listed"), Model->GetListedSpaces()->Get().Num(), 1);
			});

			It("Becomes active only when it was saved as from the active space", [this]
			{
				Model->SetStore(Store);
				StartInSpace();
				const FFeatureSpaceRef First = GetActiveRef();
				Model->RegisterSpace(MakeSpace(OtherSpaceId, MakeLayout({ TabA })));

				Model->SaveAs(FFeatureSpaceRef{ .SpaceId = OtherSpaceId }, FText::FromString(TEXT("From Other")), EFeatureSpaceLocation::User);

				TestTrue(TEXT("The first space is still active"), GetActiveRef() == First);
				TestEqual(TEXT("The new space is listed"), Model->GetListedSpaces()->Get().Num(), 3);
			});
		});
	}
}

#endif // WITH_AUTOMATION_TESTS
