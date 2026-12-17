// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityComponentCustomization.h"

#include "AccessSpecifier/VerseAccessSpecifierWidgets.h"
#include "Component.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "IDetailGroup.h"
#include "IDetailPropertyRow.h"
#include "IDetailsView.h"
#include "PropertyHandle.h"
#include "Subsystems/PropertyVisibilityOverrideSubsystem.h"
#include "UObject/PropertyNames.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UObjectGlobals.h"

TSharedRef<IDetailCustomization> FEntityComponentCustomization::MakeInstance()
{
	return MakeShared<FEntityComponentCustomization>();
}

FEntityComponentCustomization::~FEntityComponentCustomization()
{
	UnbindPropertyChangeListener();
}

void FEntityComponentCustomization::PendingDelete()
{
	UnbindPropertyChangeListener();
}

void FEntityComponentCustomization::CustomizeDetails(IDetailLayoutBuilder& DetailLayoutBuilder)
{
	UnbindPropertyChangeListener();
	CustomizedObjects.Reset();
	TrackedOptionals.Reset();
	CachedDetailsView = DetailLayoutBuilder.GetDetailsViewSharedPtr();

	TArray<TWeakObjectPtr<UObject>> ObjectsBeingCustomized;
	DetailLayoutBuilder.GetObjectsBeingCustomized(ObjectsBeingCustomized);

	const UObject* ComponentCandidate = ObjectsBeingCustomized.Num() > 0 ? ObjectsBeingCustomized[0].Get() : nullptr;
	if (!ComponentCandidate)
	{
		return;
	}

	UE::EntityEditor::AccessSpecifier::TryAddAccessCategory(DetailLayoutBuilder);

	// The details filter may narrow the base class to one the editing scope can read
	const UClass* BaseClass = DetailLayoutBuilder.GetBaseClass();
	const UClass* ComponentClass = BaseClass ? BaseClass : ComponentCandidate->GetClass();
	if (!ComponentClass)
	{
		return;
	}
	
	const FText ComponentClassText = ComponentClass->GetDisplayNameText();
	const FString& ParentCategoryName = ComponentClassText.ToString();
	
	IDetailCategoryBuilder& CategoryLayoutBuilder = DetailLayoutBuilder.EditCategory(*ParentCategoryName, FText::FromString(ParentCategoryName));
	CategoryLayoutBuilder.SetCategoryVisibility(true);
	TMap<FString, IDetailGroup*> DetailGroups;
	const UClass* VerseComponentClassType = verse::component::StaticClass();

	using namespace UE::EntityEditor::AccessSpecifier;

	const FDetailsAccessPreview DetailsPreview = GetDetailsAccessPreview(ObjectsBeingCustomized);
	for (const FProperty* Property = ComponentClass->PropertyLink; Property != nullptr; Property = Property->PropertyLinkNext)
	{
		// Customization will move all property handles for this class into a category with the same name as the class itself
		TSharedPtr<IPropertyHandle> PropertyHandle;
		{
			UClass* PropertyOwnerClass = Property->GetOwnerClass();

			// Don't walk up higher than verse::component
			if (!PropertyOwnerClass->IsChildOf(VerseComponentClassType))
			{
				break;
			}

			PropertyHandle = DetailLayoutBuilder.GetProperty(Property->GetFName(), PropertyOwnerClass);
		}

		if (!PropertyHandle || !PropertyHandle->IsValidHandle())
		{
			continue;
		}
		
		// UEFN has specific permission system that will disable some properties from being viewed
		// For example, those with EpicInternal when the client's permission is not set to allow it.
		// This customization needs to implement that logic to prevent subcategories from being created for these
		// properties and then the details panel filtering the properties, leaving empty categories
		if (Property->GetBoolMetaData(PropertyNames::PropertyVisibilityOverrideName))
		{
			if (UPropertyVisibilityOverrideSubsystem* PropertyVisibilityOverrideSubsystem = UPropertyVisibilityOverrideSubsystem::Get())
			{
				if (PropertyVisibilityOverrideSubsystem->ShouldHideProperty(Property))
				{
					continue;
				}
			}
		}
		
		const UE::Editor::DataStorage::FVerseAccessDecision PreviewDecision = DetailsPreview.GetPropertyDecision(*Property);
		if (!PreviewDecision.bAllowed && DetailsPreview.AccessPreview.Visualization == EVerseAccessPreviewVisualization::Preview)
		{
			// Hidden, not just skipped, so the default layout doesn't add it back
			DetailLayoutBuilder.HideProperty(PropertyHandle);
			continue;
		}

		IDetailPropertyRow* PropertyRow = nullptr;
		const FString& CategoryMetaData = Property->GetMetaData(TEXT("Category"));
		if (CategoryMetaData.IsEmpty())
		{
			PropertyRow = &CategoryLayoutBuilder.AddProperty(PropertyHandle);
		}
		else
		{
			if (IDetailGroup** DetailGroup = DetailGroups.Find(CategoryMetaData))
			{
				PropertyRow = &(*DetailGroup)->AddPropertyRow(PropertyHandle.ToSharedRef());
			}
			else
			{
				TArray<FString> Categories;
				const TCHAR* CategoryDelimiterChar = TEXT("|");
				CategoryMetaData.ParseIntoArray(Categories, CategoryDelimiterChar);
				if (!Categories.IsEmpty())
				{
					TStringBuilder<512> Builder;
					// Build up the groups by path
					IDetailGroup* PreviousDetailGroup = nullptr;
					for (int32 CategoryIndex = 0; CategoryIndex < Categories.Num(); CategoryIndex++)
					{
						if (CategoryIndex != 0)
						{
							Builder.Append(CategoryDelimiterChar);
						}
						const FString& Category = Categories[CategoryIndex];
						Builder.Append(Category);

						const TCHAR* CategoryPath = *Builder;

						IDetailGroup** DetailGroupPtr = DetailGroups.Find(CategoryPath);
						if (!DetailGroupPtr)
						{
							if (PreviousDetailGroup)
							{
								IDetailGroup& Group = PreviousDetailGroup->AddGroup(FName(*Category), FText::FromString(Category));
								DetailGroups.Emplace(CategoryPath, &Group);
								DetailGroupPtr = DetailGroups.Find(CategoryPath);
								check(DetailGroupPtr);
							}
							else
							{
								IDetailGroup& Group = CategoryLayoutBuilder.AddGroup(FName(*Category), FText::FromString(Category));
								DetailGroups.Emplace(CategoryPath, &Group);
								DetailGroupPtr = DetailGroups.Find(CategoryPath);
								check(DetailGroupPtr);
							}
						}
								
						PreviousDetailGroup = *DetailGroupPtr;
					}
							
					PropertyRow = &PreviousDetailGroup->AddPropertyRow(PropertyHandle.ToSharedRef());
				}
			}
		}

		if (PropertyRow && !PreviewDecision.bAllowed)
		{
			MarkPropertyRowForAccessPreview(*PropertyRow, *PropertyHandle, DetailsPreview, PreviewDecision);
		}

		if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
		{
			TrackedOptionals.Add(FTrackedOptionalProperty
			{
				.Property = OptionalProperty,
				.Handle = PropertyHandle,
				.State = GetOptionalSelectionState(*OptionalProperty, *PropertyHandle),
			});
		}
	}

	CustomizedObjects = MoveTemp(ObjectsBeingCustomized);
	if (!CustomizedObjects.IsEmpty())
	{
		PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddSP(
			StaticCastSharedRef<FEntityComponentCustomization>(AsShared()),
			&FEntityComponentCustomization::OnObjectPropertyChanged);
	}
}

