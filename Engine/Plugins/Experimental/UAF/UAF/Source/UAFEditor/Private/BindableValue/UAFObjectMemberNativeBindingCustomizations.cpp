// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFDataAssetProperty.h"
#include "BindableValue/UAFNativeBindingCustomization.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFObjectMemberNativeFunctions.h"
#include "BindableValue/UAFPropertyBinding.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "EdGraphSchema_K2.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailChildrenBuilder.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Misc/DelayedAutoRegister.h"
#include "NativeBindingUtils.h"
#include "PropertyCustomizationHelpers.h"
#include "UncookedOnlyUtils.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "UAFObjectMemberNativeBindingCustomizations"

namespace UE::UAF::Editor::Private
{
	// Shows a Call Function call as its object, a class row when the object is bound, and a picker of the class's callable functions.
	// The picker lists the functions whose return value gives the bound property's type.
	// Every widget holds this customization weakly, since the details panel replaces it on each rebuild.
	class FCallFunctionCustomization : public INativeBindingCustomization, public TSharedFromThis<FCallFunctionCustomization>
	{
	public:
		virtual void CustomizeArguments(const FNativeBindingCustomizationContext& InContext, IDetailChildrenBuilder& InChildBuilder) override
		{
			Context = InContext;
			InContext.AddArgumentRow(ObjectMember::ObjectInput, InChildBuilder);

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
					.ToolTipText(LOCTEXT("ClassRowTooltip", "The class of the objects the bound object input holds, which has the function to call."))
				]
				.ValueContent()
				.MinDesiredWidth(250.f)
				[
					SNew(SClassPropertyEntryBox)
					.MetaClass(UObject::StaticClass())
					.AllowNone(true)
					.AllowAbstract(true)
					.SelectedClass(this, &FCallFunctionCustomization::GetReferencedClass)
					.OnSetClass(FOnSetClass::CreateSP(this, &FCallFunctionCustomization::HandleSetClass))
				];
			}

