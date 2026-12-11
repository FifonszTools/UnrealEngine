// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BindableValue/UAFNativeBindingCustomization.h"

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFDataAssetProperty.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFObjectFieldReference.h"
#include "BindableValue/UAFPropertyBinding.h"
#include "CoreGlobals.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "EdGraphSchema_K2.h"
#include "EditorUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailPropertyRow.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "NativeBindingUtils.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyHandle.h"
#include "UncookedOnlyUtils.h"
#include "Variables/SVariablePicker.h"
#include "Variables/VariablePickerArgs.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "UAFNativeBindingCustomization"

namespace UE::UAF::Editor
{
	TMap<FName, FOnMakeNativeBindingCustomization>& FNativeBindingCustomizationRegistry::GetCustomizations()
	{
		static TMap<FName, FOnMakeNativeBindingCustomization> Customizations;
		return Customizations;
	}

	TSharedPtr<IPropertyHandle> FNativeBindingCustomizationContext::FindArgumentHandle(FName InName) const
	{
		uint32 NumArguments = 0;
		if (!ArgumentsHandle.IsValid() || ArgumentsHandle->GetNumChildren(NumArguments) != FPropertyAccess::Success)
		{
			return nullptr;
		}

		for (uint32 Index = 0; Index < NumArguments; ++Index)
		{
			const TSharedPtr<IPropertyHandle> ArgumentHandle = ArgumentsHandle->GetChildHandle(Index);
			const FUAFFunctionArgument* Argument = nullptr;
			if (ArgumentHandle.IsValid())
			{
				ArgumentHandle->EnumerateConstRawData([&Argument](const void* InRawData, const int32, const int32)
				{
					Argument = static_cast<const FUAFFunctionArgument*>(InRawData);
					return false;
				});
			}

			if (Argument != nullptr && Argument->GetName() == InName)
			{
				return ArgumentHandle;
			}
		}
		return nullptr;
	}

	void FNativeBindingCustomizationContext::AddArgumentRow(FName InName, IDetailChildrenBuilder& InChildBuilder) const
	{
		const TSharedPtr<IPropertyHandle> ArgumentHandle = FindArgumentHandle(InName);
		if (!ArgumentHandle.IsValid())
		{
			return;
		}

		// An argument is only removed when the function is registered and has no input for it.
		// A function that isn't registered is reported once, by the binding's status.
		const FNativeFunctionInput* Input = Function != nullptr ? Function->FindInput(InName) : nullptr;
		const bool bRemoved = Function != nullptr && Input == nullptr;
		ArgumentHandle->SetPropertyDisplayName(bRemoved
			? FText::Format(LOCTEXT("UnmatchedNativeArgument", "{0} (removed)"), FText::FromName(InName))
			: FText::FromName(InName));
		if (Input != nullptr && !Input->Tooltip.IsEmpty())
		{
			ArgumentHandle->SetToolTipText(Input->Tooltip);
		}
		InChildBuilder.AddProperty(ArgumentHandle.ToSharedRef()).IsEnabled(bArgumentsEditable);
	}

	void FNativeBindingCustomizationRegistry::Register(FName InName, FOnMakeNativeBindingCustomization&& InMakeCustomization)
	{
		check(IsInGameThread());
		GetCustomizations().Add(InName, MoveTemp(InMakeCustomization));
	}

	void FNativeBindingCustomizationRegistry::Unregister(FName InName)
	{
		check(IsInGameThread());
		GetCustomizations().Remove(InName);
	}

	TSharedPtr<INativeBindingCustomization> FNativeBindingCustomizationRegistry::MakeCustomization(const FNativeFunction& InFunction,
		const FNativeBindingCustomizationContext& InContext)
	{
		const FOnMakeNativeBindingCustomization* MakeCustomization = GetCustomizations().Find(InFunction.Id);
		if (MakeCustomization == nullptr && !InFunction.OverloadGroup.IsNone())
		{
			MakeCustomization = GetCustomizations().Find(InFunction.OverloadGroup);
		}
		return MakeCustomization != nullptr ? (*MakeCustomization)(InContext) : nullptr;
	}

	namespace Private
	{
		// Shows a call that reads a field of an object as the object, and a picker of its properties that give the bound property's type.
		// The picker follows the object: it lists the properties of the object's class whenever the object is a constant.
		// When the object is bound, the class isn't known until the call runs, so a row picks it.
		// Every widget holds this customization weakly, since the details panel replaces it on each rebuild.
		class FObjectFieldCustomization : public INativeBindingCustomization, public TSharedFromThis<FObjectFieldCustomization>
		{
		public:
			FObjectFieldCustomization(FName InObjectInput, FName InFieldInput)
				: ObjectInput(InObjectInput)
				, FieldInput(InFieldInput)
			{
			}

