// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVariablePicker.h"

#include "EditorUtils.h"
#include "EdGraphSchema_K2.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "UncookedOnlyUtils.h"
#include "HAL/IConsoleManager.h"
#include "IAnimNextUncookedOnlyModule.h"
#include "Param/ParamType.h"
#include "Styling/AppStyle.h"
#include "StructUtils/PropertyBag.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Images/SImage.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/PropertyViewer/SPropertyViewer.h"
#include "Variables/AnimNextSoftVariableReference.h"
#include "Widgets/Input/SCheckBox.h"
#include "Settings/UAFEditorUserSettings.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/UserDefinedStruct.h"
#include "Styling/SlateIconFinder.h"

#define LOCTEXT_NAMESPACE "SVariablePicker"

namespace UE::UAF::Editor
{

void SVariablePicker::Construct(const FArguments& InArgs)
{
	Args = InArgs._Args;

	FieldIterator = MakeUnique<FFieldIterator>();
	FieldIterator->Outer = this;
	FieldIterator->CompatibleTypes = Args.CompatibleTypes;
	FieldIterator->bAllowStructExpansion = Args.AllowsStructExpansion();
	FieldExpander.bAllowStructExpansion = Args.AllowsStructExpansion();
	FieldExpander.bIsOutputBinding = Args.bIsOutputBinding;

	// Only request the post-slot when GUIDs are actually shown — no need for a trailing GUID widget otherwise.
	const bool bShowBindingGuids = GetDefault<UUAFEditorUserSettings>()->bShowBindingGuids;

	// The viewer doesn't report its search text, and a group with a SearchStruct has to swap structs as the search starts and clears.
	const bool bOwnsSearchBox = Args.ExternalGroups.ContainsByPredicate([](const FVariablePickerExternalGroup& InGroup)
	{
		return InGroup.SearchStruct != nullptr;
	});

	ChildSlot
	[
		SNew(SBox)
		.WidthOverride(400.0f)
		.HeightOverride(400.0f)
		.Padding(2.0f)
		[
			SNew(SVerticalBox)
			+SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f)
			[
				SAssignNew(SearchBox, SSearchBox)
				.Visibility(bOwnsSearchBox ? EVisibility::Visible : EVisibility::Collapsed)
				.HintText(LOCTEXT("SearchHintText", "Search"))
				.OnTextChanged(this, &SVariablePicker::HandleSearchChanged)
			]
			+SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SAssignNew(PropertyViewer, UE::PropertyViewer::SPropertyViewer)
				.OnSelectionChanged(this, &SVariablePicker::HandleFieldPicked)
				.OnGenerateContainer(this, &SVariablePicker::HandleGenerateContainer)
				.OnGetPostSlot(bShowBindingGuids ? UE::PropertyViewer::SPropertyViewer::FGetFieldWidget::CreateSP(this, &SVariablePicker::HandleGenerateFieldPostSlot) : UE::PropertyViewer::SPropertyViewer::FGetFieldWidget())
				.FieldIterator(FieldIterator.Get())
				.FieldExpander(&FieldExpander)
				.OverrideIconColorSettings(FUtils::GetPinTypeFieldColorSettings())
				.bShowSearchBox(!bOwnsSearchBox)
				.bSanitizeName(true)
				.bFocusSearchBox(Args.bFocusSearchWidget && !bOwnsSearchBox)
			]
			+SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0, 2.0f, 0.0f, 0.0f)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("ContextSensitiveTooltip", "Whether to only display variables that are valid in the current context"))
				.Visibility_Lambda([this]()
				{
					return Args.OnIsContextSensitive.IsBound() ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.IsChecked_Lambda([this]()
				{
					if (Args.OnIsContextSensitive.IsBound())
					{
						return Args.OnIsContextSensitive.Execute() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
					}
					return ECheckBoxState::Undetermined;
				})
				.OnCheckStateChanged_Lambda([this](ECheckBoxState InState)
				{
					Args.OnContextSensitivityChanged.ExecuteIfBound(InState == ECheckBoxState::Checked);
					RefreshEntries();
				})
				.Content()
				[
					SNew(STextBlock)
					.Text(LOCTEXT("ContextSensitive", "Context Sensitive"))
				]
			]
		]
	];

	if (bOwnsSearchBox && Args.bFocusSearchWidget)
	{
		// The search box can only take focus once it is in a window.
		RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateSPLambda(this, [this](double InCurrentTime, float InDeltaTime)
		{
			FWidgetPath SearchBoxPath;
			FSlateApplication::Get().GeneratePathToWidgetUnchecked(SearchBox.ToSharedRef(), SearchBoxPath);
			if (!SearchBoxPath.IsValid())
			{
				return EActiveTimerReturnType::Continue;
			}

			FSlateApplication::Get().SetKeyboardFocus(SearchBoxPath, EFocusCause::SetDirectly);
			SearchBoxPath.GetWindow()->SetWidgetToFocusOnActivate(SearchBox);
			return EActiveTimerReturnType::Stop;
		}));
	}

	RefreshEntries();
}

