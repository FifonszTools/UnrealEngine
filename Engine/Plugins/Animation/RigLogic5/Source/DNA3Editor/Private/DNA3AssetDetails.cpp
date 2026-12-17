// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3AssetDetails.h"

#include "DNA3Asset.h"
#include "DNA3Image.h"
#include "DNA3ObjectCensus.h"
#include "DNA3PerPlatformEnumCustomization.h"
#include "DNA3RigLODs.h"

#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "HAL/PlatformProperties.h"
#include "IDetailGroup.h"
#include "PropertyHandle.h"
#include "Templates/Casts.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/Text/STextBlock.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/views/Descriptor.h>

#define LOCTEXT_NAMESPACE "DNA3AssetDetails"

TSharedRef<IDetailCustomization> FDNA3AssetDetails::MakeInstance()
{
	return MakeShared<FDNA3AssetDetails>();
}

void FDNA3AssetDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	if (Objects.Num() != 1)
	{
		return;
	}
	const UDNA3Asset* Asset = Cast<UDNA3Asset>(Objects[0].Get());
	if (Asset == nullptr)
	{
		return;
	}

	IDetailCategoryBuilder& Category = DetailBuilder.EditCategory("Content", LOCTEXT("ContentCategory", "Content"));
	// The group the rows before named: a row naming another starts it.
	IDetailGroup* Group = nullptr;
	FText GroupName;
	for (const FDNA3AssetDetailsRow& Row : MakeRows(*Asset))
	{
		if (!Row.Group.IsEmpty() && (Group == nullptr || !Row.Group.EqualTo(GroupName)))
		{
			GroupName = Row.Group;
			Group = &Category.AddGroup(FName(*Row.Group.ToString()), Row.Group, false, true);
			Group->SetToolTip(Row.ToolTip);
		}
		FDetailWidgetRow& Shown = Row.Group.IsEmpty() ? Category.AddCustomRow(Row.Name) : Group->AddWidgetRow();
		Shown
			.NameContent()
			[
				SNew(STextBlock)
				.Text(Row.Name)
				.ToolTipText(Row.ToolTip)
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			[
				SNew(STextBlock)
				.Text(Row.Value)
				.ToolTipText(Row.ToolTip)
				.Font(IDetailLayoutBuilder::GetDetailFont())
			];
	}

	// Minimum LOD and Maximum LOD name the rig's LODs where a locked image says how many it has (a streamed one does);
	// else they stay the engine's numbers.
	uint32 NumRigLODs = 0u;
	if (const TSharedPtr<const FDNA3Image> Image = Asset->GetImage())
	{
		const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked = Image->TryLock();
		NumRigLODs = Locked.IsValid() ? UE::DNA3Module::NumRigLODsOf(Locked->GetDNA(), Asset->GetComposition()) : 0u;
	}
	if (NumRigLODs == 0u)
	{
		return;
	}
	// A custom builder does not see the pair's EditCondition: the switch, added ahead of it, enables it here.
	IDetailCategoryBuilder& LODs = DetailBuilder.EditCategory("LODs");
	const TSharedRef<IPropertyHandle> Switch = DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UDNA3Asset, bOverrideLODLimit));
	LODs.AddProperty(Switch);
	for (const FName Name : {GET_MEMBER_NAME_CHECKED(UDNA3Asset, MinLOD), GET_MEMBER_NAME_CHECKED(UDNA3Asset, MaxLOD)})
	{
		const TSharedRef<IPropertyHandle> Handle = DetailBuilder.GetProperty(Name);
		DetailBuilder.HideProperty(Handle);
		LODs.AddCustomBuilder(UE::DNA3Editor::MakePerPlatformChoiceBuilder(Handle, UE::DNA3Editor::LODChoicesOf(NumRigLODs),
			TAttribute<bool>::CreateLambda([Handle, Switch]()
			{
				bool bOverride = false;
				return Handle->IsEditable() && Switch->GetValue(bOverride) == FPropertyAccess::Success && bOverride;
			})));
	}
}