			virtual void CustomizeArguments(const FNativeBindingCustomizationContext& InContext, IDetailChildrenBuilder& InChildBuilder) override
			{
				Context = InContext;
				InContext.AddArgumentRow(ObjectInput, InChildBuilder);

				Refresh();

				if (NeedsFieldClass())
				{
					InChildBuilder.AddCustomRow(LOCTEXT("ClassRowSearch", "Class"))
					.IsEnabled(InContext.bArgumentsEditable)
					.NameContent()
					[
						SNew(STextBlock)
						.Font(IDetailLayoutBuilder::GetDetailFont())
						.Text(LOCTEXT("ClassRowName", "Class"))
						.ToolTipText(LOCTEXT("ClassRowTooltip", "The class of the objects the bound object input holds, which has the property to read."))
					]
					.ValueContent()
					.MinDesiredWidth(250.f)
					[
						SNew(SClassPropertyEntryBox)
						.MetaClass(UObject::StaticClass())
						.AllowNone(true)
						.AllowAbstract(true)
						.SelectedClass(this, &FObjectFieldCustomization::GetFieldClass)
						.OnSetClass(FOnSetClass::CreateSP(this, &FObjectFieldCustomization::HandleSetClass))
					];
				}

				// A property can only be picked from a class, so the row waits for the asset, or for a bound asset's class.
				InChildBuilder.AddCustomRow(LOCTEXT("PropertyRowSearch", "Property"))
				.IsEnabled(TAttribute<bool>::CreateSP(this, &FObjectFieldCustomization::IsPropertyRowEnabled))
				.NameContent()
				[
					SNew(STextBlock)
					.Font(IDetailLayoutBuilder::GetDetailFont())
					.Text(LOCTEXT("PropertyRowName", "Property"))
					.ToolTipText(this, &FObjectFieldCustomization::GetPropertyRowTooltip)
				]
				.ValueContent()
				.MinDesiredWidth(250.f)
				[
					SNew(SComboButton)
					.ToolTipText(this, &FObjectFieldCustomization::GetPropertyRowTooltip)
					.ButtonContent()
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(0.f, 0.f, 4.f, 0.f)
						[
							SNew(SImage)
							.Image(this, &FObjectFieldCustomization::GetPropertyIcon)
							.ColorAndOpacity(this, &FObjectFieldCustomization::GetPropertyColor)
						]
						+ SHorizontalBox::Slot()
						.FillWidth(1.f)
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Font(IDetailLayoutBuilder::GetDetailFont())
							.Text(this, &FObjectFieldCustomization::GetPropertyLabel)
						]
					]
					.OnGetMenuContent(this, &FObjectFieldCustomization::MakePropertyPicker)
				];
			}

			virtual void Refresh() override
			{
				const FUAFObjectFieldReference* Field = GetField();
				const FProperty* FieldProperty = Field != nullptr ? Field->ResolveProperty() : nullptr;
				FieldClass = PickedClass.IsValid() ? PickedClass.Get() : (FieldProperty != nullptr ? FieldProperty->GetOwnerClass() : nullptr);
				const UClass* Class = ResolveClass();
				bPropertyRowEnabled = Context.bArgumentsEditable && Class != nullptr;

				if (Class != nullptr)
				{
					PropertyRowTooltip = LOCTEXT("PropertyRowTooltip",
						"The property of the object to read. Only properties that give the bound property's type are listed.");
				}
				else
				{
					PropertyRowTooltip = IsAssetConstant()
						? LOCTEXT("PropertyRowNeedsAsset", "Assign the object to pick one of its properties.")
						: LOCTEXT("PropertyRowNeedsClass", "Pick the class of the object to pick one of its properties.");
				}

				TArray<const FProperty*> Properties;
				FAnimNextParamType Type;
				if (GetPickedProperties(Class, FieldProperty, Properties))
				{
					TArray<FText> Names;
					for (const FProperty* Property : Properties)
					{
						Names.Add(Property->GetDisplayNameText());
					}
					PropertyLabel = FText::Join(INVTEXT("."), Names);
					Type = FAnimNextParamType::FromProperty(Properties.Last());
				}
				else if (Field != nullptr && !Field->Property.IsPathToFieldEmpty())
				{
					PropertyLabel = FText::Format(LOCTEXT("MissingProperty", "{0} (not found)"), FText::FromString(Field->Property.ToString()));
				}
				else
				{
					PropertyLabel = LOCTEXT("NoProperty", "Select a property");
				}

				PropertyIcon = nullptr;
				PropertyColor = FSlateColor::UseForeground();
				if (Type.IsValid())
				{
					const FEdGraphPinType PinType = UncookedOnly::FUtils::GetPinTypeFromParamType(Type);
					PropertyIcon = FBlueprintEditorUtils::GetIconFromPin(PinType, true);
					PropertyColor = FSlateColor(GetDefault<UEdGraphSchema_K2>()->GetPinTypeColor(PinType));
				}
			}

