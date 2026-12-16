// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Sound/SoundWave.h"
#include "SoundContainer.h"
#include "SoundContainerCardModel.h"
#include "SoundContainerEditorHooks.h"
#include "SoundContainerEditSource.h"
#include "SSoundContainerWidgets.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"


namespace UE::SoundContainer::Editor::Test
{
	namespace SoundContainerEditorHooksTestPrivate
	{
		USoundWave* MakeWave(float Seconds)
		{
			USoundWave* Wave = NewObject<USoundWave>(GetTransientPackage());
			Wave->Duration = Seconds;
			return Wave;
		}

		// A source over a container in memory that nothing may write, enough for a lane to draw it.
		class FReadOnlySource final : public FSoundContainerEditSource
		{
		public:
			explicit FReadOnlySource(const FSoundContainer& InSounds)
				: Sounds(InSounds)
			{
			}

			virtual TOptional<CardModel::FContainerView> FindContainerView() const override
			{
				return CardModel::FContainerView(Sounds);
			}

			virtual bool IsReadOnly() const override
			{
				return true;
			}

			virtual TUniquePtr<ISoundContainerEdit> BeginEdit(const FText& Description) const override
			{
				return nullptr;
			}

		private:
			const FSoundContainer& Sounds;
		};

		// A preview that plays nothing and counts what the lanes ask of it.
		class FCountingPreview final : public ISoundContainerPreview
		{
		public:
			virtual int32 Play(const FSoundContainer& Sounds, int32 EntryIndex) override
			{
				++NumPlays;
				LastEntryIndex = EntryIndex;
				bIsPlaying = true;
				return 7;
			}

			virtual bool IsPlaying(int32 PreviewId) const override
			{
				return bIsPlaying && PreviewId == 7;
			}

			virtual void Update(int32 PreviewId, const FSoundContainer& Sounds) override
			{
			}

			virtual void Stop() override
			{
				++NumStops;
				bIsPlaying = false;
			}

			int32 NumPlays = 0;
			int32 NumStops = 0;
			int32 LastEntryIndex = INDEX_NONE;
			bool bIsPlaying = false;
		};
	} // namespace SoundContainerEditorHooksTestPrivate

