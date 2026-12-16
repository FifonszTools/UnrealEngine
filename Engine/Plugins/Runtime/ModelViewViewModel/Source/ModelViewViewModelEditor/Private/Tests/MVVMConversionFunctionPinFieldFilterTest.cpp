// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/MVVMConversionFunctionPinFieldFilterTest.h"

#include "Bindings/ConversionLibraries/MVVMSlateBrushConversionLibrary.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Image.h"
#include "Components/Widget.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Framework/MVVMConversionHelper.h"
#include "K2Node.h"
#include "K2Node_CallFunction.h"
#include "K2Node_Select.h"
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetTextLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "MVVMBlueprintView.h"
#include "MVVMBlueprintViewConversionFunction.h"
#include "MVVMEditorSubsystem.h"
#include "MVVMWidgetBlueprintExtension_View.h"
#include "UObject/Package.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintFactory.h"
#include "Widgets/SMVVMFunctionParameter.h"
#include "Widgets/SMVVMViewModelBindingListWidget.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MVVMConversionFunctionPinFieldFilterTest)

#if WITH_AUTOMATION_WORKER

// Regression test for UE-347237: picking a field for an argument of a K2 node conversion function (eg. the Texture pin of
// "Set Texture Parameter (Brush)" for a soft texture) offered fields of every type, because SFunctionParameter only had a type to
// filter against when the conversion function was a UFunction.
// The fields offered must be exactly the ones the pin accepts once assigned.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMVVMConversionFunctionPinFieldFilterTest, "System.Plugins.MVVM.ConversionFunctionPinFieldFilter", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMVVMConversionFunctionPinFieldFilterTest::RunTest(const FString& Parameters)
{
	UMVVMEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>() : nullptr;
	UTEST_NOT_NULL("MVVM editor subsystem", Subsystem);
	// The node class is private to ModelViewViewModelBlueprint.
	UClass* SoftTextureNodeClass = FindObject<UClass>(nullptr, TEXT("/Script/ModelViewViewModelBlueprint.MVVMK2Node_SetSoftTextureParameter"));
	UTEST_NOT_NULL("MVVMK2Node_SetSoftTextureParameter", SoftTextureNodeClass);

	UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Temp/MVVMConversionFunctionPinFieldFilterTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	UWidgetBlueprintFactory* Factory = NewObject<UWidgetBlueprintFactory>();
	Factory->ParentClass = UUserWidget::StaticClass();
	UWidgetBlueprint* WidgetBlueprint = Cast<UWidgetBlueprint>(Factory->FactoryCreateNew(UWidgetBlueprint::StaticClass(), Package, TEXT("WBP_ConversionFunctionPinFieldFilter"), RF_Public | RF_Standalone | RF_Transactional, nullptr, GWarn));
	UTEST_NOT_NULL("Widget blueprint", WidgetBlueprint);
	ON_SCOPE_EXIT
	{
		// The undo buffer can still reference the blueprint, so it is marked garbage instead of waiting for the garbage collector.
		Package->SetDirtyFlag(false);
		WidgetBlueprint->ClearFlags(RF_Public | RF_Standalone);
		WidgetBlueprint->MarkAsGarbage();
	};
	UTEST_NOT_NULL("MVVM view", Subsystem->RequestView(WidgetBlueprint));

	UImage* Image = WidgetBlueprint->WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("Image"));
	Image->bIsVariable = true;
	WidgetBlueprint->WidgetTree->RootWidget = Image;
	UClass* ViewModelClass = UMVVMConversionFunctionPinFieldFilterTestViewModel::StaticClass();
	UTEST_TRUE("Viewmodel added", Subsystem->AddViewModel(WidgetBlueprint, ViewModelClass).IsValid());
	FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);

	// The field selector filters by type only with this setting.
	UMVVMWidgetBlueprintExtension_View* ExtensionView = UMVVMWidgetBlueprintExtension_View::GetExtension<UMVVMWidgetBlueprintExtension_View>(WidgetBlueprint);
	UTEST_NOT_NULL("View extension", ExtensionView);
	FMVVMViewBindingFilterSettings FilterSettings = ExtensionView->GetFilterSettings();
	FilterSettings.FilterFlags = EFilterFlag::All;
	ExtensionView->SetFilterSettings(FilterSettings);

	// Image.Brush <- SetSoftTextureParameter(Brush, ParameterName, Texture)
	const FGuid BindingId = Subsystem->AddBinding(WidgetBlueprint).BindingId;
	auto GetBinding = [Subsystem, WidgetBlueprint, BindingId]() { return Subsystem->GetView(WidgetBlueprint)->GetBinding(BindingId); };
	FString PathError;
	Subsystem->SetDestinationPathForBinding(WidgetBlueprint, *GetBinding(), Subsystem->ResolvePropertyPath(WidgetBlueprint, Image, TEXT("Brush"), PathError), false);
	UTEST_TRUE(TEXT("Destination path: ") + PathError, PathError.IsEmpty());
	Subsystem->SetSourceToDestinationConversionFunction(WidgetBlueprint, *GetBinding(), FMVVMBlueprintFunctionReference(TSubclassOf<UK2Node>(SoftTextureNodeClass)));
	UTEST_NOT_NULL("Conversion function", GetBinding()->Conversion.GetConversionFunction(true));

	const FName TexturePinName(TEXT("Texture"));
	const FMVVMBlueprintPinId TexturePinId(MakeArrayView(&TexturePinName, 1));
	TSharedRef<UE::MVVM::SFunctionParameter> FunctionParameter = SNew(UE::MVVM::SFunctionParameter, WidgetBlueprint)
		.BindingId(BindingId)
		.ParameterId(TexturePinId);
	const UE::MVVM::FFieldSelectionContext SelectionContext = FunctionParameter->GetSelectedSelectionContext();
	UTEST_NULL("A node argument has no FProperty", SelectionContext.AssignableTo);
	TestNotNull(TEXT("The selection context targets the node's Texture pin"), SelectionContext.AssignableToPin.Get());

	// The same iterator SFieldSelectorMenu builds for that context: readable, notifying fields.
	UE::MVVM::FFieldIterator_Bindable FieldIterator(WidgetBlueprint, UE::MVVM::EFieldVisibility::Readable | UE::MVVM::EFieldVisibility::Notify, SelectionContext.AssignableTo);
	FieldIterator.SetAssignableToPin(SelectionContext.AssignableToPin);

	TSet<FName> OfferedFields;
	for (const FFieldVariant& Field : FieldIterator.GetFields(ViewModelClass, NAME_None, nullptr))
	{
		OfferedFields.Add(Field.GetFName());
	}

	auto DoesPinAcceptField = [this, Subsystem, WidgetBlueprint, ViewModelClass, &GetBinding, &TexturePinId](FName FieldName)
	{
		FString FieldPathError;
		const FMVVMBlueprintPropertyPath Path = Subsystem->ResolvePropertyPath(WidgetBlueprint, ViewModelClass, FieldName.ToString(), FieldPathError);
		if (!Path.IsValid())
		{
			AddError(FString::Printf(TEXT("%s did not resolve: %s"), *FieldName.ToString(), *FieldPathError));
			return false;
		}
		Subsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *GetBinding(), TexturePinId, Path, true);
		const bool bAccepted = Subsystem->GetPathForConversionFunctionArgument(WidgetBlueprint, *GetBinding(), TexturePinId, true) == Path;
		Subsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *GetBinding(), TexturePinId, FMVVMBlueprintPropertyPath(), true);
		return bAccepted;
	};

	TestFalse(TEXT("int is not offered for a soft texture pin"), OfferedFields.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntValue)));
	TestFalse(TEXT("float is not offered for a soft texture pin"), OfferedFields.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, FloatValue)));
	TestFalse(TEXT("text is not offered for a soft texture pin"), OfferedFields.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextValue)));
	TestFalse(TEXT("material is not offered for a soft texture pin"), OfferedFields.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, MaterialValue)));
	TestTrue(TEXT("soft texture is offered for a soft texture pin"), OfferedFields.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, SoftTextureValue)));

	const FName CandidateFields[] =
	{
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, FloatValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextureValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, SoftTextureValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, MaterialValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, StringValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntArrayValue),
		GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, SoftTextureArrayValue),
	};
	for (const FName FieldName : CandidateFields)
	{
		const bool bOffered = OfferedFields.Contains(FieldName);
		const bool bAccepted = DoesPinAcceptField(FieldName);
		TestEqual(FString::Printf(TEXT("%s is offered (%d) exactly when the pin accepts it (%d)"), *FieldName.ToString(), bOffered, bAccepted), bOffered, bAccepted);
	}

	TestTrue(TEXT("An object leading to a field the pin accepts is offered as a path"), OfferedFields.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, ChildViewModel)));

	// The Texture input is a single soft texture: an array of them is not a conversion candidate (CanCreateConnection refuses it).
	const FProperty* BrushProperty = UImage::StaticClass()->FindPropertyByName(TEXT("Brush"));
	const FProperty* SoftTextureArrayProperty = ViewModelClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, SoftTextureArrayValue));
	UTEST_NOT_NULL("UImage::Brush", BrushProperty);
	const bool bSoftTextureArrayCandidate = Subsystem->GetConversionFunctions(WidgetBlueprint, SoftTextureArrayProperty, BrushProperty).ContainsByPredicate([SoftTextureNodeClass](const UE::MVVM::FConversionFunctionValue& Conversion)
		{
			return Conversion.IsNode() && Conversion.GetNode() == SoftTextureNodeClass;
		});
	TestFalse(TEXT("Set Soft Texture Parameter is not a conversion candidate for an array of soft textures"), bSoftTextureArrayCandidate);

	// A path is only a way to a value: the object itself cannot be selected as the value, which the pin would refuse.
	const FProperty* ChildViewModelProperty = ViewModelClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, ChildViewModel));
	const FProperty* SoftTextureProperty = ViewModelClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, SoftTextureValue));
	TestFalse(TEXT("The object leading to a compatible field cannot be selected as the value"), FieldIterator.CanSelectAsValue(ViewModelClass, UE::MVVM::FMVVMConstFieldVariant(ChildViewModelProperty), false));
	TestTrue(TEXT("The soft texture can be selected as the value"), FieldIterator.CanSelectAsValue(ViewModelClass, UE::MVVM::FMVVMConstFieldVariant(SoftTextureProperty), false));

	// Double-clicking a field selects it right away: a field that cannot be the value must not select an empty path, which would clear the argument.
	{
		TArray<FMVVMBlueprintPropertyPath> DoubleClickedPaths;
		TSharedRef<UE::MVVM::SSourceBindingList> BindingList = SNew(UE::MVVM::SSourceBindingList, WidgetBlueprint)
			.FieldVisibilityFlags(UE::MVVM::EFieldVisibility::Readable | UE::MVVM::EFieldVisibility::Notify)
			.AssignableToPin(SelectionContext.AssignableToPin)
			.OnDoubleClicked_Lambda([&DoubleClickedPaths](const FMVVMBlueprintPropertyPath& Path)
				{
					DoubleClickedPaths.Add(Path);
				});
		BindingList->AddViewModels(Subsystem->GetView(WidgetBlueprint)->GetViewModels());
		UTEST_EQUAL("The binding list has the viewmodel source", BindingList->Sources.Num(), 1);
		const UE::PropertyViewer::SPropertyViewer::FHandle ViewModelHandle = BindingList->Sources[0].Value;

		const FFieldVariant ChildViewModelField(ChildViewModelProperty);
		BindingList->HandleDoubleClicked(ViewModelHandle, MakeArrayView(&ChildViewModelField, 1));
		TestEqual(TEXT("Double-clicking the object leading to a compatible field selects nothing"), DoubleClickedPaths.Num(), 0);

		const FFieldVariant SoftTextureField(SoftTextureProperty);
		BindingList->HandleDoubleClicked(ViewModelHandle, MakeArrayView(&SoftTextureField, 1));
		if (TestEqual(TEXT("Double-clicking the soft texture selects it"), DoubleClickedPaths.Num(), 1))
		{
			TestTrue(TEXT("The double-clicked soft texture path is valid"), DoubleClickedPaths[0].IsValid());
		}
	}

	// K2Node_GenericToText has a wildcard input, which pin type compatibility accepts for any type, but the node refuses everything except numbers,
	// strings and a few structs (UK2Node::IsConnectionDisallowed). Offering it, or a field, it then refuses leaves the binding with an unlinked pin that fails to compile.
	UClass* GenericToTextClass = FindObject<UClass>(nullptr, TEXT("/Script/BlueprintGraph.K2Node_GenericToText"));
	UTEST_NOT_NULL("K2Node_GenericToText", GenericToTextClass);
	const FProperty* ToolTipTextProperty = UWidget::StaticClass()->FindPropertyByName(UWidget::FFieldNotificationClassDescriptor::ToolTipText.GetName());
	UTEST_NOT_NULL("UWidget::ToolTipText", ToolTipTextProperty);

	auto IsGenericToTextCandidate = [Subsystem, WidgetBlueprint, ViewModelClass, ToolTipTextProperty, GenericToTextClass](FName SourceName)
	{
		const FProperty* Source = ViewModelClass->FindPropertyByName(SourceName);
		return Subsystem->GetConversionFunctions(WidgetBlueprint, Source, ToolTipTextProperty).ContainsByPredicate([GenericToTextClass](const UE::MVVM::FConversionFunctionValue& Conversion)
			{
				return Conversion.IsNode() && Conversion.GetNode() == GenericToTextClass;
			});
	};
	// K2 nodes are only conversion candidates when the project lists them (ConversionFunctionFilter=AllowedList, eg. FortniteGame/Config/DefaultModelViewViewModel.ini).
	const bool bIsGenericToTextListed = Subsystem->GetConversionFunctions(WidgetBlueprint, nullptr, nullptr).ContainsByPredicate([GenericToTextClass](const UE::MVVM::FConversionFunctionValue& Conversion)
		{
			return Conversion.IsNode() && Conversion.GetNode() == GenericToTextClass;
		});
	if (bIsGenericToTextListed)
	{
		TestTrue(TEXT("To Text is a conversion candidate for an int"), IsGenericToTextCandidate(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntValue)));
		TestFalse(TEXT("To Text is not a conversion candidate for a texture it refuses"), IsGenericToTextCandidate(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextureValue)));
		// The node accepts an int array (UK2Node's wildcard container hooks default to true), but it converts it to an empty text at runtime.
		TestFalse(TEXT("To Text is not a conversion candidate for an int array"), IsGenericToTextCandidate(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntArrayValue)));
	}
	else
	{
		AddInfo(TEXT("To Text candidate checks skipped: K2Node_GenericToText is not an allowed conversion function in this project."));
	}

	// Image.ToolTipText <- GenericToText(Value)
	const FGuid ToTextBindingId = Subsystem->AddBinding(WidgetBlueprint).BindingId;
	auto GetToTextBinding = [Subsystem, WidgetBlueprint, ToTextBindingId]() { return Subsystem->GetView(WidgetBlueprint)->GetBinding(ToTextBindingId); };
	Subsystem->SetDestinationPathForBinding(WidgetBlueprint, *GetToTextBinding(), Subsystem->ResolvePropertyPath(WidgetBlueprint, Image, TEXT("ToolTipText"), PathError), false);
	UTEST_TRUE(TEXT("To Text destination path: ") + PathError, PathError.IsEmpty());
	Subsystem->SetSourceToDestinationConversionFunction(WidgetBlueprint, *GetToTextBinding(), FMVVMBlueprintFunctionReference(TSubclassOf<UK2Node>(GenericToTextClass)));
	UTEST_NOT_NULL("To Text conversion function", GetToTextBinding()->Conversion.GetConversionFunction(true));

	const FName ValuePinName(TEXT("Value"));
	const FMVVMBlueprintPinId ValuePinId(MakeArrayView(&ValuePinName, 1));
	TSharedRef<UE::MVVM::SFunctionParameter> ValueParameter = SNew(UE::MVVM::SFunctionParameter, WidgetBlueprint)
		.BindingId(ToTextBindingId)
		.ParameterId(ValuePinId);
	const UE::MVVM::FFieldSelectionContext ValueSelectionContext = ValueParameter->GetSelectedSelectionContext();
	TestNotNull(TEXT("The selection context targets the To Text Value pin"), ValueSelectionContext.AssignableToPin.Get());

	UE::MVVM::FFieldIterator_Bindable ValueFieldIterator(WidgetBlueprint, UE::MVVM::EFieldVisibility::Readable | UE::MVVM::EFieldVisibility::Notify, ValueSelectionContext.AssignableTo);
	ValueFieldIterator.SetAssignableToPin(ValueSelectionContext.AssignableToPin);
	TSet<FName> OfferedForValue;
	for (const FFieldVariant& Field : ValueFieldIterator.GetFields(ViewModelClass, NAME_None, nullptr))
	{
		OfferedForValue.Add(Field.GetFName());
	}

	auto DoesValuePinAcceptField = [this, Subsystem, WidgetBlueprint, ViewModelClass, &GetToTextBinding, &ValuePinId](FName FieldName)
	{
		FString FieldPathError;
		const FMVVMBlueprintPropertyPath Path = Subsystem->ResolvePropertyPath(WidgetBlueprint, ViewModelClass, FieldName.ToString(), FieldPathError);
		if (!Path.IsValid())
		{
			AddError(FString::Printf(TEXT("%s did not resolve: %s"), *FieldName.ToString(), *FieldPathError));
			return false;
		}
		Subsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *GetToTextBinding(), ValuePinId, Path, true);
		const bool bAccepted = Subsystem->GetPathForConversionFunctionArgument(WidgetBlueprint, *GetToTextBinding(), ValuePinId, true) == Path;
		Subsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *GetToTextBinding(), ValuePinId, FMVVMBlueprintPropertyPath(), true);
		return bAccepted;
	};

	TestTrue(TEXT("int is offered for To Text"), OfferedForValue.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntValue)));
	TestFalse(TEXT("texture is not offered for To Text"), OfferedForValue.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextureValue)));
	// Stricter than the link: the pin accepts the int array, which To Text converts to an empty text at runtime.
	TestFalse(TEXT("int array is not offered for To Text"), OfferedForValue.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntArrayValue)));
	for (const FName FieldName : CandidateFields)
	{
		if (FieldName == GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, IntArrayValue))
		{
			continue;
		}
		const bool bOffered = OfferedForValue.Contains(FieldName);
		const bool bAccepted = DoesValuePinAcceptField(FieldName);
		TestEqual(FString::Printf(TEXT("To Text: %s is offered (%d) exactly when the pin accepts it (%d)"), *FieldName.ToString(), bOffered, bAccepted), bOffered, bAccepted);
	}

	// Once Value is bound to the int, To Text's wildcard input takes the int type. Picking another field replaces that binding, so the fields offered
	// are the ones the input accepts once unbound: a float or a string still are.
	FString IntPathError;
	Subsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *GetToTextBinding(), ValuePinId,
		Subsystem->ResolvePropertyPath(WidgetBlueprint, ViewModelClass, TEXT("IntValue"), IntPathError), true);
	const UEdGraphPin* BoundValuePin = Subsystem->GetConversionFunctionArgumentPin(WidgetBlueprint, *GetToTextBinding(), ValuePinId, true);
	TestTrue(TEXT("Value is bound to the int"), BoundValuePin && BoundValuePin->LinkedTo.Num() > 0);
	TestTrue(TEXT("Value took the int type"), BoundValuePin && BoundValuePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Int);

	TSharedRef<UE::MVVM::SFunctionParameter> BoundValueParameter = SNew(UE::MVVM::SFunctionParameter, WidgetBlueprint)
		.BindingId(ToTextBindingId)
		.ParameterId(ValuePinId);
	const UE::MVVM::FFieldSelectionContext BoundValueSelectionContext = BoundValueParameter->GetSelectedSelectionContext();
	UE::MVVM::FFieldIterator_Bindable BoundValueFieldIterator(WidgetBlueprint, UE::MVVM::EFieldVisibility::Readable | UE::MVVM::EFieldVisibility::Notify, BoundValueSelectionContext.AssignableTo);
	BoundValueFieldIterator.SetAssignableToPin(BoundValueSelectionContext.AssignableToPin);
	TSet<FName> OfferedForBoundValue;
	for (const FFieldVariant& Field : BoundValueFieldIterator.GetFields(ViewModelClass, NAME_None, nullptr))
	{
		OfferedForBoundValue.Add(Field.GetFName());
	}
	TestTrue(TEXT("A float is still offered for a Value bound to an int"), OfferedForBoundValue.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, FloatValue)));
	TestTrue(TEXT("A string is still offered for a Value bound to an int"), OfferedForBoundValue.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, StringValue)));
	// Nothing converts a Vector2D to an int: it is only offered because To Text accepts it once the int binding is replaced.
	TestTrue(TEXT("A Vector2D is still offered for a Value bound to an int"), OfferedForBoundValue.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, Vector2DValue)));
	TestFalse(TEXT("A texture is still not offered for a Value bound to an int"), OfferedForBoundValue.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextureValue)));
	TestTrue(TEXT("Replacing the int with the Vector2D is accepted"), DoesValuePinAcceptField(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, Vector2DValue)));

	// K2Node_FormatText creates its argument pins from its Format text (PinNames), not in a new node of the class.
	// A bound argument takes the type of what is linked to it, and goes back to a wildcard once unbound.
	UClass* FormatTextClass = FindObject<UClass>(nullptr, TEXT("/Script/BlueprintGraph.K2Node_FormatText"));
	UTEST_NOT_NULL("K2Node_FormatText", FormatTextClass);
	const FGuid FormatBindingId = Subsystem->AddBinding(WidgetBlueprint).BindingId;
	auto GetFormatBinding = [Subsystem, WidgetBlueprint, FormatBindingId]() { return Subsystem->GetView(WidgetBlueprint)->GetBinding(FormatBindingId); };
	Subsystem->SetDestinationPathForBinding(WidgetBlueprint, *GetFormatBinding(), Subsystem->ResolvePropertyPath(WidgetBlueprint, Image, TEXT("ToolTipText"), PathError), false);
	UTEST_TRUE(TEXT("Format Text destination path: ") + PathError, PathError.IsEmpty());
	Subsystem->SetSourceToDestinationConversionFunction(WidgetBlueprint, *GetFormatBinding(), FMVVMBlueprintFunctionReference(TSubclassOf<UK2Node>(FormatTextClass)));
	UTEST_NOT_NULL("Format Text conversion function", GetFormatBinding()->Conversion.GetConversionFunction(true));

	const FName FormatPinName(TEXT("Format"));
	UEdGraphPin* FormatPin = Subsystem->GetConversionFunctionArgumentPin(WidgetBlueprint, *GetFormatBinding(), FMVVMBlueprintPinId(MakeArrayView(&FormatPinName, 1)), true);
	UTEST_NOT_NULL("Format pin", FormatPin);
	GetDefault<UEdGraphSchema_K2>()->TrySetDefaultText(*FormatPin, FText::FromString(TEXT("{Arg}")));

	const FName ArgPinName(TEXT("Arg"));
	const FMVVMBlueprintPinId ArgPinId(MakeArrayView(&ArgPinName, 1));
	FString ArgPathError;
	Subsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *GetFormatBinding(), ArgPinId,
		Subsystem->ResolvePropertyPath(WidgetBlueprint, ViewModelClass, TEXT("IntValue"), ArgPathError), true);
	const UEdGraphPin* BoundArgPin = Subsystem->GetConversionFunctionArgumentPin(WidgetBlueprint, *GetFormatBinding(), ArgPinId, true);
	UTEST_NOT_NULL("Format Text has the Arg pin of its Format text", BoundArgPin);
	TestTrue(TEXT("Arg is bound to the int"), BoundArgPin->LinkedTo.Num() > 0 && BoundArgPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Int);

	TSharedRef<UE::MVVM::SFunctionParameter> ArgParameter = SNew(UE::MVVM::SFunctionParameter, WidgetBlueprint)
		.BindingId(FormatBindingId)
		.ParameterId(ArgPinId);
	const UE::MVVM::FFieldSelectionContext ArgSelectionContext = ArgParameter->GetSelectedSelectionContext();
	UE::MVVM::FFieldIterator_Bindable ArgFieldIterator(WidgetBlueprint, UE::MVVM::EFieldVisibility::Readable | UE::MVVM::EFieldVisibility::Notify, ArgSelectionContext.AssignableTo);
	ArgFieldIterator.SetAssignableToPin(ArgSelectionContext.AssignableToPin);
	TSet<FName> OfferedForBoundArg;
	for (const FFieldVariant& Field : ArgFieldIterator.GetFields(ViewModelClass, NAME_None, nullptr))
	{
		OfferedForBoundArg.Add(Field.GetFName());
	}
	TestFalse(TEXT("A Vector2D is not offered for a Format Text argument"), OfferedForBoundArg.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, Vector2DValue)));

	// The argument pin is not on a new node of the class, so the field list tests the live pin, which keeps the int type when its path is replaced:
	// the path nodes are removed without notifying the pin (UEdGraph::RemoveNode), so K2Node_FormatText does not reset it to a wildcard.
	auto DoesArgPinAcceptField = [Subsystem, WidgetBlueprint, ViewModelClass, &GetFormatBinding, &ArgPinId](FName FieldName)
	{
		FString FieldPathError;
		const FMVVMBlueprintPropertyPath Path = Subsystem->ResolvePropertyPath(WidgetBlueprint, ViewModelClass, FieldName.ToString(), FieldPathError);
		Subsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *GetFormatBinding(), ArgPinId, Path, true);
		return Subsystem->GetPathForConversionFunctionArgument(WidgetBlueprint, *GetFormatBinding(), ArgPinId, true) == Path;
	};
	const bool bTextOfferedForBoundArg = OfferedForBoundArg.Contains(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextValue));
	const bool bTextAcceptedForBoundArg = DoesArgPinAcceptField(GET_MEMBER_NAME_CHECKED(UMVVMConversionFunctionPinFieldFilterTestViewModel, TextValue));
	TestEqual(FString::Printf(TEXT("Format Text argument bound to an int: a text is offered (%d) exactly when replacing the int with it is accepted (%d)"), bTextOfferedForBoundArg, bTextAcceptedForBoundArg),
		bTextOfferedForBoundArg, bTextAcceptedForBoundArg);

	return true;
}