		private:
			const FUAFNativeCall* GetCall() const
			{
				const FUAFPropertyBinding* Binding = Context.GetBinding ? Context.GetBinding() : nullptr;
				return Binding != nullptr && Binding->SourceType == EUAFBindingSourceType::Native ? &Binding->NativeCall : nullptr;
			}

			// The class Data Asset Property reads, from the same rule its typing uses.
			const UClass* ResolveClass() const
			{
				const FUAFNativeCall* Call = GetCall();
				if (Call == nullptr)
				{
					return nullptr;
				}

				const auto GetArgumentType = [](const FUAFFunctionArgument& InArgument)
				{
					return UncookedOnly::NativeBindingUtils::GetArgumentType(InArgument);
				};
				return ObjectField::ResolveClass(FNativeTypeContext{ Call->GetArguments(), GetArgumentType }, ObjectInput, FieldClass.Get());
			}

			// Whether the object is bound to a type too generic to list properties, so the user picks the class.
			bool NeedsFieldClass() const
			{
				const FUAFNativeCall* Call = GetCall();
				if (Call == nullptr)
				{
					return false;
				}

				const auto GetArgumentType = [](const FUAFFunctionArgument& InArgument)
				{
					return UncookedOnly::NativeBindingUtils::GetArgumentType(InArgument);
				};
				return ObjectField::NeedsFieldClass(FNativeTypeContext{ Call->GetArguments(), GetArgumentType }, ObjectInput);
			}

			const FUAFObjectFieldReference* GetField() const
			{
				const FUAFNativeCall* Call = GetCall();
				if (Call == nullptr)
				{
					return nullptr;
				}

				const auto GetArgumentType = [](const FUAFFunctionArgument& InArgument)
				{
					return UncookedOnly::NativeBindingUtils::GetArgumentType(InArgument);
				};
				const FNativeTypeContext TypeContext{ Call->GetArguments(), GetArgumentType };
				return ObjectField::FindField(TypeContext, FieldInput);
			}

			bool IsAssetConstant() const
			{
				const FUAFNativeCall* Call = GetCall();
				const FUAFFunctionArgument* Argument = Call != nullptr
					? Call->GetArguments().FindByPredicate([this](const FUAFFunctionArgument& InArgument)
						{
							return InArgument.GetName() == ObjectInput;
						})
					: nullptr;
				const FBindableObject* Asset = Argument != nullptr ? Argument->GetValue().GetPtr<const FBindableObject>() : nullptr;
				return Asset != nullptr && !Asset->HasBinding();
			}

			const UClass* GetFieldClass() const
			{
				return FieldClass.Get();
			}

			bool IsPropertyRowEnabled() const
			{
				return bPropertyRowEnabled;
			}

			// InProperty when objects of InClass have it, and the members of it down to the one the binding reads.
			bool GetPickedProperties(const UClass* InClass, const FProperty* InProperty, TArray<const FProperty*>& OutProperties) const
			{
				const FUAFPropertyBinding* Binding = Context.GetBinding ? Context.GetBinding() : nullptr;
				const UClass* OwnerClass = InProperty != nullptr ? InProperty->GetOwnerClass() : nullptr;
				if (InClass == nullptr || OwnerClass == nullptr || !InClass->IsChildOf(OwnerClass) || Binding == nullptr)
				{
					return false;
				}

				OutProperties.Add(InProperty);
				for (const FPropertyBindingPathSegment& Segment : Binding->SubPropertyPath.GetSegments())
				{
					// Each member is in the type of the one before, a struct or an object's class, as the runtime follows them.
					const FStructProperty* StructProperty = CastField<FStructProperty>(OutProperties.Last());
					const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(OutProperties.Last());
					const UStruct* Owner = StructProperty != nullptr ? static_cast<const UStruct*>(StructProperty->Struct)
						: (ObjectProperty != nullptr ? ObjectProperty->PropertyClass.Get() : nullptr);
					const FProperty* Member = Owner != nullptr ? Owner->FindPropertyByName(Segment.GetName()) : nullptr;
					if (Member == nullptr)
					{
						return false;
					}
					OutProperties.Add(Member);
				}
				return true;
			}