void SVariablePicker::HandleSearchChanged(const FText& InText)
{
	const bool bWasSearching = !FilterText.IsEmpty();
	FilterText = InText;
	const bool bIsSearching = !FilterText.IsEmpty();
	if (bWasSearching == bIsSearching)
	{
		PropertyViewer->SetRawFilterText(FilterText);
		return;
	}

	// Clearing the filter restores the expansion the viewer saved when the search started, which would collapse the groups rebuilt
	// before it. So the filter clears before the groups are rebuilt, and is set after them.
	if (!bIsSearching)
	{
		PropertyViewer->SetRawFilterText(FilterText);
	}
	RefreshEntries();
	if (bIsSearching)
	{
		PropertyViewer->SetRawFilterText(FilterText);
	}
}

const UStruct* SVariablePicker::GetGroupStruct(const FVariablePickerExternalGroup& InGroup) const
{
	return !FilterText.IsEmpty() && InGroup.SearchStruct != nullptr ? InGroup.SearchStruct : InGroup.Struct;
}

void SVariablePicker::RefreshEntries()
{
	PropertyViewer->RemoveAll();
	ContainerMap.Reset();
	ExternalGroupMap.Reset();
	NoneHandle = UE::PropertyViewer::SPropertyViewer::FHandle();

	if (Args.OnVariableCleared.IsBound())
	{
		NoneHandle = PropertyViewer->AddContainer(UPropertyBag::GetOrCreateFromDescs({}), LOCTEXT("None", "None"));
	}

	CachedContainers = Args.bShowVariables ? GatherVariablePickerContainers(Args) : TArray<FVariablePickerContainer>();
	for (int32 ContainerIndex = 0; ContainerIndex < CachedContainers.Num(); ++ContainerIndex)
	{
		const FVariablePickerContainer& Container = CachedContainers[ContainerIndex];
		UE::PropertyViewer::SPropertyViewer::FHandle Handle = PropertyViewer->AddContainer(Container.PropertyBag->GetPropertyBagStruct(), Container.DisplayName);
		ContainerMap.Add(Handle, ContainerIndex);
	}

	for (int32 GroupIndex = 0; GroupIndex < Args.ExternalGroups.Num(); ++GroupIndex)
	{
		const FVariablePickerExternalGroup& Group = Args.ExternalGroups[GroupIndex];
		// The viewer lists a class and a struct through different overloads.
		if (const UClass* GroupClass = Cast<UClass>(GetGroupStruct(Group)))
		{
			ExternalGroupMap.Add(PropertyViewer->AddContainer(GroupClass, Group.DisplayName), GroupIndex);
		}
		else if (const UScriptStruct* GroupStruct = Cast<UScriptStruct>(GetGroupStruct(Group)))
		{
			ExternalGroupMap.Add(PropertyViewer->AddContainer(GroupStruct, Group.DisplayName), GroupIndex);
		}
	}
}

