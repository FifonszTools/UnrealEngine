// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "RetargetEditor/SIKRetargetVariablesEditor.h"

#include "RetargetEditor/IKRetargetEditorController.h"
#include "RetargetEditor/IKRetargetVariableRename.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UICommandList.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "ISinglePropertyView.h"
#include "PropertyBagDetails.h"
#include "SPinTypeSelector.h"
#include "RigEditor/IKRigStructViewer.h"
#include "SPositiveActionButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Text/SInlineEditableTextBlock.h"

#define LOCTEXT_NAMESPACE "RetargetVariablesEditor"

namespace IKRetargetVariablesEditorPrivate
{
	// The characters in InName that FInstancedPropertyBag::SanitizePropertyName would replace, each listed once
	TArray<TCHAR> FindInvalidNameCharacters(const FString& InName)
	{
		TArray<TCHAR> InvalidCharacters;
		for (const TCHAR Character : InName)
		{
			const FString CharacterString = FString::ConstructFromPtrSize(&Character, 1);
			const FString SanitizedString = FInstancedPropertyBag::SanitizePropertyName(CharacterString).ToString();
			if (!SanitizedString.Equals(CharacterString, ESearchCase::IgnoreCase))
			{
				InvalidCharacters.AddUnique(Character);
			}
		}
		return InvalidCharacters;
	}

	FText MakeInvalidNameCharactersError(const TArray<TCHAR>& InInvalidCharacters)
	{
		FString ListedCharacters;
		bool bHasWhitespace = false;
		for (const TCHAR Character : InInvalidCharacters)
		{
			if (FChar::IsWhitespace(Character))
			{
				bHasWhitespace = true;
				continue;
			}
			if (!ListedCharacters.IsEmpty())
			{
				ListedCharacters.AppendChar(TEXT(' '));
			}
			ListedCharacters.AppendChar(Character);
		}

		if (!bHasWhitespace)
		{
			return FText::Format(LOCTEXT("VariableNameInvalidCharacters", "Variable names can't contain these characters: {0}"), FText::FromString(ListedCharacters));
		}
		if (ListedCharacters.IsEmpty())
		{
			return LOCTEXT("VariableNameWhitespace", "Variable names can't contain spaces or tabs.");
		}
		return FText::Format(LOCTEXT("VariableNameWhitespaceAndInvalidCharacters", "Variable names can't contain spaces, tabs or these characters: {0}"), FText::FromString(ListedCharacters));
	}

	// Inline name editor that puts the real name back when Enter is pressed on a name with characters variable names
	// can't contain. Other refused names keep the box open with the error, like the base SInlineEditableTextBlock.
	class SVariableNameTextBlock : public SInlineEditableTextBlock
	{
	public:
		void Construct(const FArguments& InArgs)
		{
			SInlineEditableTextBlock::Construct(InArgs);

			// The text box's GetText() returns the bound name, not what's being typed, so keep the typed text from the
			// verify callback, which the base class calls with it on every change
			PanelOnVerifyTextChanged = InArgs._OnVerifyTextChanged;
			SetOnVerifyTextChanged(FOnVerifyTextChanged::CreateSP(this, &SVariableNameTextBlock::HandleVerifyTextChanged));

			if (TextBox.IsValid())
			{
				TextBox->SetOnKeyDownHandler(FOnKeyDown::CreateSP(this, &SVariableNameTextBlock::HandleTextBoxKeyDown));
			}
		}

	private:
		bool HandleVerifyTextChanged(const FText& InText, FText& OutErrorMessage)
		{
			TypedText = InText.ToString();
			return !PanelOnVerifyTextChanged.IsBound() || PanelOnVerifyTextChanged.Execute(InText, OutErrorMessage);
		}

		FReply HandleTextBoxKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
		{
			if (InKeyEvent.GetKey() == EKeys::Enter && IsInEditMode() && !FindInvalidNameCharacters(TypedText).IsEmpty())
			{
				CancelEditMode();
				return FReply::Handled();
			}
			return FReply::Unhandled();
		}

		FOnVerifyTextChanged PanelOnVerifyTextChanged;

		// the text in the box while editing, as last passed to the verify callback
		FString TypedText;
	};
}