			FText GetPropertyRowTooltip() const
			{
				return PropertyRowTooltip;
			}

			FText GetPropertyLabel() const
			{
				return PropertyLabel;
			}

			const FSlateBrush* GetPropertyIcon() const
			{
				return PropertyIcon;
			}

			FSlateColor GetPropertyColor() const
			{
				return PropertyColor;
			}

			TSharedRef<SWidget> MakePropertyPicker()
			{
				const UClass* Class = ResolveClass();
				if (Class == nullptr)
				{
					return SNew(SBox)
						.Padding(8.f)
						[
							SNew(STextBlock)
							.Text(GetPropertyRowTooltip())
						];
				}

				FVariablePickerExternalGroup Group;
				Group.Id = ObjectInput;
				Group.DisplayName = Class->GetDisplayNameText();
				Group.TooltipText = Class->GetDisplayNameText();
				Group.Struct = Class;
				Group.FilterField = [](TNotNull<const FProperty*> InProperty) { return ObjectField::IsReadableProperty(InProperty); };

				FVariablePickerArgs PickerArgs;
				PickerArgs.bShowVariables = false;
				PickerArgs.ExternalGroups.Add(MoveTemp(Group));
				if (Context.TargetType.IsValid())
				{
					PickerArgs.CompatibleTypes = { Context.TargetType };
				}
				else
				{
					PickerArgs.bAllowStructExpansion = true;
				}

				const TWeakObjectPtr<const UClass> WeakClass = Class;
				PickerArgs.OnExternalFieldPicked = FOnExternalFieldPicked::CreateSPLambda(this,
					[this, WeakClass](FName, const TArray<FName>& InFieldPath, const FAnimNextParamType&)
					{
						if (WeakClass.IsValid() && !InFieldPath.IsEmpty())
						{
							SetField(WeakClass.Get(), InFieldPath[0], TArrayView<const FName>(InFieldPath).RightChop(1));
						}
						FSlateApplication::Get().DismissAllMenus();
					});

				return SNew(SVariablePicker).Args(MoveTemp(PickerArgs));
			}

			void HandleSetClass(const UClass* InClass)
			{
				PickedClass = InClass;
				Refresh();
			}

			// Sets the field to InProperty of InClass, and the binding's member path to InMemberPath.
			void SetField(const UClass* InClass, FName InProperty, TConstArrayView<FName> InMemberPath) const
			{
				const FUAFObjectFieldReference Field(FindFProperty<FProperty>(InClass, InProperty));

				const FText TransactionName = LOCTEXT("SetObjectFieldTransaction", "Set Object Property");
				Context.EditBinding(TransactionName, [this, &Field, InMemberPath](FUAFPropertyBinding& InOutBinding)
				{
					const TInstancedStruct<FBindableValueBase> FieldValue =
						TInstancedStruct<FBindableValueBase>::Make<FBindableStruct>(FBindableStruct(Field));
					if (!UncookedOnly::NativeBindingUtils::SetArgument(InOutBinding.NativeCall, FieldInput, FieldValue))
					{
						return false;
					}

					// After the field, since the field decides the type the path starts from.
					return UncookedOnly::NativeBindingUtils::SetMemberPath(InOutBinding, InMemberPath);
				});
			}

			FNativeBindingCustomizationContext Context;
			FName ObjectInput;
			FName FieldInput;

			// The class picked in the class row. The field only keeps the class of a picked property, so until one is picked, this keeps the class.
			TWeakObjectPtr<const UClass> PickedClass;

			// What the rows show, found by Refresh rather than on every frame.
			TWeakObjectPtr<const UClass> FieldClass;
			bool bPropertyRowEnabled = false;
			FText PropertyRowTooltip;
			FText PropertyLabel;
			const FSlateBrush* PropertyIcon = nullptr;
			FSlateColor PropertyColor = FSlateColor::UseForeground();
		};
	}

	TSharedRef<INativeBindingCustomization> MakeObjectFieldCustomization(FName InObjectInput, FName InFieldInput)
	{
		return MakeShared<Private::FObjectFieldCustomization>(InObjectInput, InFieldInput);
	}

	void RegisterNativeBindingCustomizations()
	{
		FNativeBindingCustomizationRegistry::Register(DataAssetProperty::FunctionId, [](const FNativeBindingCustomizationContext&)
		{
			return MakeObjectFieldCustomization(DataAssetProperty::AssetInput, DataAssetProperty::FieldInput);
		});
	}

	void UnregisterNativeBindingCustomizations()
	{
		FNativeBindingCustomizationRegistry::Unregister(DataAssetProperty::FunctionId);
	}
}

#undef LOCTEXT_NAMESPACE