	TEST_CLASS_WITH_FLAGS(SoundContainerEditorHooksTest, "Audio.SoundContainer.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(RulesRegisteredForAHolderApplyToItAndWhatDerivesFromItUntilRemoved)
		{
			// Any UStruct can hold a container; the selector modes stand in for a holder and the types that derive from it.
			const UStruct& Holder = *FSoundContainerMode_Selector::StaticStruct();
			const UStruct& Derived = *FSoundContainerMode_Random::StaticStruct();
			const FName ContainerPath = "Inner.Sounds";
			const FSoundContainerRules Rules{ .bAppliesRelease = false };
			const FSoundContainerRules DerivedRules{ .bAppliesWindowEnd = false };

			// If an assertion ends the test early, then the registrations still go, since the registry would otherwise keep
			// pointers to these locals.
			ON_SCOPE_EXIT
			{
				UnregisterRules(Derived, ContainerPath, DerivedRules);
				UnregisterRules(Holder, ContainerPath, Rules);
			};

			// Without a registration, every holder takes the default rules.
			ASSERT_THAT(IsTrue(&FindRules(Holder, ContainerPath) == &GetDefaultRules()));

			RegisterRules(Holder, ContainerPath, Rules);
			ASSERT_THAT(IsTrue(&FindRules(Holder, ContainerPath) == &Rules));
			ASSERT_THAT(IsTrue(&FindRules(Derived, ContainerPath) == &Rules));

			// Another path, or a UStruct the holder derives from, takes none of it.
			ASSERT_THAT(IsTrue(&FindRules(Holder, "Sounds") == &GetDefaultRules()));
			ASSERT_THAT(IsTrue(&FindRules(*FSoundContainerMode::StaticStruct(), ContainerPath) == &GetDefaultRules()));

			// A registration of the derived type's own comes before its parent's.
			RegisterRules(Derived, ContainerPath, DerivedRules);
			ASSERT_THAT(IsTrue(&FindRules(Derived, ContainerPath) == &DerivedRules));
			ASSERT_THAT(IsTrue(&FindRules(Holder, ContainerPath) == &Rules));

			UnregisterRules(Derived, ContainerPath, DerivedRules);
			UnregisterRules(Holder, ContainerPath, Rules);
			ASSERT_THAT(IsTrue(&FindRules(Holder, ContainerPath) == &GetDefaultRules()));
			ASSERT_THAT(IsTrue(&FindRules(Derived, ContainerPath) == &GetDefaultRules()));
		}

		TEST_METHOD(AUStructInsideAnotherUObjectTakesTheDefaultRules)
		{
			// A UFunction sits inside its class, as the one that holds a Blueprint function's local variables does, so it has no
			// path name to find a registration by.
			const UFunction* Function = nullptr;
			for (TObjectIterator<UFunction> FunctionIt; FunctionIt && !Function; ++FunctionIt)
			{
				if (FunctionIt->GetOuter() != FunctionIt->GetPackage())
				{
					Function = *FunctionIt;
				}
			}
			ASSERT_THAT(IsNotNull(Function));
			CA_ASSUME(Function);
			ASSERT_THAT(IsTrue(&FindRules(*Function, "Sounds") == &GetDefaultRules()));
		}

		TEST_METHOD(RemovingRulesThatAnotherRegistrationReplacedLeavesTheReplacement)
		{
			const UStruct& Holder = *FSoundContainerMode_Selector::StaticStruct();
			const FName ContainerPath = "Inner.Sounds";
			const FSoundContainerRules Replaced{ .bAppliesRelease = false };
			const FSoundContainerRules Replacement{ .bAppliesFadeOut = false };
			ON_SCOPE_EXIT
			{
				UnregisterRules(Holder, ContainerPath, Replacement);
				UnregisterRules(Holder, ContainerPath, Replaced);
			};

			// A module that registered rules a later registration replaced removes its own only, which is gone already.
			RegisterRules(Holder, ContainerPath, Replaced);
			RegisterRules(Holder, ContainerPath, Replacement);
			UnregisterRules(Holder, ContainerPath, Replaced);
			ASSERT_THAT(IsTrue(&FindRules(Holder, ContainerPath) == &Replacement));

			UnregisterRules(Holder, ContainerPath, Replacement);
			ASSERT_THAT(IsTrue(&FindRules(Holder, ContainerPath) == &GetDefaultRules()));
		}

		TEST_METHOD(TheDefaultRulesNameTheBuiltInPlaybackValuesAndApplyEveryOne)
		{
			const FSoundContainerRules& Rules = GetDefaultRules();

			// The built-in playback values, every one of them applied.
			ASSERT_THAT(IsTrue(Rules.ContainerDataType == FSoundContainerPlaybackData::StaticStruct()));
			ASSERT_THAT(IsTrue(Rules.EntryDataType == FSoundContainerEntryPlaybackData::StaticStruct()));
			ASSERT_THAT(IsTrue(Rules.bAppliesWindowEnd && Rules.bAppliesFadeOut && Rules.bAppliesRelease));

			// A container no binding reaches plays under them.
			FSoundContainer Sounds;
			ASSERT_THAT(IsTrue(CardModel::FContainerView(Sounds).Rules == &Rules));
		}

		TEST_METHOD(ALaneHasAPlayButtonOnlyWhileAPreviewIsRegistered)
		{
			using namespace SoundContainerEditorHooksTestPrivate;

			// The preview the editor registered, set aside for the test and put back after it.
			const TSharedPtr<ISoundContainerPreview> RegisteredPreview = FindPreview();
			if (RegisteredPreview.IsValid())
			{
				UnregisterPreview(RegisteredPreview.ToSharedRef());
			}
			ON_SCOPE_EXIT
			{
				if (RegisteredPreview.IsValid())
				{
					RegisterPreview(RegisteredPreview.ToSharedRef());
				}
			};

			FSoundContainer Sounds;
			USoundWave* Wave = MakeWave(1.0f);
			Sounds.SoundData.AddDefaulted_GetRef().SoundWave = Wave;
			const TSharedRef<FSoundContainerEditSource> Source = MakeShared<FReadOnlySource>(Sounds);

			// With no preview, nothing could play the wave, so the lane has no Play button, and its toggle plays nothing.
			ASSERT_THAT(IsFalse(FindPreview().IsValid()));
			const TSharedRef<SSoundContainerLane> LaneWithoutPreview = SNew(SSoundContainerLane, Source, *Wave);
			ASSERT_THAT(IsFalse(LaneWithoutPreview->HasPlayButton()));
			LaneWithoutPreview->TogglePreview();

			// With one, the lane has the button, and the toggle plays the lane's entry through it, then stops it.
			const TSharedRef<FCountingPreview> Preview = MakeShared<FCountingPreview>();
			RegisterPreview(Preview);
			ON_SCOPE_EXIT
			{
				UnregisterPreview(Preview);
			};
			const TSharedRef<SSoundContainerLane> LaneWithPreview = SNew(SSoundContainerLane, Source, *Wave);
			ASSERT_THAT(IsTrue(LaneWithPreview->HasPlayButton()));
			ASSERT_THAT(IsFalse(LaneWithoutPreview->HasPlayButton()));
			LaneWithPreview->TogglePreview();
			ASSERT_THAT(AreEqual(1, Preview->NumPlays));
			ASSERT_THAT(AreEqual(0, Preview->LastEntryIndex));
			LaneWithPreview->TogglePreview();
			ASSERT_THAT(AreEqual(1, Preview->NumStops));
			ASSERT_THAT(AreEqual(1, Preview->NumPlays));
		}
	};
} // namespace UE::SoundContainer::Editor::Test