// The pin filter helpers on a node with a wildcard output (K2Node_Select), which passes its input through, next to K2Node_GenericToText, which converts it to a text.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMVVMConversionNodePinHelpersTest, "System.Plugins.MVVM.ConversionNodePinHelpers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMVVMConversionNodePinHelpersTest::RunTest(const FString& Parameters)
{
	UClass* GenericToTextClass = FindObject<UClass>(nullptr, TEXT("/Script/BlueprintGraph.K2Node_GenericToText"));
	UTEST_NOT_NULL("K2Node_GenericToText", GenericToTextClass);
	const UFunction* AddIntFunction = UKismetMathLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetMathLibrary, Add_IntInt));
	const UFunction* TextToStringFunction = UKismetTextLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetTextLibrary, Conv_TextToString));
	UTEST_NOT_NULL("Add_IntInt", AddIntFunction);
	UTEST_NOT_NULL("Conv_TextToString", TextToStringFunction);

	UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(
		UUserWidget::StaticClass(),
		GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UWidgetBlueprint::StaticClass(), TEXT("MVVMConversionNodePinHelpersTest_Widget")),
		EBlueprintType::BPTYPE_Normal,
		UWidgetBlueprint::StaticClass(),
		UWidgetBlueprintGeneratedClass::StaticClass());
	ON_SCOPE_EXIT
	{
		Blueprint->ClearFlags(RF_Public | RF_Standalone);
		Blueprint->MarkAsGarbage();
	};
	UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Blueprint, MakeUniqueObjectName(Blueprint, UEdGraph::StaticClass(), TEXT("PinHelpersGraph")), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
	UTEST_NOT_NULL("Graph", Graph);
	const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();

	auto AddNode = [Graph](UClass* NodeClass, const UFunction* Function) -> UK2Node*
	{
		UK2Node* Node = NewObject<UK2Node>(Graph, NodeClass);
		if (UK2Node_CallFunction* CallFunction = Cast<UK2Node_CallFunction>(Node))
		{
			CallFunction->SetFromFunction(Function);
		}
		Graph->AddNode(Node, /*bFromUI*/ false, /*bSelectNewNode*/ false);
		Node->AllocateDefaultPins();
		return Node;
	};

	UK2Node_Select* SelectNode = CastChecked<UK2Node_Select>(AddNode(UK2Node_Select::StaticClass(), nullptr));
	TArray<UEdGraphPin*> OptionPins;
	SelectNode->GetOptionPins(OptionPins);
	UTEST_TRUE("Select has options", OptionPins.Num() > 0);
	UEdGraphPin* SelectOptionPin = OptionPins[0];
	UK2Node* ToTextNode = AddNode(GenericToTextClass, nullptr);
	UEdGraphPin* ToTextValuePin = ToTextNode->FindPin(TEXT("Value"), EGPD_Input);
	UTEST_NOT_NULL("To Text Value pin", ToTextValuePin);

	FEdGraphPinType IntArrayPinType;
	IntArrayPinType.PinCategory = UEdGraphSchema_K2::PC_Int;
	IntArrayPinType.ContainerType = EPinContainerType::Array;

	// An array on a single wildcard input: To Text converts it to an empty text, Select passes it through.
	UE::MVVM::FNodeConnectionVeto Veto;
	TestTrue(TEXT("To Text refuses an int array"), Veto.IsDisallowed(*ToTextValuePin, IntArrayPinType));
	TestFalse(TEXT("Select accepts an int array on an option"), Veto.IsDisallowed(*SelectOptionPin, IntArrayPinType));

	// K2Node_ConvertAsset also has a wildcard output, but refuses arrays through its wildcard container hooks, as the K2 schema does.
	UClass* ConvertAssetClass = FindObject<UClass>(nullptr, TEXT("/Script/BlueprintGraph.K2Node_ConvertAsset"));
	UTEST_NOT_NULL("K2Node_ConvertAsset", ConvertAssetClass);
	UEdGraphPin* ConvertAssetInputPin = AddNode(ConvertAssetClass, nullptr)->FindPin(TEXT("Input"), EGPD_Input);
	UTEST_NOT_NULL("Convert Asset Input pin", ConvertAssetInputPin);
	FEdGraphPinType SoftObjectArrayPinType;
	SoftObjectArrayPinType.PinCategory = UEdGraphSchema_K2::PC_SoftObject;
	SoftObjectArrayPinType.PinSubCategoryObject = UObject::StaticClass();
	SoftObjectArrayPinType.ContainerType = EPinContainerType::Array;
	TestTrue(TEXT("Convert Asset refuses a soft object array"), Veto.IsDisallowed(*ConvertAssetInputPin, SoftObjectArrayPinType));
	FEdGraphPinType SoftObjectPinType = SoftObjectArrayPinType;
	SoftObjectPinType.ContainerType = EPinContainerType::None;
	TestFalse(TEXT("Convert Asset accepts a soft object"), Veto.IsDisallowed(*ConvertAssetInputPin, SoftObjectPinType));

	// Bind both inputs to an int and their outputs to typed inputs, as a binding does.
	UTEST_TRUE("Int linked to the Select option", Schema->TryCreateConnection(AddNode(UK2Node_CallFunction::StaticClass(), AddIntFunction)->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output), SelectOptionPin));
	UTEST_TRUE("Select linked to an int input", Schema->TryCreateConnection(SelectNode->GetReturnValuePin(), AddNode(UK2Node_CallFunction::StaticClass(), AddIntFunction)->FindPin(TEXT("A"), EGPD_Input)));
	UTEST_TRUE("Int linked to To Text", Schema->TryCreateConnection(AddNode(UK2Node_CallFunction::StaticClass(), AddIntFunction)->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output), ToTextValuePin));
	UTEST_TRUE("To Text linked to a text input", Schema->TryCreateConnection(ToTextNode->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output), AddNode(UK2Node_CallFunction::StaticClass(), TextToStringFunction)->FindPin(TEXT("InText"), EGPD_Input)));
	UTEST_EQUAL("The Select option took the int type", SelectOptionPin->PinType.PinCategory, UEdGraphSchema_K2::PC_Int);

	// Select keeps the type of its linked return value when the option link is replaced: the live option pin is what the replacement must match.
	UE::MVVM::FUnlinkedPinTemplate SelectTemplate;
	TestTrue(TEXT("A bound Select option is tested as it is"), SelectTemplate.Get(*SelectOptionPin) == SelectOptionPin);

	// The To Text output is always a text, so only the Value link types the Value pin: it is tested unlinked.
	UE::MVVM::FUnlinkedPinTemplate ToTextTemplate;
	const UEdGraphPin* ToTextTemplatePin = ToTextTemplate.Get(*ToTextValuePin);
	TestTrue(TEXT("A bound To Text Value is tested unlinked"), ToTextTemplatePin != ToTextValuePin && ToTextTemplatePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard);

	return true;
}

#endif // WITH_AUTOMATION_WORKER