TArray<FDNA3AssetDetailsRow> FDNA3AssetDetails::MakeRows(const UDNA3Asset& Asset)
{
	TArray<FDNA3AssetDetailsRow> Rows;
	const TSharedPtr<const FDNA3Image> Image = Asset.GetImage();
	if (!Image.IsValid())
	{
		Rows.Add({LOCTEXT("ImageRefused", "Image"), LOCTEXT("ImageRefusedValue", "invalid: the log's error line on the asset's load says why")});
		return Rows;
	}
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked = Image->TryLock();
	if (!Locked.IsValid())
	{
		Rows.Add({LOCTEXT("ImageLocked", "Image"), LOCTEXT("ImageLockedValue", "being read for its rig: select the asset again to see its content")});
		return Rows;
	}

	for (const dna3::Fragment* Fragment : Locked->GetDNA().fragments())
	{
		const FString Name = UE::DNA3Editor::TextOf(Fragment->descriptor().fragmentName());
		const FText FragmentName = !Name.IsEmpty() ? FText::FromString(Name) : LOCTEXT("UnnamedFragment", "(unnamed)");
		const UE::DNA3Editor::FUnitCensus Census = UE::DNA3Editor::CountResidentUnits(*Fragment);
		Rows.Add({FText::Format(LOCTEXT("FragmentRow", "Asset {0}, fragment {1}"), FText::AsNumber(Fragment->assetId(), &FNumberFormattingOptions::DefaultNoGrouping()), FText::AsNumber(Fragment->fragmentId(), &FNumberFormattingOptions::DefaultNoGrouping())),
			FText::Format(LOCTEXT("FragmentValue", "{0}: {1} units, {2} bytes"), FragmentName, FText::AsNumber(Census.Num), FText::AsNumber(Census.Size))});
		if (Locked->IsStreamed())
		{
			continue;
		}
		for (const UE::DNA3Editor::FObjectTypeLabel& TypeLabel : UE::DNA3Editor::ObjectTypeLabels())
		{
			const int32 Count = UE::DNA3Editor::CountDefinedObjects(*Fragment, TypeLabel.Type);
			if (Count > 0)
			{
				Rows.Add({FText::Format(LOCTEXT("ObjectTypeRow", "    {0}"), FText::FromString(TypeLabel.Label)), FText::AsNumber(Count)});
			}
		}
	}
	// The running platform's MinLOD and MaxLOD, as its game holds them to the rig.
	const uint32 NumRigLODs = UE::DNA3Module::NumRigLODsOf(Locked->GetDNA(), Asset.GetComposition());
	if (NumRigLODs == 0u)
	{
		return Rows;
	}
	const FDNA3LODLimit Limit = Asset.GetLODLimit().HeldTo(NumRigLODs);
	const FText Platform = FText::FromString(FPlatformProperties::IniPlatformName());
	const FText Group = FText::Format(LOCTEXT("LODLimitGroup", "LOD Limit on {0}"), Platform);
	const FText ToolTip = FText::Format(LOCTEXT("LODLimitTip", "The rig LOD the rig evaluates at for each LOD a mesh asks for, under this asset's Minimum LOD and Maximum LOD for {0}."), Platform);
	const auto SpanOf = [](uint32 First, uint32 Last)
	{
		return First == Last ? FText::Format(LOCTEXT("LODSpanOne", "LOD {0}"), FText::AsNumber(First))
			: FText::Format(LOCTEXT("LODSpan", "LOD {0} to {1}"), FText::AsNumber(First), FText::AsNumber(Last));
	};
	// EvaluatedLODOf is the clamp to [Min, Max]: the LODs below the span evaluate at its first, those above it at
	// its last.
	if (Limit.Min > 0u)
	{
		Rows.Add({SpanOf(0u, Limit.Min - 1u), FText::Format(LOCTEXT("BelowMinimum", "evaluates at LOD {0} (Minimum LOD)"), FText::AsNumber(Limit.EvaluatedLODOf(0u))), Group, ToolTip});
	}
	Rows.Add({SpanOf(Limit.Min, Limit.Max), Limit.Min == Limit.Max ? LOCTEXT("OwnLOD", "evaluates at its own LOD") : LOCTEXT("OwnLODs", "each evaluates at its own LOD"), Group, ToolTip});
	if (Limit.Max + 1u < NumRigLODs)
	{
		Rows.Add({SpanOf(Limit.Max + 1u, NumRigLODs - 1u), FText::Format(LOCTEXT("AboveMaximum", "evaluates at LOD {0} (Maximum LOD)"), FText::AsNumber(Limit.EvaluatedLODOf(NumRigLODs - 1u))), Group, ToolTip});
	}
	return Rows;
}

#undef LOCTEXT_NAMESPACE
