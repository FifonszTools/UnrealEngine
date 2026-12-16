// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "Containers/Array.h"
#include "DetailWidgetRow.h"
#include "IDetailTreeNode.h"
#include "IPropertyRowGenerator.h"
#include "IPropertyTypeCustomization.h"
#include "Misc/Optional.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "SoundContainer.h"
#include "SoundContainerCardModel.h"
#include "SoundContainerCustomization.h"
#include "SoundContainerEditorHooks.h"
#include "SoundContainerEditSource.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"


namespace UE::SoundContainer::Editor::Test
{
	namespace SoundContainerEditingTestPrivate
	{
		USoundWave* MakeWave(float Seconds)
		{
			USoundWave* Wave = NewObject<USoundWave>(GetTransientPackage());
			Wave->Duration = Seconds;
			return Wave;
		}

		CardModel::FKnobTarget MakeTarget(CardModel::EKnob Knob, int32 EntryIndex)
		{
			return CardModel::FKnobTarget{ .Knob = Knob, .EntryIndex = EntryIndex };
		}

		// Lays a container's row out as its name alone, with no rows of its own, so a test builds none of the container's
		// widgets, and keeps the handle the row is built over in CapturedHandle.
		class FBareLayout final : public IPropertyTypeCustomization
		{
		public:
			explicit FBareLayout(const TSharedRef<TSharedPtr<IPropertyHandle>>& InCapturedHandle)
				: CapturedHandle(InCapturedHandle)
			{
			}

			virtual void CustomizeHeader(TSharedRef<IPropertyHandle> PropertyHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& Utils) override
			{
				*CapturedHandle = PropertyHandle;
				HeaderRow.NameContent()
				[
					PropertyHandle->CreatePropertyNameWidget()
				];
			}

			virtual void CustomizeChildren(TSharedRef<IPropertyHandle> PropertyHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& Utils) override
			{
			}

		private:
			TSharedRef<TSharedPtr<IPropertyHandle>> CapturedHandle;
		};

		TSharedPtr<IPropertyHandle> FindHandle(const TArray<TSharedRef<IDetailTreeNode>>& Nodes, FName PropertyName)
		{
			for (const TSharedRef<IDetailTreeNode>& Node : Nodes)
			{
				const TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle();
				if (Handle.IsValid() && Handle->GetProperty() && Handle->GetProperty()->GetFName() == PropertyName)
				{
					return Handle;
				}

				TArray<TSharedRef<IDetailTreeNode>> Children;
				Node->GetChildren(Children, true /* bInIgnoreVisibility */);
				if (const TSharedPtr<IPropertyHandle> ChildHandle = FindHandle(Children, PropertyName))
				{
					return ChildHandle;
				}
			}
			return nullptr;
		}

		// The name of the container the bag of a test's FShownContext holds.
		const FName SoundsName = "Sounds";

		// A property bag in memory holding a container, shown as a details panel shows it, with the handle of the container, so
		// a test edits the container through FPropertySoundContainerSource as the panel's rows do. The handle notifies the
		// change types it sends into ChangeTypes.
		struct FShownContext
		{
			FShownContext()
				: Bag(MakeBag())
				, Scope(MakeShared<FStructOnScope>(Bag.GetPropertyBagStruct(), Bag.GetMutableValue().GetMemory()))
				, Generator(FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor").CreatePropertyRowGenerator(FPropertyRowGeneratorArgs()))
			{
				const TSharedRef<TSharedPtr<IPropertyHandle>> CapturedHandle = MakeShared<TSharedPtr<IPropertyHandle>>();
				Generator->RegisterInstancedCustomPropertyTypeLayout(FSoundContainer::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateLambda([CapturedHandle]()
				{
					return MakeShared<FBareLayout>(CapturedHandle);
				}));
				Generator->SetStructure(Scope);

				SoundsHandle = FindHandle(Generator->GetRootTreeNodes(), SoundsName);
				if (!SoundsHandle.IsValid())
				{
					SoundsHandle = *CapturedHandle;
				}
				if (SoundsHandle.IsValid())
				{
					Source = MakeShared<FPropertySoundContainerSource>(SoundsHandle.ToSharedRef());
					SoundsHandle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda([this](const FPropertyChangedEvent& Event)
					{
						ChangeTypes.Add(Event.ChangeType);
					}));
				}
			}

			FSoundContainer& GetSounds()
			{
				return *Bag.GetValueStruct<FSoundContainer>(SoundsName).GetValue();
			}

			static FInstancedPropertyBag MakeBag()
			{
				FInstancedPropertyBag NewBag;
				NewBag.AddProperty(SoundsName, EPropertyBagPropertyType::Struct, FSoundContainer::StaticStruct());
				return NewBag;
			}