void SIKRetargetVariablesEditor::Construct(const FArguments& InArgs, TSharedRef<FIKRetargetEditorController> InEditorController)
{
    EditorController = InEditorController;
	EditorController.Pin()->SetVariablesView(SharedThis(this));
	
    TObjectPtr<UIKRetargeterController> LocalController = EditorController.Pin()->AssetController;

	BindCommands();

    ChildSlot
    [
        SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(5.0f)
        [
            SNew(SPositiveActionButton)
            .Icon(FAppStyle::Get().GetBrush("Icons.Plus"))
            .Text(LOCTEXT("AddVariableLabel", "Add Variable"))
            .OnClicked_Lambda([LocalController]()
            {
            	if (LocalController)
            	{
            		LocalController->AddNewVariable(NAME_None);
            	}
            	
                return FReply::Handled();
            })
        ]

        + SVerticalBox::Slot()
        .FillHeight(1.0f)
        [
            SAssignNew(VariablesListView, SListView<TSharedPtr<FVariableRow>>)
            .ListItemsSource(&VariableRows)
            .SelectionMode(ESelectionMode::Single)
            .OnGenerateRow(this, &SIKRetargetVariablesEditor::OnGenerateVariableRow)
        ]
    ];

    RefreshList();
}

void SIKRetargetVariablesEditor::NotifyPreChange(FProperty* PropertyAboutToChange)
{
	if (UIKRetargeter* Asset = GetAsset())
	{
		// variables are free-floating properties so we have to inject the asset into the transaction
		Asset->Modify();
	}
}

void SIKRetargetVariablesEditor::NotifyPostChange(const FPropertyChangedEvent& PropertyChangedEvent, FProperty* PropertyThatChanged)
{
	if (PropertyChangedEvent.ChangeType == EPropertyChangeType::ValueSet)
	{
		// only refresh when the value is finally set (not during interactive changes)
		RefreshList();
	}
}

TSharedRef<ITableRow> SIKRetargetVariablesEditor::OnGenerateVariableRow(
	TSharedPtr<FVariableRow> InItem,
	const TSharedRef<STableViewBase>& OwnerTable)
{
	using FVariableTableRow = STableRow<TSharedPtr<FVariableRow>>;
	TSharedRef<FVariableTableRow> Row = SNew(FVariableTableRow, OwnerTable);
	TSharedPtr<SInlineEditableTextBlock> NameWidget;

	Row->SetContent(
		SNew(SHorizontalBox)

		// rename (click the selected name again, or use the Rename command, F2 by default)
		+ SHorizontalBox::Slot()
		.FillWidth(0.3f)
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 10.0f, 0.0f) // keeps the rename box clear of the type selector, with about the same gap as between the type selector and the value
		[
			SAssignNew(NameWidget, IKRetargetVariablesEditorPrivate::SVariableNameTextBlock)
			.Text_Lambda([InItem]()
			{
				return FText::FromName(InItem->PropertyName);
			})
			.IsSelected(FIsSelected::CreateSP(Row, &FVariableTableRow::IsSelectedExclusively))
			.OnVerifyTextChanged_Lambda([this, InItem](const FText& InText, FText& OutErrorMessage)
			{
				return VerifyVariableName(InItem->PropertyName, InText, OutErrorMessage);
			})
			.OnTextCommitted_Lambda([this, InItem](const FText& NewText, ETextCommit::Type CommitType)
			{
				FText Unused;
				if (CommitType == ETextCommit::OnCleared || !VerifyVariableName(InItem->PropertyName, NewText, Unused))
				{
					return;
				}

				// a cancelled edit commits the original text; skip it so no rename is attempted
				const FName NewName(*NewText.ToString());
				if (NewName.IsEqual(InItem->PropertyName, ENameCase::CaseSensitive))
				{
					return;
				}

				const TSharedPtr<FIKRetargetEditorController> Controller = EditorController.Pin();
				if (Controller.IsValid() && Controller->AssetController)
				{
					Controller->AssetController->RenameVariable(InItem->PropertyName, NewName);
				}
			})
		]

		// type selector
		+ SHorizontalBox::Slot()
		.AutoWidth()
		[
			MakeTypeSelectorForVariable(InItem)
		]

		// value widget (uses single property editor for different types)
		+ SHorizontalBox::Slot()
		.FillWidth(0.4f)
		[
			MakeValueWidgetForVariable(InItem)
		]

		// delete
		+ SHorizontalBox::Slot()
		.AutoWidth()
		[
			SNew(SButton)
			.OnClicked_Lambda([this, InItem]()
			{
				if (EditorController.IsValid())
				{
					EditorController.Pin()->AssetController->DeleteVariable(InItem->PropertyName);
				}
				
				return FReply::Handled();
			})
			[
				SNew(SImage).Image(FAppStyle::Get().GetBrush("Icons.Delete"))
			]
		]
	);

	// the Rename command enters editing on this row; ignored while already editing so the typed text is kept
	InItem->OnRenameRequested.BindLambda([WeakNameWidget = TWeakPtr<SInlineEditableTextBlock>(NameWidget)]()
	{
		const TSharedPtr<SInlineEditableTextBlock> PinnedNameWidget = WeakNameWidget.Pin();
		if (PinnedNameWidget.IsValid() && !PinnedNameWidget->IsInEditMode())
		{
			PinnedNameWidget->EnterEditingMode();
		}
	});

	return Row;
}

