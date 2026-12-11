// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GridSampleGrassRingDetails.h"

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "GridSampleGrassSettings.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailGroup.h"
#include "IDetailPropertyRow.h"
#include "IPropertyTypeCustomization.h"
#include "Input/Reply.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Attribute.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "Styling/SlateTypes.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "GridSampleGrassRingDetails"

namespace
{
	bool ReadBool(const TSharedPtr<IPropertyHandle>& Handle)
	{
		bool bValue = false;
		return Handle.IsValid() && Handle->GetValue(bValue) == FPropertyAccess::Success && bValue;
	}

	/** One row per ring: where it ends, what it draws and how dense it is. Everything else sits underneath. */
	class FGridSampleGrassRingCustomization final : public IPropertyTypeCustomization
	{
	public:
		static TSharedRef<IPropertyTypeCustomization> MakeInstance()
		{
			return MakeShared<FGridSampleGrassRingCustomization>();
		}

		virtual void CustomizeHeader(TSharedRef<IPropertyHandle> RingHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& Utils) override
		{
			const TSharedPtr<IPropertyHandle> End = RingHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, EndCm));
			const TSharedPtr<IPropertyHandle> Content = RingHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, Content));
			const TSharedPtr<IPropertyHandle> OverrideDensity = RingHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, bOverrideDensityScale));
			const TSharedPtr<IPropertyHandle> Density = RingHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, DensityScale));
			if (!End.IsValid() || !Content.IsValid() || !OverrideDensity.IsValid() || !Density.IsValid())
			{
				HeaderRow.NameContent()[RingHandle->CreatePropertyNameWidget()];
				return;
			}
			const int32 RingIndex = RingHandle->GetIndexInArray();
			const FText RingName = RingIndex != INDEX_NONE ? FText::Format(LOCTEXT("RingName", "Ring {0}"), FText::AsNumber(RingIndex + 1)) : RingHandle->GetPropertyDisplayName();
			HeaderRow.NameContent()
			[
				SNew(STextBlock).Text(RingName).Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent().MinDesiredWidth(380.0f).MaxDesiredWidth(600.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SBox).MinDesiredWidth(80.0f).ToolTipText(End->GetToolTipText())[End->CreatePropertyValueWidget()]
				]
				+ SHorizontalBox::Slot().FillWidth(1.4f).Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SBox).MinDesiredWidth(110.0f).ToolTipText(Content->GetToolTipText())[Content->CreatePropertyValueWidget()]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(STextBlock).Text(LOCTEXT("DensityLabel", "Density")).ToolTipText(Density->GetToolTipText()).Font(IDetailLayoutBuilder::GetDetailFont())
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SBox).ToolTipText(OverrideDensity->GetToolTipText())[OverrideDensity->CreatePropertyValueWidget()]
				]
				+ SHorizontalBox::Slot().FillWidth(0.8f)
				[
					SNew(SBox).MinDesiredWidth(60.0f).ToolTipText(Density->GetToolTipText())
					.IsEnabled_Lambda([OverrideDensity]() { return ReadBool(OverrideDensity); })
					[
						Density->CreatePropertyValueWidget()
					]
				]
			];
		}

		virtual void CustomizeChildren(TSharedRef<IPropertyHandle> RingHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& Utils) override
		{
			uint32 NumChildren = 0;
			RingHandle->GetNumChildren(NumChildren);
			for (uint32 ChildIndex = 0; ChildIndex < NumChildren; ++ChildIndex)
			{
				const TSharedPtr<IPropertyHandle> ChildPtr = RingHandle->GetChildHandle(ChildIndex);
				if (!ChildPtr.IsValid() || !ChildPtr->GetProperty())
				{
					continue;
				}
				const TSharedRef<IPropertyHandle> Child = ChildPtr.ToSharedRef();
				const FName Name = Child->GetProperty()->GetFName();
				// These already sit in the ring's own row.
				if (Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, EndCm) || Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, Content) || Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, DensityScale) || Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, bOverrideDensityScale))
				{
					continue;
				}
				if (Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, BoundaryJitterCm))
				{
					AddJitterRow(Child, ChildBuilder);
					continue;
				}
				ChildBuilder.AddProperty(Child);
			}
		}

	private:
		/** The field's Default Boundary Jitter, so switching a ring to its own value starts from what it was already drawing. */
		static float FindDefaultJitterCm(const TSharedRef<IPropertyHandle>& Jitter)
		{
			for (TSharedPtr<IPropertyHandle> Parent = Jitter->GetParentHandle(); Parent.IsValid(); Parent = Parent->GetParentHandle())
			{
				float DefaultCm = 0.0f;
				const TSharedPtr<IPropertyHandle> Default = Parent->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassLodTuning, RingBoundaryJitterCm));
				if (Default.IsValid() && Default->GetValue(DefaultCm) == FPropertyAccess::Success)
				{
					return FMath::Max(DefaultCm, 0.0f);
				}
			}
			return GridSampleGrassDefaultBoundaryJitterCm;
		}

		/** A negative jitter means "use the default", shown as a checkbox so nobody has to know the magic number. */
		static void AddJitterRow(const TSharedRef<IPropertyHandle>& Jitter, IDetailChildrenBuilder& ChildBuilder)
		{
			const auto UsesDefault = [Jitter]()
			{
				float Value = 0.0f;
				const FPropertyAccess::Result Result = Jitter->GetValue(Value);
				return Result == FPropertyAccess::MultipleValues ? ECheckBoxState::Undetermined : (Result == FPropertyAccess::Success && Value < 0.0f ? ECheckBoxState::Checked : ECheckBoxState::Unchecked);
			};
			ChildBuilder.AddCustomRow(Jitter->GetPropertyDisplayName())
			.PropertyHandleList({ Jitter })
			.NameContent()[Jitter->CreatePropertyNameWidget()]
			.ValueContent().MinDesiredWidth(220.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(SCheckBox)
					.ToolTipText(LOCTEXT("JitterDefaultTip", "Use Default Boundary Jitter for this ring."))
					.IsChecked_Lambda(UsesDefault)
					.OnCheckStateChanged_Lambda([Jitter](ECheckBoxState State) { Jitter->SetValue(State == ECheckBoxState::Checked ? -1.0f : FindDefaultJitterCm(Jitter)); })
					[
						SNew(STextBlock).Text(LOCTEXT("JitterDefault", "Default")).Font(IDetailLayoutBuilder::GetDetailFont())
					]
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					SNew(SBox).IsEnabled_Lambda([UsesDefault]() { return UsesDefault() != ECheckBoxState::Checked; })[Jitter->CreatePropertyValueWidget()]
				]
			];
		}
	};

	/** A quality level says on its own row which rings it draws, and can start its own rings from the default ones. */
	class FGridSampleGrassQualityLevelCustomization final : public IPropertyTypeCustomization
	{
	public:
		static TSharedRef<IPropertyTypeCustomization> MakeInstance()
		{
			return MakeShared<FGridSampleGrassQualityLevelCustomization>();
		}

		virtual void CustomizeHeader(TSharedRef<IPropertyHandle> LevelHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& Utils) override
		{
			Level = LevelHandle;
			OwnRings = LevelHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualityLevel, OverrideRings));
			RingScale = LevelHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualityLevel, RingScale));
			// Quality level -> quality settings -> ring set, which also holds the default rings.
			const TSharedPtr<IPropertyHandle> Settings = LevelHandle->GetParentHandle();
			RingSet = Settings.IsValid() ? Settings->GetParentHandle() : nullptr;
			DefaultRings = RingSet.IsValid() ? RingSet->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassRingSet, Rings)) : nullptr;
			HeaderRow.NameContent()[LevelHandle->CreatePropertyNameWidget()]
			.ValueContent().MinDesiredWidth(220.0f)
			[
				SNew(STextBlock).Text(this, &FGridSampleGrassQualityLevelCustomization::GetSummary).Font(IDetailLayoutBuilder::GetDetailFont())
			];
		}

		virtual void CustomizeChildren(TSharedRef<IPropertyHandle> LevelHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& Utils) override
		{
			uint32 NumChildren = 0;
			LevelHandle->GetNumChildren(NumChildren);
			IDetailGroup* DefaultRingsGroup = nullptr;
			for (uint32 ChildIndex = 0; ChildIndex < NumChildren; ++ChildIndex)
			{
				const TSharedPtr<IPropertyHandle> ChildPtr = LevelHandle->GetChildHandle(ChildIndex);
				if (!ChildPtr.IsValid() || !ChildPtr->GetProperty())
				{
					continue;
				}
				const TSharedRef<IPropertyHandle> Child = ChildPtr.ToSharedRef();
				const FName Name = Child->GetProperty()->GetFName();
				// These two only shape the default rings, so they sit in their own group that greys out once the level has rings of its own.
				if (Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualityLevel, RingScale) || Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualityLevel, bDemoteRings))
				{
					if (!DefaultRingsGroup)
					{
						DefaultRingsGroup = &ChildBuilder.AddGroup(TEXT("DefaultRingsOnly"), LOCTEXT("DefaultRingsOnly", "Settings For Default Rings Only"), true);
						DefaultRingsGroup->HeaderRow()
						.NameContent()[SNew(STextBlock).Text(LOCTEXT("DefaultRingsOnly", "Settings For Default Rings Only")).Font(IDetailLayoutBuilder::GetDetailFont())]
						.ValueContent().MinDesiredWidth(220.0f)[SNew(STextBlock).Text(this, &FGridSampleGrassQualityLevelCustomization::GetDefaultRingsGroupNote).Font(IDetailLayoutBuilder::GetDetailFont())];
					}
					DefaultRingsGroup->AddPropertyRow(Child).IsEnabled(TAttribute<bool>::CreateSP(this, &FGridSampleGrassQualityLevelCustomization::UsesDefaultRings));
					continue;
				}
				ChildBuilder.AddProperty(Child);
				if (Name == GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualityLevel, OverrideRings) && DefaultRings.IsValid())
				{
					ChildBuilder.AddCustomRow(LOCTEXT("CopyDefaultRings", "Copy From Default Rings"))
					.ValueContent().MinDesiredWidth(220.0f)
					[
						SNew(SButton)
						.Text(LOCTEXT("CopyDefaultRings", "Copy From Default Rings"))
						.ToolTipText(LOCTEXT("CopyDefaultRingsTip", "Replaces this quality level's own rings with a copy of the default rings, with this level's Ring Distance Scale and Lower Blade Detail already applied, so the level keeps drawing what it draws now. Empty the list to go back to the default rings."))
						.OnClicked(this, &FGridSampleGrassQualityLevelCustomization::OnCopyDefaultRings)
					];
				}
			}
		}

	private:
		/** INDEX_NONE when the selected fields do not agree on the list. */
		int32 GetNumOwnRings() const
		{
			TArray<const void*> Lists;
			if (!OwnRings.IsValid())
			{
				return 0;
			}
			OwnRings->AccessRawData(Lists);
			int32 NumRings = INDEX_NONE;
			for (const void* List : Lists)
			{
				if (!List)
				{
					continue;
				}
				const int32 Num = static_cast<const TArray<FGridSampleGrassRing>*>(List)->Num();
				// Fields that disagree on having own rings must not read as one or the other.
				if (NumRings != INDEX_NONE && Num != NumRings)
				{
					return INDEX_NONE;
				}
				NumRings = Num;
			}
			return FMath::Max(NumRings, 0);
		}

		FText GetSummary() const
		{
			const int32 NumRings = GetNumOwnRings();
			if (NumRings == INDEX_NONE)
			{
				return LOCTEXT("MixedRings", "Multiple values");
			}
			if (NumRings > 0)
			{
				float EndCm = 0.0f;
				// The panel's rows can trail the list by a frame after a change, so the last row is only read when it exists.
				uint32 NumRows = 0;
				const TSharedPtr<IPropertyHandleArray> Array = OwnRings.IsValid() ? OwnRings->AsArray() : nullptr;
				const TSharedPtr<IPropertyHandle> LastRing = Array.IsValid() && Array->GetNumElements(NumRows) == FPropertyAccess::Success && NumRows >= (uint32)NumRings ? Array->GetElement(NumRings - 1).ToSharedPtr() : nullptr;
				const TSharedPtr<IPropertyHandle> End = LastRing.IsValid() ? LastRing->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, EndCm)) : nullptr;
				if (End.IsValid() && End->GetValue(EndCm) == FPropertyAccess::Success)
				{
					return FText::Format(LOCTEXT("OwnRingsSummary", "{0} own {0}|plural(one=ring,other=rings) to {1} cm"), FText::AsNumber(NumRings), FText::AsNumber(FMath::RoundToInt32(EndCm)));
				}
				return FText::Format(LOCTEXT("OwnRingsShort", "{0} own {0}|plural(one=ring,other=rings)"), FText::AsNumber(NumRings));
			}
			float Scale = 1.0f;
			if (RingScale.IsValid() && RingScale->GetValue(Scale) == FPropertyAccess::Success && Scale != 1.0f)
			{
				FNumberFormattingOptions Options;
				Options.MaximumFractionalDigits = 2;
				return FText::Format(LOCTEXT("DefaultRingsScaled", "Default rings at {0}x distance"), FText::AsNumber(Scale, &Options));
			}
			return LOCTEXT("DefaultRings", "Default rings");
		}

		void CopyDefaultRings()
		{
			TArray<void*> RingSets;
			TArray<void*> Levels;
			if (!RingSet.IsValid() || !Level.IsValid() || !OwnRings.IsValid() || !OwnRings->GetProperty())
			{
				return;
			}
			RingSet->AccessRawData(RingSets);
			Level->AccessRawData(Levels);
			if (RingSets.Num() != Levels.Num())
			{
				return;
			}
			// The new lists are built on copies and handed over as text, so the panel applies them the usual way and a Blueprint's placed instances follow.
			TArray<FString> Values;
			for (int32 Index = 0; Index < RingSets.Num(); ++Index)
			{
				const FGridSampleGrassRingSet* Rings = static_cast<const FGridSampleGrassRingSet*>(RingSets[Index]);
				if (!Rings || !Levels[Index])
				{
					return;
				}
				// The level is found by address, so this does not depend on what the quality settings name their fields.
				int32 Quality = INDEX_NONE;
				for (int32 Candidate = 0; Candidate < GridSampleGrassNumQualityLevels; ++Candidate)
				{
					if (&Rings->QualitySettings.GetLevel(Candidate) == Levels[Index])
					{
						Quality = Candidate;
						break;
					}
				}
				if (Quality == INDEX_NONE)
				{
					return;
				}
				FGridSampleGrassRingSet Copy = *Rings;
				Copy.CopyDefaultRingsToLevel(Quality);
				FString& Value = Values.AddDefaulted_GetRef();
				OwnRings->GetProperty()->ExportTextItem_Direct(Value, &Copy.QualitySettings.GetLevel(Quality).OverrideRings, nullptr, nullptr, PPF_None);
			}
			OwnRings->SetPerObjectValues(Values);
		}

		FReply OnCopyDefaultRings()
		{
			const FScopedTransaction Transaction(LOCTEXT("CopyDefaultRingsTransaction", "Copy default grass rings"));
			CopyDefaultRings();
			return FReply::Handled();
		}

		bool UsesDefaultRings() const
		{
			return GetNumOwnRings() == 0;
		}

		FText GetDefaultRingsGroupNote() const
		{
			return UsesDefaultRings() ? LOCTEXT("DefaultRingsGroupUsed", "Applied to the default rings this quality level draws") : LOCTEXT("DefaultRingsGroupUnused", "Not used, this quality level draws its own rings");
		}

		TSharedPtr<IPropertyHandle> Level;
		TSharedPtr<IPropertyHandle> RingSet;
		TSharedPtr<IPropertyHandle> OwnRings;
		TSharedPtr<IPropertyHandle> RingScale;
		TSharedPtr<IPropertyHandle> DefaultRings;
	};
}

void GridSampleGrassEditing::RegisterRingLayouts(FPropertyEditorModule& PropertyEditor)
{
	PropertyEditor.RegisterCustomPropertyTypeLayout(FGridSampleGrassRing::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FGridSampleGrassRingCustomization::MakeInstance));
	PropertyEditor.RegisterCustomPropertyTypeLayout(FGridSampleGrassQualityLevel::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FGridSampleGrassQualityLevelCustomization::MakeInstance));
	PropertyEditor.NotifyCustomizationModuleChanged();
}

void GridSampleGrassEditing::UnregisterRingLayouts(FPropertyEditorModule& PropertyEditor)
{
	// Named directly, the structs can already be gone when the module shuts down.
	PropertyEditor.UnregisterCustomPropertyTypeLayout(TEXT("GridSampleGrassRing"));
	PropertyEditor.UnregisterCustomPropertyTypeLayout(TEXT("GridSampleGrassQualityLevel"));
	PropertyEditor.NotifyCustomizationModuleChanged();
}

#undef LOCTEXT_NAMESPACE

#endif