FEntityComponentCustomization::EOptionalSelectionState FEntityComponentCustomization::GetOptionalSelectionState(
	const FOptionalProperty& OptionalProperty,
	const IPropertyHandle& PropertyHandle)
{
	bool bAnySet = false;
	bool bAnyUnset = false;
	PropertyHandle.EnumerateConstRawData(
		[&OptionalProperty, &bAnySet, &bAnyUnset](const void* RawData, const int32 /*DataIndex*/, const int32 /*NumDatas*/)
		{
			if (RawData != nullptr)
			{
				(OptionalProperty.IsSet(RawData) ? bAnySet : bAnyUnset) = true;
			}
			return true;
		});

	if (bAnySet && bAnyUnset)
	{
		return EOptionalSelectionState::Mixed;
	}

	return bAnySet ? EOptionalSelectionState::Set : EOptionalSelectionState::Unset;
}

void FEntityComponentCustomization::UnbindPropertyChangeListener()
{
	if (PropertyChangedHandle.IsValid())
	{
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(PropertyChangedHandle);
		PropertyChangedHandle.Reset();
	}
	TrackedOptionals.Reset();
}

bool FEntityComponentCustomization::IsCustomizedObject(const UObject& Object) const
{
	for (const TWeakObjectPtr<UObject>& CustomizedObject : CustomizedObjects)
	{
		if (CustomizedObject.Get() == &Object)
		{
			return true;
		}
	}

	return false;
}

void FEntityComponentCustomization::OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& /*Event*/)
{
	if (Object == nullptr || !IsCustomizedObject(*Object))
	{
		return;
	}

	// External edits (e.g. viewport manipulators) bypass FPropertyNode, leaving DiffersFromDefault and optional
	// child nodes stale unless refreshed here.
	if (const TSharedPtr<IDetailsView> DetailsView = CachedDetailsView.Pin())
	{
		DetailsView->InvalidateCachedState();
	}

	for (FTrackedOptionalProperty& Tracked : TrackedOptionals)
	{
		const FOptionalProperty* OptionalProperty = Tracked.Property.Get();
		if (OptionalProperty == nullptr || !Tracked.Handle.IsValid() || !Tracked.Handle->IsValidHandle())
		{
			continue;
		}

		const EOptionalSelectionState NewState = GetOptionalSelectionState(*OptionalProperty, *Tracked.Handle);
		if (NewState != Tracked.State)
		{
			Tracked.State = NewState;
			Tracked.Handle->RequestRebuildChildren();
		}
	}
}