bool SVariablePicker::GetFieldInfo(UE::PropertyViewer::SPropertyViewer::FHandle InHandle, const FFieldVariant& InField, FAnimNextSoftVariableReference& OutVariableReference, FAnimNextParamType& OutType) const
{
	if(const int32* ContainerIndexPtr = ContainerMap.Find(InHandle))
	{
		const FVariablePickerContainer& Container = CachedContainers[*ContainerIndexPtr];
		if(FProperty* Property = InField.Get<FProperty>())
		{
			OutVariableReference = FAnimNextSoftVariableReference::FromName(Property->GetFName(), Container.OwnerPath);
			OutType = FAnimNextParamType::FromProperty(Property);

			return true;
		}
		
		OutVariableReference = FAnimNextSoftVariableReference();
		OutType = FAnimNextParamType();
	}

	return false;
}

void SVariablePicker::HandleFieldPicked(UE::PropertyViewer::SPropertyViewer::FHandle InHandle, TArrayView<const FFieldVariant> InFields, ESelectInfo::Type InSelectionType)
{
	if (NoneHandle.IsValid() && InHandle == NoneHandle)
	{
		Args.OnVariableCleared.ExecuteIfBound();
		return;
	}

	if (const int32* GroupIndex = ExternalGroupMap.Find(InHandle))
	{
		TArray<FName> FieldPath;
		FAnimNextParamType LeafType;
		for (const FFieldVariant& Field : InFields)
		{
			if (const FProperty* Property = Field.Get<FProperty>())
			{
				FieldPath.Add(Property->GetFName());
				LeafType = FAnimNextParamType::FromProperty(Property);
			}
		}

		// A struct field that isn't pickable itself is only there to expand to its members.
		if (!FieldPath.IsEmpty() && LeafType.IsValid() && Args.IsPickableType(LeafType))
		{
			Args.OnExternalFieldPicked.ExecuteIfBound(Args.ExternalGroups[*GroupIndex].Id, FieldPath, LeafType);
		}
		return;
	}

	if(InFields.Num() == 1)
	{
		FAnimNextParamType Type;
		FAnimNextSoftVariableReference SoftVariableReference;
		if(GetFieldInfo(InHandle, InFields.Last(), SoftVariableReference, Type))
		{
			if (!Args.IsPickableType(Type))
			{
				return;  // not directly compatible — user must expand and pick a sub-property
			}

			const FAnimNextSoftVariableReference VariableReference = FAnimNextSoftVariableReference::FromName(SoftVariableReference.GetName(), SoftVariableReference.GetSoftObjectPath());
			if(ensure(Type.IsValid() && !VariableReference.IsNone()))
			{
				Args.OnVariablePicked.ExecuteIfBound(VariableReference, Type);
			}
		}
	}
	else if (InFields.Num() > 1 && Args.OnSubPropertyVariablePicked.IsBound())
	{
		// Sub-property path: InFields[0] = container variable, rest = path to leaf
		FAnimNextParamType TopType;
		FAnimNextSoftVariableReference TopVarRef;
		if (GetFieldInfo(InHandle, InFields[0], TopVarRef, TopType))
		{
			TArray<FName> PathNames;
			FAnimNextParamType LeafType;
			for (int32 i = 1; i < InFields.Num(); ++i)
			{
				if (FProperty* Prop = InFields[i].Get<FProperty>())
				{
					PathNames.Add(Prop->GetFName());
					LeafType = FAnimNextParamType::FromProperty(Prop);
				}
			}
			if (PathNames.Num() > 0 && LeafType.IsValid())
			{
				if (!Args.IsPickableType(LeafType))
				{
					return;  // intermediate struct node — user must expand further
				}

				Args.OnSubPropertyVariablePicked.Execute(TopVarRef, PathNames, LeafType);
			}
		}
	}
}