			InChildBuilder.AddCustomRow(LOCTEXT("FunctionRowSearch", "Function"))
			.IsEnabled(TAttribute<bool>::CreateSP(this, &FCallFunctionCustomization::IsFunctionRowEnabled))
			.NameContent()
			[
				SNew(STextBlock)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.Text(LOCTEXT("FunctionRowName", "Function"))
				.ToolTipText(LOCTEXT("FunctionRowTooltip", "The function to call. Only functions whose only parameter is a return value of the bound property's type are listed."))
			]
			.ValueContent()
			.MinDesiredWidth(250.f)
			[
				SNew(SComboButton)
				.ButtonContent()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 4.f, 0.f)
					[
						SNew(SImage)
						.Image(this, &FCallFunctionCustomization::GetFunctionIcon)
						.ColorAndOpacity(this, &FCallFunctionCustomization::GetFunctionColor)
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Font(IDetailLayoutBuilder::GetDetailFont())
						.Text(this, &FCallFunctionCustomization::GetFunctionLabel)
					]
				]
				.OnGetMenuContent(this, &FCallFunctionCustomization::MakeFunctionMenu)
			];
		}

		virtual void Refresh() override
		{
			const FUAFObjectFunctionReference* Reference = GetFunctionReference();
			const UFunction* ReferencedFunction = Reference != nullptr ? Reference->Function.Get() : nullptr;
			ReferencedClass = PickedClass.IsValid() ? PickedClass.Get() : (ReferencedFunction != nullptr ? ReferencedFunction->GetOwnerClass() : nullptr);
			const UClass* Class = ResolveClass();
			bFunctionRowEnabled = Context.bArgumentsEditable && Class != nullptr;

			// The call only calls the function on objects of the class that declares it, or of a subclass.
			const UFunction* Function = ReferencedFunction != nullptr && Class != nullptr && Class->IsChildOf(ReferencedFunction->GetOwnerClass())
				? ReferencedFunction
				: nullptr;
			if (Function != nullptr)
			{
				FunctionLabel = Function->GetDisplayNameText();
			}
			else if (ReferencedFunction != nullptr)
			{
				FunctionLabel = FText::Format(LOCTEXT("FunctionOfOtherClass", "{0} (not a function of this class)"), ReferencedFunction->GetDisplayNameText());
			}
			else
			{
				FunctionLabel = LOCTEXT("NoFunction", "Select a function");
			}

			FunctionIcon = nullptr;
			FunctionColor = FSlateColor::UseForeground();
			if (Function != nullptr && ObjectMember::IsCallableFunction(Function))
			{
				const FEdGraphPinType PinType = UncookedOnly::FUtils::GetPinTypeFromParamType(FAnimNextParamType::FromProperty(Function->GetReturnProperty()));
				FunctionIcon = FBlueprintEditorUtils::GetIconFromPin(PinType, true);
				FunctionColor = FSlateColor(GetDefault<UEdGraphSchema_K2>()->GetPinTypeColor(PinType));
			}
		}

	private:
		const FUAFNativeCall* GetCall() const
		{
			const FUAFPropertyBinding* Binding = Context.GetBinding ? Context.GetBinding() : nullptr;
			return Binding != nullptr && Binding->SourceType == EUAFBindingSourceType::Native ? &Binding->NativeCall : nullptr;
		}

		const FUAFFunctionArgument* FindArgument(FName InName) const
		{
			const FUAFNativeCall* Call = GetCall();
			return Call != nullptr
				? Call->GetArguments().FindByPredicate([InName](const FUAFFunctionArgument& InArgument) { return InArgument.GetName() == InName; })
				: nullptr;
		}

		const FUAFObjectFunctionReference* GetFunctionReference() const
		{
			const FUAFFunctionArgument* Argument = FindArgument(ObjectMember::FunctionInput);
			const FBindableStruct* Reference = Argument != nullptr ? Argument->GetValue().GetPtr<const FBindableStruct>() : nullptr;
			return Reference != nullptr ? Reference->GetConstantValue().GetPtr<const FUAFObjectFunctionReference>() : nullptr;
		}

		// Whether the object is bound to a type too generic to list functions, so the user picks the class.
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
			return ObjectField::NeedsFieldClass(FNativeTypeContext{ Call->GetArguments(), GetArgumentType }, ObjectMember::ObjectInput);
		}

		// The class Call Function calls into, from the same rule its typing uses.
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
			return ObjectField::ResolveClass(FNativeTypeContext{ Call->GetArguments(), GetArgumentType }, ObjectMember::ObjectInput, ReferencedClass.Get());
		}

		const UClass* GetReferencedClass() const
		{
			return ReferencedClass.Get();
		}

		bool IsFunctionRowEnabled() const
		{
			return bFunctionRowEnabled;
		}

		FText GetFunctionLabel() const
		{
			return FunctionLabel;
		}

		const FSlateBrush* GetFunctionIcon() const
		{
			return FunctionIcon;
		}

		FSlateColor GetFunctionColor() const
		{
			return FunctionColor;
		}

		TSharedRef<SWidget> MakeFunctionMenu()
		{
			constexpr bool bShouldCloseWindowAfterMenuSelection = true;
			FMenuBuilder MenuBuilder(bShouldCloseWindowAfterMenuSelection, nullptr);

			const UClass* Class = ResolveClass();
			if (Class == nullptr)
			{
				MenuBuilder.AddMenuEntry(LOCTEXT("NoClass", "Assign the object, or pick its class, first."), FText::GetEmpty(), FSlateIcon(), FUIAction());
				return MenuBuilder.MakeWidget();
			}

			TArray<const UFunction*> Functions;
			for (TFieldIterator<UFunction> It(Class, EFieldIterationFlags::IncludeSuper); It; ++It)
			{
				const UFunction* Function = *It;
				if (ObjectMember::IsCallableFunction(Function) && !Function->HasAnyFunctionFlags(FUNC_EditorOnly)
					&& UncookedOnly::NativeBindingUtils::CanBindToType(FAnimNextParamType::FromProperty(Function->GetReturnProperty()), Context.TargetType))
				{
					Functions.Add(Function);
				}
			}
			Functions.Sort([](const UFunction& InA, const UFunction& InB) { return InA.GetDisplayNameText().CompareTo(InB.GetDisplayNameText()) < 0; });

			if (Functions.IsEmpty())
			{
				MenuBuilder.AddMenuEntry(LOCTEXT("NoFunctions", "No function of this class gives this type."), FText::GetEmpty(), FSlateIcon(), FUIAction());
			}

			for (const UFunction* Function : Functions)
			{
				const FAnimNextParamType Type = FAnimNextParamType::FromProperty(Function->GetReturnProperty());
				const FText Label = FText::Format(LOCTEXT("FunctionEntry", "{0}  ({1})"), Function->GetDisplayNameText(), FText::FromString(Type.ToString()));
				const TWeakObjectPtr<UFunction> WeakFunction = const_cast<UFunction*>(Function);
				MenuBuilder.AddMenuEntry(Label, Function->GetToolTipText(), FSlateIcon(), FUIAction(FExecuteAction::CreateSPLambda(this,
					[this, WeakFunction]()
					{
						if (WeakFunction.IsValid())
						{
							SetFunction(WeakFunction.Get());
						}
					})));
			}
			return MenuBuilder.MakeWidget();
		}

		void HandleSetClass(const UClass* InClass)
		{
			PickedClass = InClass;
			Refresh();
		}

		void SetFunction(UFunction* InFunction) const
		{
			FUAFObjectFunctionReference Reference;
			Reference.Function = InFunction;

			const FText TransactionName = LOCTEXT("SetCallFunctionTransaction", "Set Function To Call");
			Context.EditBinding(TransactionName, [&Reference](FUAFPropertyBinding& InOutBinding)
			{
				const TInstancedStruct<FBindableValueBase> Value =
					TInstancedStruct<FBindableValueBase>::Make<FBindableStruct>(FBindableStruct(Reference));
				if (!UncookedOnly::NativeBindingUtils::SetArgument(InOutBinding.NativeCall, ObjectMember::FunctionInput, Value))
				{
					return false;
				}

				// A function's return value is read whole.
				UncookedOnly::NativeBindingUtils::SetMemberPath(InOutBinding, {});
				return true;
			});
		}

		FNativeBindingCustomizationContext Context;

		// The class picked in the class row. The reference only keeps the class of a picked function, so until one is picked, this keeps the class.
		TWeakObjectPtr<const UClass> PickedClass;

		// What the rows show, found by Refresh rather than on every frame.
		TWeakObjectPtr<const UClass> ReferencedClass;
		bool bFunctionRowEnabled = false;
		FText FunctionLabel;
		const FSlateBrush* FunctionIcon = nullptr;
		FSlateColor FunctionColor = FSlateColor::UseForeground();
	};

	static void RegisterObjectMemberNativeBindingCustomizations()
	{
		FNativeBindingCustomizationRegistry::Register(ObjectMember::ObjectPropertyId, [](const FNativeBindingCustomizationContext&)
		{
			return MakeObjectFieldCustomization(ObjectMember::ObjectInput, ObjectMember::FieldInput);
		});
		FNativeBindingCustomizationRegistry::Register(ObjectMember::CallFunctionId, [](const FNativeBindingCustomizationContext&)
		{
			return MakeShared<FCallFunctionCustomization>();
		});
	}

	// Registered once the engine has started, and kept until the module unloads with the registry.
	static FDelayedAutoRegisterHelper GRegisterObjectMemberNativeBindingCustomizations(EDelayedRegisterRunPhase::EndOfEngineInit,
		&RegisterObjectMemberNativeBindingCustomizations);
}

#undef LOCTEXT_NAMESPACE