FReply SIKRetargetVariablesEditor::OnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	if (CommandList.IsValid() && CommandList->ProcessCommandBindings(InKeyEvent))
	{
		return FReply::Handled();
	}
	return SCompoundWidget::OnKeyDown(InGeometry, InKeyEvent);
}

void SIKRetargetVariablesEditor::BindCommands()
{
	CommandList = MakeShared<FUICommandList>();

	CommandList->MapAction(
		FGenericCommands::Get().Rename,
		FExecuteAction::CreateSP(this, &SIKRetargetVariablesEditor::RenameSelectedVariable),
		FCanExecuteAction::CreateSP(this, &SIKRetargetVariablesEditor::HasOneSelectedVariable));
}

void SIKRetargetVariablesEditor::RenameSelectedVariable() const
{
	if (!VariablesListView.IsValid())
	{
		return;
	}

	const TArray<TSharedPtr<FVariableRow>> SelectedRows = VariablesListView->GetSelectedItems();
	if (SelectedRows.Num() == 1 && SelectedRows[0].IsValid())
	{
		SelectedRows[0]->OnRenameRequested.ExecuteIfBound();
	}
}

bool SIKRetargetVariablesEditor::HasOneSelectedVariable() const
{
	return VariablesListView.IsValid() && VariablesListView->GetNumItemsSelected() == 1;
}

bool SIKRetargetVariablesEditor::VerifyVariableName(const FName InVariableName, const FText& InText, FText& OutError) const
{
	const TSharedPtr<FIKRetargetEditorController> Controller = EditorController.Pin();
	if (!Controller.IsValid() || !Controller->AssetController)
	{
		return true;
	}

	const FString NewName = InText.ToString();
	if (NewName.IsEmpty())
	{
		OutError = LOCTEXT("VariableNameEmpty", "Variable name cannot be empty.");
		return false;
	}

	// the variable's own name is never an error, even one longer than NAME_SIZE because of its number suffix (a duplicate of a
	// 1,023-character name); committing it changes nothing. Compared as text, so no FName is made before the length check.
	if (NewName.Equals(InVariableName.ToString(), ESearchCase::CaseSensitive))
	{
		return true;
	}

	// FName asserts on names this long, so check before making one
	if (NewName.Len() >= NAME_SIZE)
	{
		OutError = LOCTEXT("VariableNameTooLong", "Variable name is too long.");
		return false;
	}

	// RenameVariable would replace these with underscores, so refuse them here instead (UI only; Python is unchanged)
	const TArray<TCHAR> InvalidCharacters = IKRetargetVariablesEditorPrivate::FindInvalidNameCharacters(NewName);
	if (!InvalidCharacters.IsEmpty())
	{
		OutError = IKRetargetVariablesEditorPrivate::MakeInvalidNameCharactersError(InvalidCharacters);
		return false;
	}

	FString Reason;
	if (!UE::IKRigEditor::CanRenameVariable(*Controller->AssetController, InVariableName, FName(*NewName), Reason))
	{
		OutError = FText::FromString(Reason);
		return false;
	}
	return true;
}

UIKRetargeter* SIKRetargetVariablesEditor::GetAsset() const
{
	if (EditorController.IsValid())
	{
		return EditorController.Pin()->AssetController->GetAsset();	
	}
	
	return nullptr;
}