TSharedRef<SWidget> SVariablePicker::HandleGenerateContainer(UE::PropertyViewer::SPropertyViewer::FHandle InHandle, TOptional<FText> InDisplayName)
{
	if (NoneHandle.IsValid() && InHandle == NoneHandle)
	{
		// Matches the pill the picker combo shows for an empty reference
		const FEdGraphPinType NonePinType = UncookedOnly::FUtils::GetPinTypeFromParamType(FAnimNextParamType());

		return SNew(SHorizontalBox)
			.ToolTipText(LOCTEXT("NoneTooltip", "Clear the variable reference"))
			+SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SImage)
				.Image(FBlueprintEditorUtils::GetIconFromPin(NonePinType, true))
				.ColorAndOpacity(GetDefault<UEdGraphSchema_K2>()->GetPinTypeColor(NonePinType))
			]
			+SHorizontalBox::Slot()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 4.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("None", "None"))
			];
	}

	if (const int32* GroupIndex = ExternalGroupMap.Find(InHandle))
	{
		const FVariablePickerExternalGroup& Group = Args.ExternalGroups[*GroupIndex];
		const UClass* GroupClass = Cast<UClass>(Group.Struct);
		return SNew(SHorizontalBox)
		+SHorizontalBox::Slot()
		.AutoWidth()
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Center)
		[
			SNew(SImage)
			.Image(Group.Icon != nullptr ? Group.Icon : (GroupClass != nullptr ? FSlateIconFinder::FindIconBrushForClass(GroupClass)
				: FSlateIconFinder::FindIconBrushForClass(UUserDefinedStruct::StaticClass())))
		]
		+SHorizontalBox::Slot()
		.Padding(4.0f)
		[
			SNew(STextBlock)
			.Text(Group.DisplayName)
			.ToolTipText(Group.TooltipText)
		];
	}

	if(int32* ContainerIndexPtr = ContainerMap.Find(InHandle))
	{
		if(CachedContainers.IsValidIndex(*ContainerIndexPtr))
		{
			const FVariablePickerContainer& Container = CachedContainers[*ContainerIndexPtr];

			return SNew(SHorizontalBox)
			+SHorizontalBox::Slot()
			.AutoWidth()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			[
				SNew(SImage)
				.Image(Container.AssetData.IsValid() ? FAppStyle::GetBrush("ClassIcon.Object") : FSlateIconFinder::FindIconBrushForClass(UUserDefinedStruct::StaticClass()))
			]
			+SHorizontalBox::Slot()
			.Padding(4.0f)
			[
				SNew(STextBlock)
				.Text(Container.DisplayName)
				.ToolTipText(Container.TooltipText)
			];
		}
	}

	return SNullWidget::NullWidget;
}

TSharedPtr<SWidget> SVariablePicker::HandleGenerateFieldPostSlot(UE::PropertyViewer::SPropertyViewer::FHandle InHandle, TArrayView<const FFieldVariant> InFields)
{
	if (!GetDefault<UUAFEditorUserSettings>()->bShowBindingGuids)
	{
		return nullptr;
	}

	// Only show GUIDs on top-level variable rows, not nested sub-property rows.
	if (InFields.Num() != 1)
	{
		return nullptr;
	}

	const int32* ContainerIndexPtr = ContainerMap.Find(InHandle);
	if (!ContainerIndexPtr || !CachedContainers.IsValidIndex(*ContainerIndexPtr))
	{
		return nullptr;
	}

	const FProperty* Property = InFields[0].Get<FProperty>();
	if (!Property)
	{
		return nullptr;
	}

	const FVariablePickerContainer& Container = CachedContainers[*ContainerIndexPtr];
	const UObject* Asset = Container.AssetData.IsValid() ? Container.AssetData.FastGetAsset() : Container.OwnerPath.ResolveObject();
	if (!Asset)
	{
		// Avoid forcing a load just to display a debug GUID.
		return nullptr;
	}

	const FGuid Guid = UncookedOnly::IAnimNextUncookedOnlyModule::Get().GetVariableGuidByName(Property->GetFName(), Asset);
	if (!Guid.IsValid())
	{
		return nullptr;
	}

	return SNew(STextBlock)
		.TextStyle(&FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("SmallText"))
		.ColorAndOpacity(FLinearColor(0.6f, 0.6f, 0.6f))
		.Margin(FMargin(8.0f, 0.0f, 4.0f, 0.0f))
		.Text(FText::FromString(Guid.ToString()));
}