			// The bag the scope shows, which must stay where it is while the scope points into it.
			FInstancedPropertyBag Bag;
			TSharedRef<FStructOnScope> Scope;
			TSharedRef<IPropertyRowGenerator> Generator;
			TSharedPtr<IPropertyHandle> SoundsHandle;
			TSharedPtr<FPropertySoundContainerSource> Source;
			TArray<EPropertyChangeType::Type> ChangeTypes;
		};
	} // namespace SoundContainerEditingTestPrivate

	TEST_CLASS_WITH_FLAGS(SoundContainerEditingTest, "Audio.SoundContainer.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(AContainerNoHostHoldsTakesNoBindingUnderTheDefaultRules)
		{
			using namespace CardModel;
			using namespace SoundContainerEditingTestPrivate;

			FSoundContainer Sounds;
			Sounds.SoundData.AddDefaulted_GetRef().SoundWave = MakeWave(2.0f);
			const FContainerView View(Sounds);

			// No host holds the container, so nothing in it reads as bound, and it plays under the default rules, which apply
			// every value a card shows.
			ASSERT_THAT(IsTrue(View.ContainerPath.IsNone()));
			ASSERT_THAT(IsTrue(View.Rules == &GetDefaultRules()));
			ASSERT_THAT(IsFalse(IsContainerBound(View)));
			ASSERT_THAT(IsFalse(IsEntryBound(View, 0)));
			ASSERT_THAT(IsFalse(IsSoundBound(View)));
			for (const EKnob Knob : { EKnob::Volume, EKnob::Pitch, EKnob::LowPass, EKnob::HighPass, EKnob::Attack, EKnob::Decay, EKnob::Release, EKnob::Start, EKnob::Stop })
			{
				ASSERT_THAT(IsTrue(IsKnobAppliedByRules(View, Knob)));
				ASSERT_THAT(IsFalse(IsKnobBound(View, MakeTarget(Knob, 0))));
				ASSERT_THAT(IsFalse(IsKnobHeldAtDefault(View, MakeTarget(Knob, 0))));
			}
		}

		TEST_METHOD(APropertySourceKnobEditWritesTheContainerAndNotifiesOnce)
		{
			using namespace CardModel;
			using namespace SoundContainerEditingTestPrivate;

			FShownContext Shown;
			ASSERT_THAT(IsTrue(Shown.Source.IsValid()));
			Shown.GetSounds().SoundData.AddDefaulted_GetRef().SoundWave = MakeWave(2.0f);

			const TOptional<FContainerView> Action = Shown.Source->FindContainerView();
			ASSERT_THAT(IsTrue(Action.IsSet() && &Action->Sounds == &Shown.GetSounds()));
			ASSERT_THAT(IsFalse(Shown.Source->IsReadOnly()));

			// One edit, closed by one ValueSet change.
			const FKnobTarget Attack = MakeTarget(EKnob::Attack, 0);
			Shown.Source->SetKnobValue(Attack, GetKnobSpec(EKnob::Attack, 2.0f), 0.5f);
			ASSERT_THAT(IsTrue(ReadKnobValue(Shown.GetSounds(), Attack) == 0.5f));
			ASSERT_THAT(AreEqual(1, Shown.ChangeTypes.Num()));
			ASSERT_THAT(IsTrue(Shown.ChangeTypes[0] == EPropertyChangeType::ValueSet));

			// The value it holds already writes nothing, and sends nothing.
			Shown.Source->SetKnobValue(Attack, GetKnobSpec(EKnob::Attack, 2.0f), 0.5f);
			ASSERT_THAT(AreEqual(1, Shown.ChangeTypes.Num()));

			// Randomizing, its offset and a reset each make one edit of their own, as on the card.
			const FKnobTarget SharedPitch = MakeTarget(EKnob::Pitch, INDEX_NONE);
			Shown.Source->SetKnobRandomized(SharedPitch, true);
			Shown.Source->SetKnobRandomOffset(SharedPitch, 2.0f);
			ASSERT_THAT(IsTrue(IsKnobRandomized(Shown.GetSounds(), SharedPitch)));
			ASSERT_THAT(IsTrue(ReadKnobRandomOffset(Shown.GetSounds(), SharedPitch) == 2.0f));
			Shown.Source->ResetKnob(SharedPitch, GetKnobSpec(EKnob::Pitch, 2.0f));
			ASSERT_THAT(IsFalse(IsKnobRandomized(Shown.GetSounds(), SharedPitch)));
			ASSERT_THAT(IsTrue(ReadKnobRandomOffset(Shown.GetSounds(), SharedPitch) == 0.0f));
			ASSERT_THAT(AreEqual(4, Shown.ChangeTypes.Num()));
		}

		TEST_METHOD(APropertySourceDragIsOneEditOfInteractiveSteps)
		{
			using namespace CardModel;
			using namespace SoundContainerEditingTestPrivate;

			FShownContext Shown;
			ASSERT_THAT(IsTrue(Shown.Source.IsValid()));
			Shown.GetSounds().SoundData.AddDefaulted_GetRef().SoundWave = MakeWave(2.0f);

			// Each step of the drag goes out as an Interactive change, so a collection parameter's audition follows it, and its
			// release closes the one edit with a ValueSet.
			const FKnobTarget SharedVolume = MakeTarget(EKnob::Volume, INDEX_NONE);
			const FKnobSpec Spec = GetKnobSpec(EKnob::Volume, 2.0f);
			Shown.Source->DragKnobValue(SharedVolume, Spec, -6.0f);
			ASSERT_THAT(IsTrue(Shown.Source->IsDragging()));
			ASSERT_THAT(IsTrue(Shown.Source->GetDragStartValue(SharedVolume) == 0.0f));
			Shown.Source->DragKnobValue(SharedVolume, Spec, -12.0f);
			ASSERT_THAT(IsTrue(ReadKnobValue(Shown.GetSounds(), SharedVolume) == -12.0f));
			Shown.Source->EndDrag();
			ASSERT_THAT(IsFalse(Shown.Source->IsDragging()));

			ASSERT_THAT(AreEqual(3, Shown.ChangeTypes.Num()));
			ASSERT_THAT(IsTrue(Shown.ChangeTypes[0] == EPropertyChangeType::Interactive));
			ASSERT_THAT(IsTrue(Shown.ChangeTypes[1] == EPropertyChangeType::Interactive));
			ASSERT_THAT(IsTrue(Shown.ChangeTypes[2] == EPropertyChangeType::ValueSet));

			// A press that moves nothing opens no edit.
			Shown.Source->DragKnobValue(SharedVolume, Spec, -12.0f);
			ASSERT_THAT(IsFalse(Shown.Source->IsDragging()));
			Shown.Source->EndDrag();
			ASSERT_THAT(AreEqual(3, Shown.ChangeTypes.Num()));

			// An offset drag sets the random offset rather than the value, and turns randomizing on, in its one edit.
			ASSERT_THAT(IsTrue(Shown.Source->BeginKnobOffsetDrag(SharedVolume, Spec)));
			Shown.Source->DragKnobOffset(SharedVolume, Spec, KnobValueToArcPosition(Spec, -6.0f));
			Shown.Source->EndDrag();
			ASSERT_THAT(IsTrue(ReadKnobValue(Shown.GetSounds(), SharedVolume) == -12.0f));
			ASSERT_THAT(IsTrue(IsKnobRandomized(Shown.GetSounds(), SharedVolume)));
			ASSERT_THAT(IsTrue(ReadKnobRandomOffset(Shown.GetSounds(), SharedVolume) > 0.0f));
			ASSERT_THAT(AreEqual(5, Shown.ChangeTypes.Num()));
		}

		TEST_METHOD(APropertySourcesLoopToggleSetsThePlaybackMode)
		{
			using namespace SoundContainerEditingTestPrivate;

			FShownContext Shown;
			ASSERT_THAT(IsTrue(Shown.Source.IsValid()));
			Shown.GetSounds().SoundData.AddDefaulted_GetRef().SoundWave = MakeWave(2.0f);

			Shown.Source->SetPlaybackMode(ESoundContainerPlaybackMode::Loop);
			ASSERT_THAT(IsTrue(Shown.GetSounds().PlaybackMode == ESoundContainerPlaybackMode::Loop));
			Shown.Source->SetPlaybackMode(ESoundContainerPlaybackMode::Loop);
			ASSERT_THAT(AreEqual(1, Shown.ChangeTypes.Num()));

			// A loop leaves out the window's end and the fade out to it, which the knobs then gray out.
			ASSERT_THAT(IsFalse(Shown.Source->CanEditKnob(CardModel::FKnobTarget{ .Knob = CardModel::EKnob::Stop, .EntryIndex = 0 })));
			ASSERT_THAT(IsTrue(Shown.Source->CanEditKnob(CardModel::FKnobTarget{ .Knob = CardModel::EKnob::Start, .EntryIndex = 0 })));

			// One Shot is the mode's zero value, which the write must still carry.
			Shown.Source->SetPlaybackMode(ESoundContainerPlaybackMode::OneShot);
			ASSERT_THAT(IsTrue(Shown.GetSounds().PlaybackMode == ESoundContainerPlaybackMode::OneShot));
			ASSERT_THAT(AreEqual(2, Shown.ChangeTypes.Num()));
		}

		TEST_METHOD(TheDetailsEditsConformTheModeAndScaleANewWave)
		{
			using namespace CardModel;
			using namespace SoundContainerEditingTestPrivate;

			FShownContext Shown;
			ASSERT_THAT(IsTrue(Shown.Source.IsValid()));
			const FPropertySoundContainerSource& Source = *Shown.Source;
			USoundWave* Wave = MakeWave(2.0f);
			USoundWave* LongWave = MakeWave(4.0f);

			// A Sound picked into an empty container makes its one entry.
			FSoundContainerCustomization::SetSound(Source, Wave);
			ASSERT_THAT(AreEqual(1, Shown.GetSounds().SoundData.Num()));
			ASSERT_THAT(IsTrue(Shown.GetSounds().SoundData[0].SoundWave.Get() == Wave));
			const FKnobTarget Attack = MakeTarget(EKnob::Attack, 0);
			Shown.Source->SetKnobValue(Attack, GetKnobSpec(EKnob::Attack, Wave->Duration), 0.5f);

			// A selector keeps the exact wave, and its values.
			FSoundContainerCustomization::SetMode(Source, *FSoundContainerMode_Random::StaticStruct());
			ASSERT_THAT(IsTrue(Shown.GetSounds().IsMode<FSoundContainerMode_Random>()));
			ASSERT_THAT(AreEqual(1, Shown.GetSounds().SoundData.Num()));
			ASSERT_THAT(IsTrue(ReadKnobValue(Shown.GetSounds(), Attack) == 0.5f));

			// A wave twice as long in its place keeps the fade in where it was on the knob.
			FSoundContainerCustomization::SetEntryWave(Source, 0, LongWave);
			ASSERT_THAT(IsTrue(Shown.GetSounds().SoundData[0].SoundWave.Get() == LongWave));
			ASSERT_THAT(IsTrue(ReadKnobValue(Shown.GetSounds(), Attack) == 1.0f));

			// The container holds exact SoundWaves only, so a procedural wave is refused in place of a wave.
			const int32 ChangeCount = Shown.ChangeTypes.Num();
			FSoundContainerCustomization::SetEntryWave(Source, 0, NewObject<USoundWaveProcedural>(GetTransientPackage()));
			ASSERT_THAT(IsTrue(Shown.GetSounds().SoundData[0].SoundWave.Get() == LongWave));
			ASSERT_THAT(AreEqual(ChangeCount, Shown.ChangeTypes.Num()));

			// Back in Single mode, a clear empties the one entry and keeps it, and on the way into a selector the empty
			// entry, which no play would pick, goes.
			FSoundContainerCustomization::SetMode(Source, *FSoundContainerMode_Single::StaticStruct());
			FSoundContainerCustomization::SetSound(Source, nullptr);
			ASSERT_THAT(IsTrue(Shown.GetSounds().IsMode<FSoundContainerMode_Single>()));
			ASSERT_THAT(AreEqual(1, Shown.GetSounds().SoundData.Num()));
			ASSERT_THAT(IsTrue(Shown.GetSounds().SoundData[0].SoundWave.IsNull()));
			FSoundContainerCustomization::SetMode(Source, *FSoundContainerMode_Shuffle::StaticStruct());
			ASSERT_THAT(IsTrue(Shown.GetSounds().IsMode<FSoundContainerMode_Shuffle>()));
			ASSERT_THAT(AreEqual(0, Shown.GetSounds().SoundData.Num()));

			// Single mode refuses a wave the container does not hold too, and writes nothing.
			FSoundContainerCustomization::SetMode(Source, *FSoundContainerMode_Single::StaticStruct());
			const int32 ChangeCountBeforeProcedural = Shown.ChangeTypes.Num();
			FSoundContainerCustomization::SetSound(Source, NewObject<USoundWaveProcedural>(GetTransientPackage()));
			ASSERT_THAT(AreEqual(ChangeCountBeforeProcedural, Shown.ChangeTypes.Num()));
			ASSERT_THAT(IsTrue(Shown.GetSounds().IsMode<FSoundContainerMode_Single>()));
			ASSERT_THAT(IsTrue(Shown.GetSounds().SoundData.Num() == 1 && Shown.GetSounds().SoundData[0].SoundWave.IsNull()));

			// The mode it has already writes nothing.
			const int32 ChangeCountBeforeSameMode = Shown.ChangeTypes.Num();
			FSoundContainerCustomization::SetMode(Source, *FSoundContainerMode_Single::StaticStruct());
			ASSERT_THAT(AreEqual(ChangeCountBeforeSameMode, Shown.ChangeTypes.Num()));
		}
	};
} // namespace UE::SoundContainer::Editor::Test