void SIKRetargetVariablesEditor::RefreshList()
{
    VariableRows.Empty();
    UIKRetargeter* Asset = GetAsset();
    if (!Asset)
    {
	    return;
    }

    const FRetargetVariableContainer& Container = Asset->GetVariables();
    if (const UPropertyBag* BagStruct = Container.Bag.GetPropertyBagStruct())
    {
        for (const FPropertyBagPropertyDesc& Desc : BagStruct->GetPropertyDescs())
        {
            TSharedPtr<FVariableRow> NewRow = MakeShared<FVariableRow>();
            NewRow->PropertyName = Desc.Name;
            VariableRows.Add(NewRow);
        }
    }

    if (VariablesListView.IsValid())
    {
        VariablesListView->RequestListRefresh();
    }
}

TSharedRef<SWidget> SIKRetargetVariablesEditor::MakeTypeSelectorForVariable(TSharedPtr<FVariableRow> InRow) const
{
	return SNew(SPinTypeSelector, FGetPinTypeTree::CreateStatic([](TArray<TSharedPtr<UEdGraphSchema_K2::FPinTypeTreeInfo>>& TypeTree, ETypeTreeFilter Filter)
		{
			if (const UEdGraphSchema_K2* K2Schema = GetDefault<UEdGraphSchema_K2>())
			{
				// this fills the dropdown with the standard Blueprint types
				K2Schema->GetVariableTypeTree(TypeTree, Filter);
			}
		}))
		.TargetPinType_Lambda([this, InRow]()
		{
			UIKRetargeter* Asset = GetAsset();
			if (!Asset)
			{
				return FEdGraphPinType();
			}
			const FPropertyBagPropertyDesc* Desc = Asset->GetVariables().Bag.FindPropertyDescByName(InRow->PropertyName);
			return Desc ? UE::StructUtils::GetPropertyDescAsPin(*Desc) : FEdGraphPinType();
		})
		.OnPinTypeChanged_Lambda([this, InRow](const FEdGraphPinType& NewPinType)
		{
			if (EditorController.IsValid())
			{
				EditorController.Pin()->AssetController->SetVariableType(InRow->PropertyName, NewPinType);
			}
		})
		.Schema(GetDefault<UEdGraphSchema_K2>())
		.bAllowArrays(false) // for some reason I haven't figured out, this doesn't prevent array types :(
		.SelectorType(SPinTypeSelector::ESelectorType::Partial);
}

TSharedRef<SWidget> SIKRetargetVariablesEditor::MakeValueWidgetForVariable(TSharedPtr<FVariableRow> InRow)
{
	UIKRetargeter* Asset = GetAsset();
	if (!Asset)
	{
		return SNullWidget::NullWidget;
	}

	FRetargetVariableContainer& VarContainer = Asset->GetVariables();
	const UPropertyBag* BagStruct = VarContainer.Bag.GetPropertyBagStruct();
    
	if (!BagStruct)
	{
		return SNullWidget::NullWidget;
	}

	// NOTE: we're using the property editor module to generate a widget for the type stored in the property bag
	// the property bag allows us to store generic variable types, this allows us to edit them

	// the TStructureDataProvider is so the widget knows where to read/write memory
	TSharedPtr<FStructOnScope> StructOnScope = MakeShared<FStructOnScope>(BagStruct,VarContainer.Bag.GetMutableValue().GetMemory());
	TSharedPtr<IStructureDataProvider> StructProvider = MakeShared<FStructOnScopeStructureDataProvider>(StructOnScope);

	// create the widget targeting the variable name directly in that struct
	FSinglePropertyParams Params;
	Params.NotifyHook = this; // routes property edit callbacks to this::NotifyPreChange() / NotifyPostChange()
	Params.NamePlacement = EPropertyNamePlacement::Hidden;
	FPropertyEditorModule& EditModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
	TSharedPtr<ISinglePropertyView> SinglePropView = EditModule.CreateSingleProperty(
		StructProvider, 
		InRow->PropertyName, 
		Params
	);

	return SinglePropView.IsValid() ? SinglePropView.ToSharedRef() : SNullWidget::NullWidget;
}

#undef LOCTEXT_NAMESPACE