TArray<FFieldVariant> SVariablePicker::FFieldIterator::GetFields(const UStruct* Struct, const FName FieldName, const UStruct* ContainerStruct) const
{
	auto PassesFilterChecks = [this](const FProperty* InProperty) -> bool
	{
		if (!InProperty)
		{
			return false;
		}
		FAnimNextParamType Type = FAnimNextParamType::FromProperty(InProperty);
		return Type.IsValid() && Outer->Args.IsPickableType(Type);
	};

	// An external group can filter the fields of its own struct.
	// Its members at any depth leave out what a cooked game doesn't have, since a binding to them would only work in the editor.
	// The group's own fields have no container struct above them, so the group is found by the struct being listed too.
	const FVariablePickerExternalGroup* ExternalGroup = Outer->Args.ExternalGroups.FindByPredicate(
		[this, Struct, ContainerStruct](const FVariablePickerExternalGroup& InGroup)
	{
		const UStruct* GroupStruct = Outer->GetGroupStruct(InGroup);
		return GroupStruct == ContainerStruct || GroupStruct == Struct;
	});
	const UStruct* ExternalGroupStruct = ExternalGroup != nullptr ? Outer->GetGroupStruct(*ExternalGroup) : nullptr;

	TArray<FFieldVariant> Result;
	for (TFieldIterator<FProperty> PropertyIt(Struct); PropertyIt; ++PropertyIt)
	{
		FProperty* Property = *PropertyIt;
		if (Outer->Args.bIsOutputBinding && Property->ArrayDim != 1)
		{
			continue;
		}
		if (ExternalGroup != nullptr && Property->HasAnyPropertyFlags(CPF_EditorOnly | CPF_Deprecated))
		{
			continue;
		}
		if (ExternalGroup != nullptr && Struct == ExternalGroupStruct && ExternalGroup->FilterField && !ExternalGroup->FilterField(Property))
		{
			continue;
		}
		if(PassesFilterChecks(Property))
		{
			Result.Add(FFieldVariant(Property));
		}
		else if (bAllowStructExpansion)
		{
			// Include struct-type properties that contain any compatible leaf at any depth (handles nested structs like FTransform -> FVector -> float)
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Property))
			{
				if (Outer->Args.HasPickableStructMember(StructProp->Struct))
				{
					Result.Add(FFieldVariant(Property));
				}
			}
		}
	}

	return Result;
}

TOptional<const UClass*> SVariablePicker::FFieldExpander::CanExpandObject(const FObjectPropertyBase* Property, const UObject* Instance) const
{
	return TOptional<const UClass*>();
}

bool SVariablePicker::FFieldExpander::CanExpandScriptStruct(const FStructProperty* StructProperty) const
{
	if (bIsOutputBinding && (StructProperty->ArrayDim != 1 || StructProperty->Struct == FInstancedStruct::StaticStruct()))
	{
		return false;
	}
	return bAllowStructExpansion;
}

TOptional<const UStruct*> SVariablePicker::FFieldExpander::GetExpandedFunction(const UFunction* Function) const
{
	return TOptional<const UStruct*>();
}

}

#undef LOCTEXT_NAMESPACE
