// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseDetailsPanel.h"

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Api/VerseCodeModelText.h"
#include "Api/VerseCodeModelValidation.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/StringConv.h"
#include "Containers/VersePath.h"
#include "DetailsPanel/DetailsPanelNode.h"
#include "DetailsPanel/DetailsPanelTreeBuilder.h"
#include "DetailsPanel/SVerseFieldTypePicker.h"
#include "Documents/VerseSourceDocumentSubsystem.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/InputChord.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/SlateDelegates.h"
#include "HAL/PlatformApplicationMisc.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Layout/Geometry.h"
#include "Layout/SlateRect.h"
#include "Misc/Attribute.h"
#include "Misc/CString.h"
#include "Misc/Char.h"
#include "Misc/MessageDialog.h"
#include "Misc/Optional.h"
#include "ISolarisModule.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Rendering/DrawElements.h"
#include "Rendering/RenderingCommon.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelValue.h"
#include "SVerseDefinitionPicker.h"
#include "VerseEditScope.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateColor.h"
#include "Styling/StyleColors.h"
#include "Styling/WidgetStyle.h"
#include "Templates/UnrealTemplate.h"
#include "Textures/SlateIcon.h"
#include "Types/PaintArgs.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/Class.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelQueries.h"
#include "VerseCodeModelResult.h"
#include "VerseCodeModelSourceControl.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseDetailsRowHandle.h"
#include "VerseProjectPaths.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/STextEntryPopup.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/SInlineEditableTextBlock.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/Views/STableViewBase.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace SVerseDetailsPanelPrivate
{
	/** Width the field names, each followed by its type, are aligned to, so the value widgets line up without a table. */
	constexpr float FieldNameColumnWidth = 200.0f;

	/**
	 * The node's value, if it is currently of the given type.
	 *
	 * Re-resolved on every read and write rather than captured when the row is built: a Verse build
	 * replaces the whole value graph, so a captured pointer would edit an object nothing reads.
	 */
	template <typename ValueType>
	TSharedPtr<const ValueType> ResolveValueAs(const TSharedRef<FDetailsPanelFieldNode>& Node)
	{
		return CastNode<ValueType>(Node->ResolveValue());
	}

	template <typename ValueType>
	TSharedPtr<ValueType> ResolveMutableValueAs(const TSharedRef<FDetailsPanelFieldNode>& Node)
	{
		return CastNode<ValueType>(Node->ResolveMutableValue());
	}

	template <typename ValueType>
	TSharedPtr<const ValueType> ResolveLiteralValueAs(const TSharedRef<FDetailsPanelExpressionNode>& Node)
	{
		const FVerseCodeModelLiteralExpr* Literal = CastNode<FVerseCodeModelLiteralExpr>(Node->ResolveExpr());
		return Literal != nullptr ? CastNode<ValueType>(Literal->GetValue().Pin()) : nullptr;
	}

	template <typename ValueType, typename ScalarType>
	bool SetLiteralValue(FVerseCodeModelValue& Value, ScalarType NewValue)
	{
		ValueType* Typed = CastNode<ValueType>(&Value);
		return Typed != nullptr && Typed->SetValue(MoveTemp(NewValue));
	}

	/** The text up to its first line break. */
	FString GetFirstLine(const FString& Text)
	{
		int32 LineEnd = INDEX_NONE;
		return Text.FindChar(TEXT('\n'), LineEnd) ? Text.Left(LineEnd) : Text;
	}

	const TCHAR* GetReferentKindText(EVerseCodeModelReferentKind Kind)
	{
		switch (Kind)
		{
		case EVerseCodeModelReferentKind::Data: return TEXT("data");
		case EVerseCodeModelReferentKind::Function: return TEXT("function");
		case EVerseCodeModelReferentKind::Class: return TEXT("class");
		case EVerseCodeModelReferentKind::Module: return TEXT("module");
		case EVerseCodeModelReferentKind::Enumeration: return TEXT("enumeration");
		case EVerseCodeModelReferentKind::Enumerator: return TEXT("enumerator");
		case EVerseCodeModelReferentKind::Self: return TEXT("Self");
		default: return TEXT("unresolved");
		}
	}

	/** The path, what the node resolved to at the last build, its comment and its whole text. */
	FString MakeExpressionToolTipText(const FDetailsPanelExpressionNode& Node, const FVerseCodeModelExpr* Expr)
	{
		TStringBuilder<512> Text;
		Text << Node.GetPath().ToString();

		if (Expr == nullptr)
		{
			Text << TEXT("\nNo expression is at this path any more.");
			return Text.ToString();
		}

		if (const FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Expr))
		{
			Text << TEXT("\nReferent: ") << (Identifier->GetReferentVersePath().IsValid() ? *Identifier->GetReferentVersePath() : TEXT("none"))
				<< TEXT(" (") << GetReferentKindText(Identifier->GetReferentKind()) << TEXT(")");
		}
		else if (const FVerseCodeModelInvocationExpr* Invocation = CastNode<FVerseCodeModelInvocationExpr>(Expr))
		{
			Text << TEXT("\nCallee: ") << (Invocation->GetCalleeVersePath().IsValid() ? *Invocation->GetCalleeVersePath() : TEXT("unresolved"));
		}
		else if (const FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Expr))
		{
			Text << TEXT("\nType: ") << (Archetype->GetTypeVersePath().IsValid() ? *Archetype->GetTypeVersePath() : TEXT("unresolved"));
		}
		else if (const FVerseCodeModelOpaqueExpr* Opaque = CastNode<FVerseCodeModelOpaqueExpr>(Expr))
		{
			Text << TEXT("\nAST node: ") << Opaque->GetAstNodeName();
		}

		if (!Expr->GetPrefixComment().IsEmpty())
		{
			Text << TEXT("\nComment: ") << Expr->GetPrefixComment();
		}

		Text << TEXT("\n\n") << Expr->ToVerseText();
		return Text.ToString();
	}

	/** The key the text typed for Node in Mode is kept under; one per mode, so switching modes does not mix them. */
	FString MakeExpressionDraftKey(const FDetailsPanelExpressionNode& Node, EVerseDetailsExpressionEditMode Mode)
	{
		switch (Mode)
		{
		case EVerseDetailsExpressionEditMode::InsertBefore: return Node.GetIdentity() + TEXT("+before");
		case EVerseDetailsExpressionEditMode::InsertAfter: return Node.GetIdentity() + TEXT("+after");
		case EVerseDetailsExpressionEditMode::Append: return Node.GetIdentity() + TEXT("+append");
		default: return Node.GetIdentity();
		}
	}

	FString MakeExpressionCommentDraftKey(const FDetailsPanelExpressionNode& Node)
	{
		return Node.GetIdentity() + TEXT("#");
	}

	/** How many children a block or array holds; INDEX_NONE for anything else, null included. */
	int32 GetListChildNum(const FVerseCodeModelExpr* Expr)
	{
		if (const FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(Expr))
		{
			return Block->GetStatements().Num();
		}
		if (const FVerseCodeModelArrayExpr* Array = CastNode<FVerseCodeModelArrayExpr>(Expr))
		{
			return Array->GetElements().Num();
		}
		return INDEX_NONE;
	}

	bool InsertIntoList(FVerseCodeModelExpr* List, int32 Index, TSharedRef<FVerseCodeModelExpr> Child)
	{
		if (FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(List))
		{
			return Block->InsertStatement(Index, MoveTemp(Child));
		}
		if (FVerseCodeModelArrayExpr* Array = CastNode<FVerseCodeModelArrayExpr>(List))
		{
			return Array->InsertElement(Index, MoveTemp(Child));
		}
		return false;
	}

	bool RemoveFromList(FVerseCodeModelExpr* List, int32 Index)
	{
		if (FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(List))
		{
			return Block->RemoveStatement(Index).IsValid();
		}
		if (FVerseCodeModelArrayExpr* Array = CastNode<FVerseCodeModelArrayExpr>(List))
		{
			return Array->RemoveElement(Index).IsValid();
		}
		return false;
	}

	bool MoveInList(FVerseCodeModelExpr* List, int32 FromIndex, int32 ToIndex)
	{
		if (FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(List))
		{
			return Block->MoveStatement(FromIndex, ToIndex);
		}
		if (FVerseCodeModelArrayExpr* Array = CastNode<FVerseCodeModelArrayExpr>(List))
		{
			return Array->MoveElement(FromIndex, ToIndex);
		}
		return false;
	}

	/**
	 * The swatch an access level is shown with: a colour, and a shape carrying the same distinction for
	 * anyone who cannot tell the colours apart.
	 *
	 * Scoped and epic_internal are the two a declaration cannot be given from this panel, and they share
	 * the padlock that says so - the shape is what separates them from the four that can be chosen.
	 */
	const FSlateBrush* GetAccessBrush(EVerseCodeModelAccess Access)
	{
		switch (Access)
		{
		case EVerseCodeModelAccess::Public:
			return FAppStyle::GetBrush("Sequencer.KeyCircle");

		case EVerseCodeModelAccess::Protected:
			return FAppStyle::GetBrush("Sequencer.KeyTriangle");

		case EVerseCodeModelAccess::Private:
			return FAppStyle::GetBrush("Sequencer.KeySquare");

		case EVerseCodeModelAccess::Internal:
			return FAppStyle::GetBrush("Sequencer.KeyDiamond");

		default:
			return FAppStyle::GetBrush("Icons.Lock");
		}
	}

	FSlateColor GetAccessColor(EVerseCodeModelAccess Access)
	{
		switch (Access)
		{
		case EVerseCodeModelAccess::Public:
			return FAppStyle::Get().GetSlateColor("Colors.AccentGreen");

		case EVerseCodeModelAccess::Protected:
			return FAppStyle::Get().GetSlateColor("Colors.AccentYellow");

		case EVerseCodeModelAccess::Private:
			return FAppStyle::Get().GetSlateColor("Colors.AccentOrange");

		case EVerseCodeModelAccess::Internal:
			return FAppStyle::Get().GetSlateColor("Colors.AccentRed");

		case EVerseCodeModelAccess::Scoped:
			return FAppStyle::Get().GetSlateColor("Colors.AccentPurple");

		default:
			return FAppStyle::Get().GetSlateColor("Colors.AccentBlue");
		}
	}

	/**
	 * The levels a declaration in this kind of type can be given.
	 *
	 * A struct's fields have to be public: Verse answers any other level with
	 * ErrSemantic_InvalidAccessLevel, "Access level %s is not allowed in structs". Scoped names the
	 * modules it opens up to and epic_internal is not this panel's to hand out, so neither is offered
	 * anywhere and a field already carrying one stays read-only.
	 */
	TArray<EVerseCodeModelAccess> GetAssignableAccessLevels(const FVerseCodeModelScope& Scope)
	{
		const FVerseCodeModelClass* const Class = CastNode<FVerseCodeModelClass>(&Scope);
		if (Class == nullptr)
		{
			// A module's member: `protected` is for the members of a class.
			return { EVerseCodeModelAccess::Public, EVerseCodeModelAccess::Private, EVerseCodeModelAccess::Internal };
		}

		if (Class->GetClassKind() == EVerseCodeModelClassKind::Struct)
		{
			return { EVerseCodeModelAccess::Public };
		}

		return
		{
			EVerseCodeModelAccess::Public,
			EVerseCodeModelAccess::Protected,
			EVerseCodeModelAccess::Private,
			EVerseCodeModelAccess::Internal
		};
	}

	/** A link that navigates away, which is what every row of these menus is built around. */
	TSharedRef<SWidget> MakeVersePathLink(
		const UE::Core::FVersePath& VersePath,
		SVerseDetailsPanel::FOnNavigateToClass OnNavigate)
	{
		return SNew(SHyperlink)
			.Text(VersePath.AsText())
			.OnNavigate_Lambda([OnNavigate, VersePath]()
			{
				// Dismissed first: a click inside a menu does not close it, and the panel is about to
				// rebuild for another class, leaving this list describing the previous one.
				FSlateApplication::Get().DismissAllMenus();

				OnNavigate.ExecuteIfBound(VersePath);
			});
	}

	/** The chrome both list menus share: a bounded scroll area over the rows, and a pinned footer. */
	TSharedRef<SWidget> MakeMenuFrame(
		const TSharedRef<SWidget>& Rows,
		const TSharedRef<SWidget>& Footer)
	{
		return SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Menu.Background"))
			.Padding(FMargin(12.0f, 8.0f))
			[
				SNew(SVerticalBox)

				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					// Bounded rather than left to grow: an interface in a digest can have more implementors
					// than the screen has room for, and a menu taller than its monitor cannot be scrolled.
					SNew(SBox)
					.MaxDesiredHeight(400.0f)
					[
						SNew(SScrollBox)

						+ SScrollBox::Slot()
						[
							Rows
						]
					]
				]

				// Outside the scroll box on purpose: an add that scrolls away with a long list is one the
				// user has to go looking for.
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 6.0f, 0.0f, 0.0f)
				[
					Footer
				]
			];
	}

	TSharedRef<SWidget> MakeVersePathListDropdown(FText Label, FText ToolTip, FOnGetContent OnGetMenuContent)
	{
		return SNew(SComboButton)
			.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
			.ToolTipText(MoveTemp(ToolTip))
			.OnGetMenuContent(MoveTemp(OnGetMenuContent))
			.ButtonContent()
			[
				SNew(STextBlock)
				.Text(MoveTemp(Label))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
	}

	/** The row's class field as its Verse declaration. Empty for a nested row, or a field that cannot be spelled. */
	FString MakeMemberSourceText(const TSharedRef<FDetailsPanelFieldNode>& Node)
	{
		UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
		const TSharedPtr<const FVerseCodeModelField> Field = Node->IsRootField() ? Node->GetRootField().Pin() : nullptr;
		return CodeModelSubsystem != nullptr && Field.IsValid() ? Field->ExportVerseText().Get(FString()) : FString();
	}

	/** The row's value as a Verse expression. Empty for a value that cannot be spelled. */
	FString MakeValueSourceText(const TSharedRef<FDetailsPanelFieldNode>& Node)
	{
		UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
		const TSharedPtr<const FVerseCodeModelValue> Value = Node->ResolveValue();
		return CodeModelSubsystem != nullptr && Value.IsValid() ? Value->ExportVerseText().Get(FString()) : FString();
	}

	/** The row's function as its whole Verse declaration. Empty once a build has replaced the function. */
	FString MakeFunctionSourceText(const TSharedRef<FDetailsPanelFunctionNode>& Node)
	{
		UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
		const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();
		return CodeModelSubsystem != nullptr && Function.IsValid() ? Function->ExportVerseText().Get(FString()) : FString();
	}

	/** The declaration less its name and body: parameters, call specifiers, and return type, as Verse spells them. */
	FString MakeSignatureText(const FVerseCodeModelFunction& Function)
	{
		FString Signature = Function.GetParametersText();
		for (const FString& Specifier : Function.GetCallSpecifiers())
		{
			Signature += FString::Printf(TEXT("<%s>"), *Specifier);
		}

		Signature += TEXT(":");
		Signature += Function.GetReturnTypeText();
		return Signature;
	}

	/** The name a member or attribute row shows, which the search filters on. NAME_None for a group. */
	FName GetMemberName(const FDetailsPanelNode& Node)
	{
		switch (Node.GetKind())
		{
		case EDetailsPanelNodeKind::Attribute:
			return FName(*static_cast<const FDetailsPanelAttributeNode&>(Node).GetName());

		case EDetailsPanelNodeKind::Field:
			return static_cast<const FDetailsPanelFieldNode&>(Node).GetName();

		case EDetailsPanelNodeKind::Function:
			return static_cast<const FDetailsPanelFunctionNode&>(Node).GetName();

		default:
			return NAME_None;
		}
	}

	/**
	 * The row for the class's member of that kind and name, searched from Node down, with the groups it sits
	 * under. Null when the tree has none.
	 */
	TSharedPtr<FDetailsPanelNode> FindMemberNode(
		const TSharedRef<FDetailsPanelNode>& Node,
		EDetailsPanelNodeKind Kind,
		FName MemberName,
		TArray<TSharedRef<FDetailsPanelNode>>& OutAncestors)
	{
		if (Node->GetKind() == Kind && GetMemberName(*Node) == MemberName
			&& (Kind != EDetailsPanelNodeKind::Field || StaticCastSharedRef<FDetailsPanelFieldNode>(Node)->IsRootField()))
		{
			return Node;
		}

		// Only groups are descended: the rows under a field are the slots of its value, not members of the class.
		if (Node->GetKind() != EDetailsPanelNodeKind::Group)
		{
			return nullptr;
		}

		OutAncestors.Add(Node);
		for (const TSharedRef<FDetailsPanelNode>& Child : Node->GetChildren())
		{
			if (TSharedPtr<FDetailsPanelNode> Found = FindMemberNode(Child, Kind, MemberName, OutAncestors))
			{
				return Found;
			}
		}

		OutAncestors.Pop();
		return nullptr;
	}

	/** One line of the facts shown under a row being edited: a label in the name column, then the value. */
	TSharedRef<SWidget> MakeFactRow(const FText& Label, const FString& Value)
	{
		return SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(FieldNameColumnWidth)
				[
					SNew(STextBlock)
					.Text(Label)
					.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentGray"))
				]
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Value))
				.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentGray"))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			];
	}

	/** Copies Text when the entry runs; greyed out when there is nothing to copy. The text is spelled once, when the menu opens. */
	void AddCopyEntry(FMenuBuilder& MenuBuilder, const FText& Label, const FText& ToolTip, FString Text)
	{
		MenuBuilder.AddMenuEntry(
			Label,
			ToolTip,
			FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "GenericCommands.Copy"),
			FUIAction(
				FExecuteAction::CreateLambda([Text]()
				{
					FPlatformApplicationMisc::ClipboardCopy(*Text);
				}),
				FCanExecuteAction::CreateLambda([bCanCopy = !Text.IsEmpty()]()
				{
					return bCanCopy;
				})));
	}

	/** Borderless, so a row's controls read as part of the row rather than as buttons sitting on it. */
	TSharedRef<SWidget> MakeIconButton(FName IconName, FText ToolTip, FOnClicked OnClicked)
	{
		return SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ContentPadding(FMargin(2.0f, 0.0f))
			.ToolTipText(MoveTemp(ToolTip))
			.OnClicked(MoveTemp(OnClicked))
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush(IconName))
				.ColorAndOpacity(FSlateColor::UseForeground())
			];
	}

	/** The one code point Text holds, a surrogate pair counted as one; unset for empty text and for more than one. */
	TOptional<uint32> GetSingleCodePoint(const FString& Text)
	{
		if (Text.Len() == 1)
		{
			return static_cast<uint32>(Text[0]);
		}

		if (Text.Len() == 2 && StringConv::IsHighSurrogate(static_cast<uint32>(Text[0])) && StringConv::IsLowSurrogate(static_cast<uint32>(Text[1])))
		{
			return StringConv::EncodeSurrogate(static_cast<uint16>(Text[0]), static_cast<uint16>(Text[1]));
		}

		return TOptional<uint32>();
	}

	/**
	 * Sets a char or a char32 from what was typed. One character is the value itself, so `'` and `0` are typed as they
	 * are; anything longer is Verse source, read by the model: `'\n'`, `0o0A`, `0u1F600`, the spellings that reach what
	 * cannot be typed.
	 */
	FVerseCodeModelResult SetCharFromText(const FVerseCodeModel& CodeModel, FVerseCodeModelValue& Value, const FString& Text)
	{
		if (const TOptional<uint32> CodePoint = GetSingleCodePoint(Text))
		{
			if (FVerseCodeModelChar8Value* Char8 = CastNode<FVerseCodeModelChar8Value>(&Value))
			{
				return *CodePoint < 0x80
					? Char8->SetValue(static_cast<uint8>(*CodePoint))
					: FVerseCodeModelResult::Refused(LOCTEXT("CharBeyondAscii", "A char holds one UTF-8 code unit, and this character takes several. Type a code unit as 0oXX, or declare the member as char32."));
			}

			if (FVerseCodeModelChar32Value* Char32 = CastNode<FVerseCodeModelChar32Value>(&Value))
			{
				return Char32->SetValue(*CodePoint);
			}
		}

		return Value.ImportVerseText(Text);
	}

	/** A whole number as text, with an optional minus sign; unset for anything else. */
	TOptional<int64> ParseIntegerText(const FString& Text)
	{
		const FString Trimmed = Text.TrimStartAndEnd();
		const int32 FirstDigit = Trimmed.StartsWith(TEXT("-")) ? 1 : 0;
		if (Trimmed.Len() == FirstDigit)
		{
			return TOptional<int64>();
		}

		for (int32 Index = FirstDigit; Index < Trimmed.Len(); ++Index)
		{
			if (!FChar::IsDigit(Trimmed[Index]))
			{
				return TOptional<int64>();
			}
		}

		return FCString::Atoi64(*Trimmed);
	}

	/** A rational as it is shown and typed: `N`, or `N/D`. Unset for anything else. Not normalized: the value does that. */
	TOptional<FVerseCodeModelRational> ParseRationalText(const FString& Text)
	{
		FString NumeratorText = Text;
		FString DenominatorText = TEXT("1");
		Text.Split(TEXT("/"), &NumeratorText, &DenominatorText);

		const TOptional<int64> Numerator = ParseIntegerText(NumeratorText);
		const TOptional<int64> Denominator = ParseIntegerText(DenominatorText);
		if (!Numerator.IsSet() || !Denominator.IsSet())
		{
			return TOptional<FVerseCodeModelRational>();
		}

		return FVerseCodeModelRational{ *Numerator, *Denominator };
	}

	/**
	 * What the row is labelled with: its name, but for the two rows of a map's entry, which the model holds as a tuple and
	 * so names 0 and 1. Those read key and value. The row is still addressed by its name.
	 */
	FText GetRowLabel(const TSharedRef<FDetailsPanelFieldNode>& Node)
	{
		const TSharedPtr<const FVerseCodeModelCompositeValue> Enclosing = Node->ResolveEnclosingValue();
		const FVerseCodeModelTupleValue* Entry = CastNode<FVerseCodeModelTupleValue>(Enclosing.Get());
		if (Entry != nullptr && CastNode<FVerseCodeModelMapValue>(Entry->GetParentNode()) != nullptr)
		{
			const int32 ElementIndex = Entry->GetElementIndex(Node->GetElementName());
			if (ElementIndex == 0)
			{
				return LOCTEXT("MapEntryKeyLabel", "key");
			}

			if (ElementIndex == 1)
			{
				return LOCTEXT("MapEntryValueLabel", "value");
			}
		}

		return FText::FromName(Node->GetName());
	}
	/**
	 * A row that draws an outline over its whole width while it is the marked one.
	 *
	 * Choice: painted by the row rather than by a border in its content, because the content starts after the
	 * indent and the expander arrow, and an outline there covers only part of the row.
	 */
	class SDetailsPanelRow : public STableRow<TSharedRef<FDetailsPanelNode>>
	{
	public:
		void Construct(
			const FArguments& InArgs,
			const TSharedRef<STableViewBase>& OwnerTable,
			TAttribute<const FSlateBrush*> InOutlineBrush)
		{
			OutlineBrush = MoveTemp(InOutlineBrush);
			STableRow<TSharedRef<FDetailsPanelNode>>::Construct(InArgs, OwnerTable);
		}

		virtual int32 OnPaint(
			const FPaintArgs& Args,
			const FGeometry& AllottedGeometry,
			const FSlateRect& MyCullingRect,
			FSlateWindowElementList& OutDrawElements,
			int32 LayerId,
			const FWidgetStyle& InWidgetStyle,
			bool bParentEnabled) const override
		{
			int32 MaxLayerId = STableRow<TSharedRef<FDetailsPanelNode>>::OnPaint(
				Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);

			if (const FSlateBrush* Brush = OutlineBrush.Get(nullptr))
			{
				++MaxLayerId;
				FSlateDrawElement::MakeBox(
					OutDrawElements,
					MaxLayerId,
					AllottedGeometry.ToPaintGeometry(),
					Brush,
					ESlateDrawEffect::None,
					Brush->GetTint(InWidgetStyle) * InWidgetStyle.GetColorAndOpacityTint());
			}

			return MaxLayerId;
		}

	private:
		/** Null while the row is not marked. */
		TAttribute<const FSlateBrush*> OutlineBrush;
	};
} // namespace SVerseDetailsPanelPrivate

void SVerseDetailsPanel::Construct(const FArguments& InArgs)
{
	Message = LOCTEXT("NoSelection", "Select a Verse path to see its fields.");

	FieldTypeListing = MakeShared<FVerseTypePickerListing>();
	SupertypeListing = MakeShared<FVerseTypePickerListing>();

	CommandList = MakeShared<FUICommandList>();
	CommandList->MapAction(
		FGenericCommands::Get().Paste,
		FExecuteAction::CreateSP(this, &SVerseDetailsPanel::PasteMember),
		FCanExecuteAction::CreateSP(this, &SVerseDetailsPanel::CanPasteMember));

	// One colour for every row of a kind, with the separation coming from a hairline edge on the brush: the
	// band spans the whole row, so there is no gap left between one row and the next to tell them apart.
	// Square, because the rounded corners of a radius read as decoration next to the value widgets.
	const FSlateRoundedBoxBrush RowBrush(FStyleColors::Panel, 0.0f, FStyleColors::Background, 1.0f);
	const FSlateRoundedBoxBrush HeadingBrush(FStyleColors::Header, 0.0f, FStyleColors::Background, 1.0f);

	RowStyle = FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
	RowStyle
		.SetEvenRowBackgroundBrush(RowBrush)
		.SetEvenRowBackgroundHoveredBrush(RowBrush)
		.SetOddRowBackgroundBrush(RowBrush)
		.SetOddRowBackgroundHoveredBrush(RowBrush)
		// Otherwise a top-level row with children takes the parent-row brush instead of ours.
		.SetUseParentRowBrush(false);

	// Radius is half the size, which is what makes it a circle rather than a rounded square. Drawn
	// white so the image's tint is the whole of its colour.
	OverrideDotBrush = MakeShared<FSlateRoundedBoxBrush>(FStyleColors::White, 4.0f, FVector2f(8.0f, 8.0f));
	RevealedRowBrush = MakeShared<FSlateRoundedBoxBrush>(FStyleColors::Transparent, 2.0f, FStyleColors::Select, 1.0f);

	HeadingRowStyle = RowStyle;
	HeadingRowStyle
		.SetEvenRowBackgroundBrush(HeadingBrush)
		.SetEvenRowBackgroundHoveredBrush(HeadingBrush)
		.SetOddRowBackgroundBrush(HeadingBrush)
		.SetOddRowBackgroundHoveredBrush(HeadingBrush);

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 6.0f)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.TextStyle(FAppStyle::Get(), "LargeText")
				.Text(this, &SVerseDetailsPanel::GetTitleText)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SButton)
				.Text(LOCTEXT("Save", "Save"))
				.ToolTipText(LOCTEXT("SaveToolTip", "Rewrite the class's source file with the edited values and request a Verse build. The whole file is regenerated, so its formatting may change."))
				.Visibility(this, &SVerseDetailsPanel::GetEditingVisibility)
				.IsEnabled(this, &SVerseDetailsPanel::IsSaveEnabled)
				.OnClicked(this, &SVerseDetailsPanel::OnSaveClicked)
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("DiscardEdits", "Discard"))
				.ToolTipText(LOCTEXT("DiscardEditsToolTip", "Drop every unsaved edit the code model holds, in every class, and show the classes as the last Verse build compiled them. Saved files stay as they are, and the editor's undo history is cleared. For when the model got into a state you cannot undo out of."))
				.Visibility(this, &SVerseDetailsPanel::GetEditingVisibility)
				.OnClicked(this, &SVerseDetailsPanel::OnDiscardEditsClicked)
			]
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 4.0f)
		[
			SNew(SHorizontalBox)
			.Visibility(this, &SVerseDetailsPanel::GetEditingVisibility)

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SSearchBox)
				.HintText(LOCTEXT("FilterFieldsHint", "Search"))
				.ToolTipText(LOCTEXT("FilterFieldsToolTip", "Show only the class's members whose name contains this text."))
				.OnTextChanged(this, &SVerseDetailsPanel::OnFilterTextChanged)
			]
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(STextBlock)
			.Text(this, &SVerseDetailsPanel::GetMessageText)
			.Visibility(this, &SVerseDetailsPanel::GetMessageVisibility)
			.AutoWrapText(true)
		]

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SAssignNew(RowsTree, STreeView<TSharedRef<FDetailsPanelNode>>)
			.Visibility(this, &SVerseDetailsPanel::GetRowsVisibility)
			.TreeItemsSource(&RowsSource)
			.OnGenerateRow(this, &SVerseDetailsPanel::OnGenerateRow)
			.OnContextMenuOpening(this, &SVerseDetailsPanel::OnContextMenuOpening)
			.OnGetChildren(this, &SVerseDetailsPanel::OnGetChildren)
			.OnExpansionChanged(this, &SVerseDetailsPanel::OnExpansionChanged)
			.SelectionMode(ESelectionMode::None)
		]
	];
}

void SVerseDetailsPanel::SetVersePath(const UE::Core::FVersePath& InVersePath)
{
	if (VersePath != InVersePath)
	{
		RevealedRow.Reset();
	}

	VersePath = InVersePath;
	Refresh();
}

void SVerseDetailsPanel::SetStructuralLock(bool bInLocked, const FText& InReason)
{
	if (bIsStructurallyLocked == bInLocked && StructuralLockReason.EqualTo(InReason))
	{
		return;
	}

	bIsStructurallyLocked = bInLocked;
	StructuralLockReason = InReason;
	RequestRefresh();
}

void SVerseDetailsPanel::RequestRefresh()
{
	if (PendingRefreshHandle.IsValid())
	{
		return;
	}

	// The core ticker rather than an active timer: a panel no window shows, as in a test, is refreshed all the same.
	PendingRefreshHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(this,
		[this](float DeltaSeconds)
		{
			Refresh();
			return false;
		}));
}

void SVerseDetailsPanel::Refresh()
{
	if (PendingRefreshHandle.IsValid())
	{
		FTSTicker::RemoveTicker(PendingRefreshHandle);
		PendingRefreshHandle.Reset();
	}

	RootNode.Reset();
	SupertypeRows.Reset();
	Implementors.Reset();
	bIsEditable = false;

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();

	if (!VersePath.IsValid())
	{
		Message = LOCTEXT("NoSelection", "Select a Verse path to see its fields.");
	}
	else if (CodeModelSubsystem == nullptr)
	{
		Message = LOCTEXT("NoCodeModel", "The Verse code model is not available.");
	}
	else
	{
		const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

		// Trap: HasVersePath answers for classes only, so a module is asked for by its kind.
		if (!CodeModel.Query().HasVersePath(VersePath) && CodeModel.Query().GetVersePathKind(VersePath) != EVersePathKind::Module)
		{
			// A view the navigation keeps of a class that was removed: asking the model for it would only log.
			Message = LOCTEXT("NoClassAtPath", "Nothing is at this Verse path any more: the class was removed, or the last build no longer declares it.");
		}
		else if (const TSharedPtr<FDetailsPanelGroupNode> Tree =
			UE::VerseCodeModelDebugger::FDetailsPanelTreeBuilder::BuildScopeTree(CodeModel, VersePath))
		{
			RootNode = Tree;

			// The model's state is not folded into IsSourceTextEditable, which the code panel also asks: editing the text
			// is how the user fixes a failed build.
			const EVerseCodeModelState ModelState = CodeModel.GetState();
			bIsEditable = ModelState == EVerseCodeModelState::Available && UE::VerseCodeModelDebugger::IsScopeEditable(CodeModel, VersePath) && !bIsStructurallyLocked;
			if (CodeModel.Query().GetVersePathKind(VersePath) == EVersePathKind::Module)
			{
				UE_LOGF(LogVerseCodeModelDebugger, Log, "Details of the module '%ls': editable %d (model state %d, source text editable %d, locked %d).",
					*VersePath, bIsEditable, static_cast<int32>(ModelState), CodeModel.Source().IsSourceTextEditable(VersePath), bIsStructurallyLocked);
			}

			// What the declaration names comes first, in the order it names them, and carries what a save owes
			// each one. What is only reached through those follows, and cannot be changed from this class.
			if (const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(VersePath).Pin())
			{
				for (const FVerseCodeModelSupertype& Supertype : Class->GetSupertypes())
				{
					SupertypeRows.Add(FSupertypeRow{ Supertype.GetVersePath(), Supertype.WriteIntent, Supertype.Type.ToDisplayText().RightChop(GetVersePathLeaf(Supertype.GetVersePath()).Len()) });
				}
			}

			// Gathered from each supertype this class will still have, rather than from this class: asking about
			// this class answers from the last build, which has not seen a supertype added or taken out here. A
			// supertype on its way out therefore takes what it brought with it out of the list at once, and one
			// just added brings its own in. The classes being asked about are unchanged, so the last build is
			// still the right answer for them.
			TArray<UE::Core::FVersePath> Indirect;
			for (const FSupertypeRow& Row : SupertypeRows)
			{
				if (!Row.IsRemoved())
				{
					CodeModel.Query().GatherSupertypes(Row.VersePath, Indirect);
				}
			}

			Indirect.Sort(FVersePathLess());

			for (const UE::Core::FVersePath& IndirectVersePath : Indirect)
			{
				const bool bIsAlreadyListed = SupertypeRows.ContainsByPredicate(
					[&IndirectVersePath](const FSupertypeRow& Row)
					{
						return Row.VersePath == IndirectVersePath;
					});

				// Two supertypes sharing an ancestor reach it twice, and a cycle would reach this class itself.
				if (!bIsAlreadyListed && IndirectVersePath != VersePath)
				{
					SupertypeRows.Add(FSupertypeRow{ IndirectVersePath, {} });
				}
			}

			CodeModel.Query().GatherImplementors(VersePath, Implementors);
			Implementors.Sort(FVersePathLess());

			if (ModelState == EVerseCodeModelState::LastBuildFailed)
			{
				Message = LOCTEXT("LastBuildFailedReadOnly", "The last Verse build that compiled failed, so this class is read-only until a build compiles successfully. If the code is already fixed, change it so that the next build compiles it again.");
			}
			else if (ModelState == EVerseCodeModelState::Building)
			{
				Message = LOCTEXT("BuildingReadOnly", "A Verse build is running, so this class is read-only until it completes.");
			}
			else if (bIsStructurallyLocked)
			{
				Message = StructuralLockReason;
			}
			else
			{
				Message = RootNode->GetChildren().IsEmpty()
					? LOCTEXT("NoFields", "This class has no members.")
					: FText::GetEmpty();
			}
		}
		else if (CodeModel.GetState() == EVerseCodeModelState::LastBuildFailed)
		{
			// A class that was not open before the build failed is not extracted from what the failure left behind.
			Message = LOCTEXT("LastBuildFailedNoClass", "The last Verse build that compiled failed. Fix it and build to see this class's members; if the code is already fixed, change it so that the next build compiles it again.");
		}
		else if (CodeModel.GetState() == EVerseCodeModelState::Building)
		{
			Message = LOCTEXT("BuildingNoClass", "A Verse build is running. This class's members show once it completes.");
		}
		else
		{
			// The builder resolves the class itself, so a null tree already means "not a class". The path kind
			// is only consulted to say what was selected instead.
			const EVersePathKind Kind = CodeModel.Query().GetVersePathKind(VersePath);
			Message = Kind == EVersePathKind::Unknown
				? LOCTEXT("NotAClass", "This Verse path is not a class, so it has no fields to show.")
				: FText::Format(
					LOCTEXT("NotAClassButKind", "This Verse path is a {0}, not a class, so it has no fields to show."),
					FText::FromString(UEnum::GetValueAsString(Kind)));
		}
	}

	RebuildRows();
}

void SVerseDetailsPanel::RebuildRows()
{
	RowsSource.Reset();

	// The nodes these address are about to be replaced, and a customization that outlived its row would
	// hand out widgets reading a node nothing else refers to.
	RowCustomizations.Reset();

	if (RootNode.IsValid())
	{
		// The class itself is a row, so it gets an expander and everything it declares sits under it. That
		// is also where inherited members will hang once they are folded in.
		RowsSource.Add(RootNode.ToSharedRef());
	}

	// Before the refresh, not after: the refresh asks nodes for their children, and a customization decides
	// whether a node has any to give.
	for (const TSharedRef<FDetailsPanelNode>& Node : RowsSource)
	{
		ResolveCustomizations(Node);
	}

	RowsTree->RequestTreeRefresh();

	// After the refresh, not before: expansion can only be set on items the view knows about.
	for (const TSharedRef<FDetailsPanelNode>& Node : RowsSource)
	{
		RestoreExpansion(Node, true);
	}
}

void SVerseDetailsPanel::ResolveCustomizations(const TSharedRef<FDetailsPanelNode>& Node)
{
	if (Node->GetKind() == EDetailsPanelNodeKind::Field)
	{
		// Matched on the type the value instantiates, so only an archetype's row is customized. A value of any other
		// kind would be matched on its declared type (FVerseCodeModelValue::GetDeclaredType), which is not done.
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype =
			SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelArchetypeValue>(
				StaticCastSharedRef<FDetailsPanelFieldNode>(Node));

		const UE::Core::FVersePath TypeVersePath =
			Archetype.IsValid() ? Archetype->GetTypeVersePath() : UE::Core::FVersePath();
		if (TypeVersePath.IsValid())
		{
			const FName TypeName(*TypeVersePath);
			IVerseCodeModelDebuggerModule& ClassEditor = IVerseCodeModelDebuggerModule::Get();

			const TSharedPtr<IVerseDetailsCustomization> Customization =
				ClassEditor.MakeDetailsPanelCustomization(TypeName);

			if (Customization.IsValid())
			{
				// Set by construction: the registry holds the options and the factory as one entry, so a
				// customization existing means its options do.
				const FVerseDetailsPanelCustomizationOptions Options =
					ClassEditor.FindDetailsPanelCustomizationOptions(TypeName).GetValue();

				RowCustomizations.Add(Node->GetIdentity(), FRowCustomization{ Customization.ToSharedRef(), Options });

				if (Options.bHideChildren)
				{
					return;
				}
			}
		}
	}

	for (const TSharedRef<FDetailsPanelNode>& Child : Node->GetChildren())
	{
		ResolveCustomizations(Child);
	}
}

bool SVerseDetailsPanel::AreChildrenHidden(const TSharedRef<FDetailsPanelNode>& Node) const
{
	const FRowCustomization* Customization = RowCustomizations.Find(Node->GetIdentity());
	return Customization != nullptr && Customization->Options.bHideChildren;
}

void SVerseDetailsPanel::RestoreExpansion(const TSharedRef<FDetailsPanelNode>& Node, bool bDefaultExpanded)
{
	if (Node->GetChildren().IsEmpty() || AreChildrenHidden(Node))
	{
		return;
	}

	const bool* RememberedExpansion = RowExpansion.Find(Node->GetIdentity());
	RowsTree->SetItemExpansion(Node, RememberedExpansion != nullptr ? *RememberedExpansion : bDefaultExpanded);

	for (const TSharedRef<FDetailsPanelNode>& Child : Node->GetChildren())
	{
		// Every group opens by default - the headings and each declaring type - so each member has a row on
		// screen; only a field's own children, an archetype's members or an array's elements, start closed.
		RestoreExpansion(Child, Child->GetKind() == EDetailsPanelNodeKind::Group);
	}
}

void SVerseDetailsPanel::OnGetChildren(
	TSharedRef<FDetailsPanelNode> Node,
	TArray<TSharedRef<FDetailsPanelNode>>& OutChildren)
{
	if (AreChildrenHidden(Node))
	{
		return;
	}

	// Only the class's members are filtered, whichever group they sit in: a field that matches keeps everything
	// inside its value, so the filter reads as "which members am I looking at" rather than hiding parts of one.
	// A call argument's group is inside a field's value too.
	const bool bHoldsMembers = Node->GetKind() == EDetailsPanelNodeKind::Group
		&& static_cast<const FDetailsPanelGroupNode&>(*Node).GetContent() != EDetailsPanelGroupContent::CallArgument;
	if (FieldFilter.IsEmpty() || !bHoldsMembers)
	{
		// A field's attributes are part of its declaration, so they show with the rest of it: while the row is edited.
		const bool bHidesAttributes = Node->GetKind() == EDetailsPanelNodeKind::Field && !IsRowEditing(Node);
		for (const TSharedRef<FDetailsPanelNode>& Child : Node->GetChildren())
		{
			if (!bHidesAttributes || Child->GetKind() != EDetailsPanelNodeKind::Attribute)
			{
				OutChildren.Add(Child);
			}
		}
		return;
	}

	for (const TSharedRef<FDetailsPanelNode>& Child : Node->GetChildren())
	{
		if (Child->GetKind() == EDetailsPanelNodeKind::Group)
		{
			TArray<TSharedRef<FDetailsPanelNode>> MatchingChildren;
			OnGetChildren(Child, MatchingChildren);
			if (!MatchingChildren.IsEmpty())
			{
				OutChildren.Add(Child);
			}
			continue;
		}

		if (SVerseDetailsPanelPrivate::GetMemberName(*Child).ToString().Contains(FieldFilter, ESearchCase::IgnoreCase))
		{
			OutChildren.Add(Child);
		}
	}
}

void SVerseDetailsPanel::OnFilterTextChanged(const FText& NewText)
{
	FieldFilter = NewText.ToString();

	// The nodes are untouched, so identities and remembered expansion survive: only which children the view
	// is offered changes.
	RowsTree->RequestTreeRefresh();
}

TSharedPtr<FVerseCodeModelScope> SVerseDetailsPanel::ResolveScope() const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr ? UE::VerseCodeModelDebugger::FindScope(CodeModelSubsystem->GetCodeModel(), VersePath) : nullptr;
}

void SVerseDetailsPanel::RevealMember(const UE::Core::FVersePath& MemberVersePath)
{
	RevealedRow.Reset();
	if (!MemberVersePath.IsValid())
	{
		return;
	}

	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	if (!Scope.IsValid() || !RootNode.IsValid())
	{
		return;
	}

	const FName MemberName(*GetVersePathLeaf(MemberVersePath));
	const EDetailsPanelNodeKind Kind = Scope->GetField(MemberName).IsValid() ? EDetailsPanelNodeKind::Field : EDetailsPanelNodeKind::Function;

	TArray<TSharedRef<FDetailsPanelNode>> Ancestors;
	const TSharedPtr<FDetailsPanelNode> Node =
		SVerseDetailsPanelPrivate::FindMemberNode(RootNode.ToSharedRef(), Kind, MemberName, Ancestors);
	if (!Node.IsValid())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "No row for '%ls' in the details of '%ls' (looked for a %ls).",
			*MemberVersePath, *VersePath, Kind == EDetailsPanelNodeKind::Field ? TEXT("field") : TEXT("function"));
		return;
	}

	for (const TSharedRef<FDetailsPanelNode>& Ancestor : Ancestors)
	{
		RowsTree->SetItemExpansion(Ancestor, true);
	}

	// Choice: the rows have no selection, so the row is marked by an outline. Not by opening it: an open row edits
	// the member's declaration, which hides the value.
	RevealedRow = Node->GetIdentity();
	RowsTree->RequestScrollIntoView(Node.ToSharedRef());
}

TSharedPtr<FVerseCodeModelClass> SVerseDetailsPanel::ResolveClass() const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().FindClass(VersePath).Pin() : nullptr;
}

void SVerseDetailsPanel::OnExpansionChanged(TSharedRef<FDetailsPanelNode> Node, bool bExpanded)
{
	RowExpansion.Add(Node->GetIdentity(), bExpanded);
}

TSharedRef<ITableRow> SVerseDetailsPanel::OnGenerateRow(
	TSharedRef<FDetailsPanelNode> Node,
	const TSharedRef<STableViewBase>& OwnerTable)
{
	TSharedPtr<SWidget> Content;
	bool bIsHeading = false;

	switch (Node->GetKind())
	{
	case EDetailsPanelNodeKind::Group:
	{
		const FDetailsPanelGroupNode& Group = static_cast<const FDetailsPanelGroupNode&>(*Node);
		Content = MakeGroupRow(Group.GetLabel(), Node);
		bIsHeading = true;
		break;
	}

	case EDetailsPanelNodeKind::Field:
	{
		const TSharedRef<FDetailsPanelFieldNode> FieldNode = StaticCastSharedRef<FDetailsPanelFieldNode>(Node);

		const FRowCustomization* Customization = RowCustomizations.Find(Node->GetIdentity());

		// A customized row keeps its value widget even though it expands: that is the point of customizing
		// a composite - a swatch beside an expander that still opens onto the members underneath.
		// So does a call: its row spells the call, callee and arguments that are not literals included, and the rows
		// under it only edit its literal arguments.
		// So does a field whose only rows underneath are its attributes: they say nothing of its value, which no row
		// under it would show.
		const bool bIsCall = SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelExpressionValue>(FieldNode).IsValid();
		const bool bHasValueRows = Node->GetChildren().ContainsByPredicate(
			[](const TSharedRef<FDetailsPanelNode>& Child)
			{
				return Child->GetKind() != EDetailsPanelNodeKind::Attribute;
			});
		if (Customization != nullptr || bIsCall || !bHasValueRows)
		{
			Content = MakeFieldRow(FieldNode, Customization);
		}
		else
		{
			Content = MakeGroupRow(SVerseDetailsPanelPrivate::GetRowLabel(FieldNode).ToString(), FieldNode);
			bIsHeading = true;
		}
		break;
	}

	case EDetailsPanelNodeKind::Attribute:
		Content = MakeAttributeRow(StaticCastSharedRef<FDetailsPanelAttributeNode>(Node));
		break;

	case EDetailsPanelNodeKind::Function:
		Content = MakeFunctionRow(StaticCastSharedRef<FDetailsPanelFunctionNode>(Node));
		break;

	case EDetailsPanelNodeKind::Expression:
		Content = MakeExpressionRow(StaticCastSharedRef<FDetailsPanelExpressionNode>(Node));
		break;
	}

	// No expander here: STableRow builds its own for a tree view, and ShowWires defaults off. Adding one
	// gives two arrows and a set of connector lines.
	//
	// The padding is inside the row's own background, which is where the style puts it, so this is the
	// breathing room around the content rather than a gap between rows.
	TSharedRef<SWidget> RowContent = Content.IsValid() ? Content.ToSharedRef() : SNullWidget::NullWidget;
	// Not on an attribute row, where none of the menu's copies and pastes applies, nor on a row of its arguments:
	// the menu spells a value through the class that owns it, and an attribute's arguments have no owning class.
	const bool bIsAttributeArgument = Node->GetKind() == EDetailsPanelNodeKind::Field
		&& StaticCastSharedRef<FDetailsPanelFieldNode>(Node)->IsAttributeArgument();
	const bool bHasContextMenu = Node->GetKind() == EDetailsPanelNodeKind::Group
		? RootNode.IsValid() && &Node.Get() == RootNode.Get()
		: Node->GetKind() != EDetailsPanelNodeKind::Attribute && !bIsAttributeArgument;
	if (bHasContextMenu)
	{
		RowContent = MakeContextMenuHost(Node, RowContent);
	}

	TAttribute<const FSlateBrush*> OutlineBrush = TAttribute<const FSlateBrush*>::CreateSPLambda(this, [this, Node]() -> const FSlateBrush*
	{
		return !RevealedRow.IsEmpty() && Node->GetIdentity() == RevealedRow ? RevealedRowBrush.Get() : nullptr;
	});

	return SNew(SVerseDetailsPanelPrivate::SDetailsPanelRow, OwnerTable, MoveTemp(OutlineBrush))
		.Style(bIsHeading ? &HeadingRowStyle : &RowStyle)
		.ShowSelection(false)
		.Padding(FMargin(4.0f, 3.0f))
		[
			RowContent
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeContextMenuHost(TSharedRef<FDetailsPanelNode> Node, TSharedRef<SWidget> Content)
{
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("NoBorder"))
		.Padding(0.0f)
		.OnMouseButtonDown_Lambda([](const FGeometry&, const FPointerEvent& MouseEvent)
		{
			// Claimed on press so the tree does not take the right button for scrolling and keep the release.
			return MouseEvent.GetEffectingButton() == EKeys::RightMouseButton ? FReply::Handled() : FReply::Unhandled();
		})
		.OnMouseButtonUp_Lambda([this, Node](const FGeometry&, const FPointerEvent& MouseEvent)
		{
			if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton)
			{
				return FReply::Unhandled();
			}

			FSlateApplication::Get().PushMenu(
				SharedThis(this),
				FWidgetPath(),
				MakeRowContextMenu(Node),
				MouseEvent.GetScreenSpacePosition(),
				FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
			return FReply::Handled();
		})
		[
			Content
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeRowContextMenu(const TSharedRef<FDetailsPanelNode>& Node)
{
	const TSharedPtr<FDetailsPanelFieldNode> FieldNode = Node->GetKind() == EDetailsPanelNodeKind::Field
		? TSharedPtr<FDetailsPanelFieldNode>(StaticCastSharedRef<FDetailsPanelFieldNode>(Node))
		: nullptr;
	const bool bIsClassField = FieldNode.IsValid() && FieldNode->IsRootField();
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();

	// Read and checked once, when the menu opens: whether a paste would take is a dry run of the paste,
	// and CanExecute is polled every frame the menu is up.
	FString ClipboardText;
	FPlatformApplicationMisc::ClipboardPaste(ClipboardText);

	FMenuBuilder MenuBuilder(true, CommandList);
	MenuBuilder.BeginSection("Edit", LOCTEXT("RowMenuEditSection", "Edit"));

	if (bIsClassField)
	{
		SVerseDetailsPanelPrivate::AddCopyEntry(
			MenuBuilder,
			LOCTEXT("CopyMember", "Copy"),
			LOCTEXT("CopyMemberToolTip", "Copy this member's declaration as Verse source."),
			SVerseDetailsPanelPrivate::MakeMemberSourceText(FieldNode.ToSharedRef()));
	}

	if (Node->GetKind() == EDetailsPanelNodeKind::Function)
	{
		SVerseDetailsPanelPrivate::AddCopyEntry(
			MenuBuilder,
			LOCTEXT("CopyMember", "Copy"),
			LOCTEXT("CopyMemberToolTip", "Copy this member's declaration as Verse source."),
			SVerseDetailsPanelPrivate::MakeFunctionSourceText(StaticCastSharedRef<FDetailsPanelFunctionNode>(Node)));
	}

	if (Node->GetKind() == EDetailsPanelNodeKind::Expression)
	{
		AddExpressionMenuEntries(MenuBuilder, StaticCastSharedRef<FDetailsPanelExpressionNode>(Node));
	}

	// Only the class row declares members here; on a field row, Paste means its value, so the two cannot be confused.
	if (Node->GetKind() == EDetailsPanelNodeKind::Group)
	{
		SVerseDetailsPanelPrivate::AddCopyEntry(
			MenuBuilder,
			LOCTEXT("CopyClass", "Copy"),
			LOCTEXT("CopyClassToolTip", "Copy the class's declaration as a save would write it, edits included, with the file's using lines."),
			CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().Text().ExportClassText(VersePath) : FString());

		AddPasteMemberEntry(MenuBuilder, CanPasteMember() && CanImportMemberText(ClipboardText));

		MenuBuilder.AddMenuEntry(
			LOCTEXT("PasteAsNewClass", "Paste as New Class..."),
			LOCTEXT("PasteAsNewClassToolTip", "Create a class in this class's module from the Verse class on the clipboard: its members and supertypes, declared as a plain public class."),
			FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "GenericCommands.Paste"),
			FUIAction(
				FExecuteAction::CreateSP(this, &SVerseDetailsPanel::PasteAsNewClass),
				FCanExecuteAction::CreateLambda([bCanPaste = CanPasteMember() && CodeModelSubsystem != nullptr && !CodeModelSubsystem->GetCodeModel().Text().GetClassNameFromText(ClipboardText).IsEmpty()]()
				{
					return bCanPaste;
				})));
	}

	if (FieldNode.IsValid())
	{
		SVerseDetailsPanelPrivate::AddCopyEntry(
			MenuBuilder,
			bIsClassField ? LOCTEXT("CopyFieldValue", "Copy Value") : LOCTEXT("CopyNestedValue", "Copy"),
			LOCTEXT("CopyValueToolTip", "Copy this value as Verse source."),
			SVerseDetailsPanelPrivate::MakeValueSourceText(FieldNode.ToSharedRef()));

		const TSharedPtr<const FVerseCodeModelValue> Value = FieldNode->ResolveValue();
		const bool bCanPasteValue = IsRowEditable(FieldNode.ToSharedRef())
			&& CodeModelSubsystem != nullptr
			&& Value.IsValid()
			&& Value->CanImportVerseText(ClipboardText);

		MenuBuilder.AddMenuEntry(
			bIsClassField ? LOCTEXT("PasteFieldValue", "Paste Value") : LOCTEXT("PasteNestedValue", "Paste"),
			LOCTEXT("PasteValueToolTip", "Replace this value with the Verse source on the clipboard: a value, or a declaration's initializer."),
			FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "GenericCommands.Paste"),
			FUIAction(
				FExecuteAction::CreateLambda([this, FieldNode]()
				{
					PasteOntoRow(FieldNode.ToSharedRef());
				}),
				FCanExecuteAction::CreateLambda([bCanPasteValue]()
				{
					return bCanPasteValue;
				})));
	}

	MenuBuilder.EndSection();
	return MenuBuilder.MakeWidget();
}

void SVerseDetailsPanel::AddPasteMemberEntry(FMenuBuilder& MenuBuilder, bool bCanPaste)
{
	// A plain action rather than the Paste command, whose CanExecute would run the dry run every frame;
	// the chord is shown by hand so the entry still reads as the keyboard's Paste.
	MenuBuilder.AddMenuEntry(
		LOCTEXT("PasteMember", "Paste"),
		LOCTEXT("PasteMemberToolTip", "Declare what the Verse source on the clipboard spells, at the end of the class: a member, or every member and supertype of a class."),
		FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "GenericCommands.Paste"),
		FUIAction(
			FExecuteAction::CreateSP(this, &SVerseDetailsPanel::PasteMember),
			FCanExecuteAction::CreateLambda([bCanPaste]()
			{
				return bCanPaste;
			})),
		NAME_None,
		EUserInterfaceActionType::Button,
		NAME_None,
		FInputChord(EModifierKey::Control, EKeys::V).GetInputText());
}

TSharedPtr<SWidget> SVerseDetailsPanel::OnContextMenuOpening()
{
	// Reached only from the tree's empty area: a row claims its own right click, and nothing else is a target.
	if (!CanPasteMember())
	{
		return nullptr;
	}

	FString ClipboardText;
	FPlatformApplicationMisc::ClipboardPaste(ClipboardText);

	FMenuBuilder MenuBuilder(true, CommandList);
	MenuBuilder.BeginSection("Edit", LOCTEXT("PanelMenuEditSection", "Edit"));
	AddPasteMemberEntry(MenuBuilder, CanImportMemberText(ClipboardText));
	MenuBuilder.EndSection();
	return MenuBuilder.MakeWidget();
}

bool SVerseDetailsPanel::CanImportMemberText(const FString& Text) const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<const FVerseCodeModelScope> Scope = CodeModelSubsystem != nullptr ? UE::VerseCodeModelDebugger::FindHeldScope(CodeModelSubsystem->GetCodeModel(), VersePath) : nullptr;
	const FVerseCodeModelClass* const Class = CastNode<FVerseCodeModelClass>(Scope.Get());
	return Scope.IsValid() && (Scope->CanImportFieldVerseText(Text) || Scope->CanImportFunctionVerseText(Text) || (Class != nullptr && Class->CanImportMembersVerseText(Text)));
}

void SVerseDetailsPanel::PasteAsNewClass()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

	FString Text;
	FPlatformApplicationMisc::ClipboardPaste(Text);

	const FString CopiedName = CodeModel.Text().GetClassNameFromText(Text);
	if (CopiedName.IsEmpty())
	{
		FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("PasteAsNewClassNotAClass", "The clipboard does not hold a Verse class."));
		return;
	}

	// Unique in the destination module, the way a pasted member's name is unique in its class.
	const UE::Core::FVersePath ModuleVersePath = GetVersePathParent(VersePath);
	FString Name = CopiedName;
	for (int32 Suffix = 1; CodeModel.Query().HasVersePath(MakeChildVersePath(ModuleVersePath, Name)); ++Suffix)
	{
		Name = CopiedName + FString::FromInt(Suffix);
	}

	FSlateApplication::Get().DismissAllMenus();
	FSlateApplication::Get().PushMenu(
		SharedThis(this),
		FWidgetPath(),
		SNew(STextEntryPopup)
			.Label(LOCTEXT("PasteAsNewClassLabel", "New class name, or a full Verse path"))
			.DefaultText(FText::FromString(Name))
			.SelectAllTextWhenFocused(true)
			.OnTextCommitted(FOnTextCommitted::CreateSP(this, &SVerseDetailsPanel::CreateClassFromClipboard, MoveTemp(Text))),
		FSlateApplication::Get().GetCursorPos(),
		FPopupTransitionEffect(FPopupTransitionEffect::TypeInPopup));
}

void SVerseDetailsPanel::CreateClassFromClipboard(const FText& NameText, ETextCommit::Type CommitType, FString ClipboardText)
{
	FSlateApplication::Get().DismissAllMenus();
	if (CommitType != ETextCommit::OnEnter)
	{
		return;
	}

	const FString Entered = NameText.ToString().TrimStartAndEnd();
	const UE::Core::FVersePath NewVersePath = Entered.StartsWith(TEXT("/"))
		? MakeVersePath(Entered)
		: MakeChildVersePath(GetVersePathParent(VersePath), Entered);

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

	if (!NewVersePath.IsValid())
	{
		FMessageDialog::Open(
			EAppMsgType::Ok,
			FText::Format(LOCTEXT("PasteAsNewClassBadName", "'{0}' is not a valid Verse class name or path."), FText::FromString(Entered)));
		return;
	}

	if (CodeModel.Query().HasVersePath(NewVersePath))
	{
		FMessageDialog::Open(
			EAppMsgType::Ok,
			FText::Format(LOCTEXT("PasteAsNewClassTaken", "'{0}' already exists. Choose another name for the pasted class."), NewVersePath.AsText()));
		return;
	}

	// The new class takes the view over. The shown class keeps its edits in the model, but an added class
	// with no file yet has no row in the path picker to come back through, so what is unsaved is saved first.
	if (HasUnsavedChanges() && !SaveShownClass())
	{
		return;
	}

	if (!CodeModel.Text().ImportClassText(ClipboardText, NewVersePath))
	{
		FMessageDialog::Open(
			EAppMsgType::Ok,
			FText::Format(LOCTEXT("PasteAsNewClassFailed", "Could not create '{0}' from the clipboard. See the Output Log for details."), FText::FromString(Entered)));
		return;
	}

	OnNavigateToClass.ExecuteIfBound(NewVersePath);
}

FReply SVerseDetailsPanel::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	return CommandList->ProcessCommandBindings(InKeyEvent) ? FReply::Handled() : SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}

FReply SVerseDetailsPanel::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	// Takes the keyboard, which is what lets Ctrl+V reach the panel's command list.
	return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeGroupRow(
	const FString& Label,
	const TSharedRef<FDetailsPanelNode>& Node)
{
	// A field whose value expands is still a field: it is a heading only in how it is laid out, so it keeps
	// the name and type controls a leaf row has.
	const bool bIsField = Node->GetKind() == EDetailsPanelNodeKind::Field;

	TSharedRef<SWidget> NameContent = SNullWidget::NullWidget;
	if (bIsField)
	{
		NameContent = MakeNameWidget(Node);
	}
	else if (static_cast<const FDetailsPanelGroupNode&>(*Node).IsHeading())
	{
		// Set like a details view category, which is what the two headings are to the rows under them. The
		// uppercase is product design: it tells the two headings apart from the declaring-type groups below.
		NameContent = SNew(STextBlock)
			.Text(FText::FromString(Label))
			.Font(FAppStyle::GetFontStyle("DetailsView.CategoryFontStyle"))
			.TransformPolicy(ETextTransformPolicy::ToUpper)
			.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentWhite"))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}
	else
	{
		NameContent = SNew(STextBlock)
			.Text(FText::FromString(Label))
			.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentWhite"))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}

	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			NameContent
		];

	if (bIsField && IsRowEditing(Node))
	{
		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				MakeStorageWidget(StaticCastSharedRef<FDetailsPanelFieldNode>(Node))
			];

		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				MakeTypeWidget(StaticCastSharedRef<FDetailsPanelFieldNode>(Node))
			];

		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				MakeAccessWidget(Node)
			];
	}

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeClassRelationDropdowns(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeCollectionControls(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeOverrideToggle(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeRowControls(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeAmbiguousNameMarker(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeModifiedMarker(Node)
		];

	if (!bIsField || !IsRowEditing(Node))
	{
		return Row;
	}

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			Row
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			MakeRowFacts(StaticCastSharedRef<FDetailsPanelFieldNode>(Node))
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeClassRelationDropdowns(const TSharedRef<FDetailsPanelNode>& Node)
{
	if (!RootNode.IsValid() || &Node.Get() != RootNode.Get())
	{
		return SNullWidget::NullWidget;
	}

	TSharedRef<SHorizontalBox> Dropdowns = SNew(SHorizontalBox);

	// With no supertypes there is no list to hang the add on, so it stands on the row by itself.
	if (SupertypeRows.IsEmpty())
	{
		Dropdowns->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				MakeAddSupertypeButton()
			];
	}
	else
	{
		// Counts what the class will inherit, so taking one out drops the count at once rather than after
		// the save. The row for it stays in the list, which is where the way back lives.
		int32 KeptNum = 0;
		for (const FSupertypeRow& Row : SupertypeRows)
		{
			KeptNum += Row.IsRemoved() ? 0 : 1;
		}

		Dropdowns->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeVersePathListDropdown(
					FText::Format(
						LOCTEXT("SupertypesLabel", "{0} {0}|plural(one=supertype,other=supertypes)"),
						KeptNum),
					LOCTEXT("SupertypesToolTip", "What this class inherits: what its declaration names, then what it reaches through those. Indirect ones are as of the last Verse build."),
					FOnGetContent::CreateSP(this, &SVerseDetailsPanel::MakeSupertypesMenu))
			];
	}

	if (!Implementors.IsEmpty())
	{
		Dropdowns->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SVerseDetailsPanelPrivate::MakeVersePathListDropdown(
					FText::Format(
						LOCTEXT("ImplementorsLabel", "{0} {0}|plural(one=implementor,other=implementors)"),
						Implementors.Num()),
					LOCTEXT("ImplementorsToolTip", "Every class, interface and struct that inherits this one, at any depth. As of the last Verse build."),
					FOnGetContent::CreateSP(this, &SVerseDetailsPanel::MakeImplementorsMenu))
			];
	}

	return Dropdowns;
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeSupertypesMenu()
{
	TSharedRef<SVerticalBox> Rows = SNew(SVerticalBox);

	for (const FSupertypeRow& Row : SupertypeRows)
	{
		Rows->AddSlot()
			.AutoHeight()
			[
				MakeSupertypeRow(Row)
			];
	}

	return SVerseDetailsPanelPrivate::MakeMenuFrame(Rows, MakeAddSupertypeButton());
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeSupertypeRow(const FSupertypeRow& Row)
{
	TSharedRef<SHorizontalBox> RowBox = SNew(SHorizontalBox);

	// A supertype on its way out is shown plainly rather than as a link: the class is about to stop
	// inheriting it, and it is said in words as well as in colour, which a menu row makes easy to miss.
	if (Row.IsRemoved())
	{
		RowBox->AddSlot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::Format(
					LOCTEXT("SupertypeRemovedLabel", "{0}{1}  (removed on save)"), Row.VersePath.AsText(), FText::FromString(Row.TypeArgumentsText)))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
	}
	else
	{
		RowBox->AddSlot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SVerseDetailsPanelPrivate::MakeVersePathLink(Row.VersePath, OnNavigateToClass)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(FText::FromString(Row.TypeArgumentsText))
				]
			];
	}

	// Only what this class's own declaration names can be changed from here. One reached through another
	// supertype belongs to the class in between, whose file this panel is not showing.
	if (Row.IsDeclaredHere() && bIsEditable)
	{
		const bool bIsRemoved = Row.IsRemoved();

		RowBox->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8.0f, 0.0f, 0.0f, 0.0f)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					bIsRemoved ? FName("Icons.PlusCircle") : FName("Icons.Delete"),
					bIsRemoved
						? LOCTEXT("KeepSupertypeToolTip", "Keep inheriting this after all. The declaration is left as it is.")
						: LOCTEXT("RemoveSupertypeToolTip", "Stop inheriting this. The declaration loses it on the next save, and everything it brought with it goes with it."),
					FOnClicked::CreateSP(
						this, &SVerseDetailsPanel::OnToggleSupertypeRemovedClicked, Row.VersePath, bIsRemoved))
			];
	}

	return RowBox;
}

FReply SVerseDetailsPanel::OnToggleSupertypeRemovedClicked(UE::Core::FVersePath SupertypeVersePath, bool bIsRemoved)
{
	const TSharedPtr<FVerseCodeModelClass> Class = ResolveClass();
	if (!Class.IsValid())
	{
		return FReply::Handled();
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("ToggleSupertypeTransaction", "Change Verse Supertype"));

	// One call each way, the same switch the override dot is: adding back a supertype flagged to come out
	// is what un-flags it, so there is no third state to spell.
	const bool bChanged = bIsRemoved
		? Class->AddSupertype(SupertypeVersePath).bOk
		: Class->RemoveSupertype(SupertypeVersePath).bOk;

	if (bChanged)
	{
		// The rows were built from the list this just changed, so the open menu is already out of date.
		FSlateApplication::Get().DismissAllMenus();
		Refresh();
	}

	return FReply::Handled();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeImplementorsMenu() const
{
	TSharedRef<SVerticalBox> Rows = SNew(SVerticalBox);

	for (const UE::Core::FVersePath& Implementor : Implementors)
	{
		Rows->AddSlot()
			.AutoHeight()
			[
				SVerseDetailsPanelPrivate::MakeVersePathLink(Implementor, OnNavigateToClass)
			];
	}

	// No add: what inherits this class is decided by those classes, not by this one.
	return SVerseDetailsPanelPrivate::MakeMenuFrame(Rows, SNullWidget::NullWidget);
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAddSupertypeButton()
{
	// A class whose source cannot be written cannot be given a supertype either.
	if (!bIsEditable || !RootNode.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	// A struct can have none at all.
	const TSharedPtr<FVerseCodeModelClass> Class = ResolveClass();
	if (!Class.IsValid() || Class->GetClassKind() == EVerseCodeModelClassKind::Struct)
	{
		return SNullWidget::NullWidget;
	}

	return SNew(SComboButton)
		.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
		.ContentPadding(FMargin(2.0f, 0.0f))
		.ToolTipText(LOCTEXT("AddSupertypeToolTip", "Name a supertype: a class to extend or an interface to implement. Written into this class's declaration on the next save."))
		.OnGetMenuContent(this, &SVerseDetailsPanel::MakeAddSupertypeMenu)
		.ButtonContent()
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.PlusCircle"))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("AddSupertype", "Supertype"))
			]
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAddSupertypeMenu()
{
	const TSharedPtr<FVerseCodeModelClass> Class = ResolveClass();
	if (!Class.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	// Verse allows one superclass, and an interface can only inherit interfaces - the same rules
	// AddSupertype holds the choice to. Classes stay listed when one applies, disabled with it as
	// the reason, so what cannot be picked still says why rather than vanishing.
	UE::Core::FVersePath SuperclassVersePath;
	TArray<UE::Core::FVersePath> Excluded;
	for (const FVerseCodeModelSupertype& Supertype : Class->GetSupertypes())
	{
		Excluded.Add(Supertype.GetVersePath());

		const TSharedPtr<FVerseCodeModelClass> Named =
			UVerseCodeModelSubsystem::Get()->GetCodeModel().FindClass(Supertype.GetVersePath()).Pin();
		if (Named.IsValid() && Named->GetClassKind() == EVerseCodeModelClassKind::Class)
		{
			SuperclassVersePath = Supertype.GetVersePath();
		}
	}

	FText ClassesDisabledReason;
	if (Class->GetClassKind() == EVerseCodeModelClassKind::Interface)
	{
		ClassesDisabledReason = LOCTEXT("InterfaceInheritsInterfaces", "An interface can only inherit other interfaces.");
	}
	else if (SuperclassVersePath.IsValid())
	{
		ClassesDisabledReason = FText::Format(
			LOCTEXT("SuperclassAlreadyNamed", "'{0}' is already the superclass, and a class extends at most one."),
			FText::FromString(SuperclassVersePath.ToString()));
	}

	return SNew(SVerseFieldTypePicker)
		.Mode(EVerseTypePickerMode::Supertype)
		.KeptListing(SupertypeListing)
		.OwningClassVersePath(VersePath)
		.ExcludedVersePaths(MoveTemp(Excluded))
		.ClassesDisabledReason(ClassesDisabledReason)
		.OnClassChosen(SVerseFieldTypePicker::FOnClassChosen::CreateSP(
			this, &SVerseDetailsPanel::OnSupertypeChosen));
}

void SVerseDetailsPanel::OnSupertypeChosen(const UE::Core::FVersePath& SupertypeVersePath)
{
	const TSharedPtr<FVerseCodeModelClass> Class = ResolveClass();
	if (!Class.IsValid())
	{
		return;
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("AddSupertypeTransaction", "Add Verse Supertype"));
	if (const FVerseCodeModelResult Added = Class->AddSupertype(SupertypeVersePath); !Added)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' was not added to '%ls': %ls", *SupertypeVersePath, *VersePath, *Added.Reason.ToString());
		return;
	}

	// The list is rebuilt from the model, so the new supertype shows at once - as one this class declares,
	// which is what makes it removable again before it has ever been written.
	Refresh();
}

bool SVerseDetailsPanel::IsOverriddenHere(const TSharedRef<FDetailsPanelNode>& Node) const
{
	// Written and staying, or requested and not yet written. A written declaration flagged for removal
	// is neither: the row already shows the value it is about to inherit.
	switch (Node->GetKind())
	{
	case EDetailsPanelNodeKind::Field:
	{
		const TSharedRef<FDetailsPanelFieldNode> FieldNode = StaticCastSharedRef<FDetailsPanelFieldNode>(Node);
		return (FieldNode->IsOverride() && !FieldNode->IsDeclarationRemoved()) || FieldNode->IsOverridePending();
	}

	case EDetailsPanelNodeKind::Function:
	{
		const TSharedRef<FDetailsPanelFunctionNode> FunctionNode = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node);
		return (FunctionNode->IsOverride() && !FunctionNode->IsDeclarationRemoved()) || FunctionNode->IsOverridePending();
	}

	default:
		return false;
	}
}

bool SVerseDetailsPanel::IsRowEditable(const TSharedRef<FDetailsPanelFieldNode>& Node) const
{
	// A name two members answer to cannot be written: every way this panel writes one - an archetype
	// initializer, an <override> declaration - names it, and the name does not say which is meant.
	if (!bIsEditable || Node->IsDeclarationRemoved() || Node->HasAccessors() || Node->IsNameAmbiguous())
	{
		return false;
	}

	// Trap: the model reads a `var` at the top of a module, a `weak_map(session, t)`, but refuses to write one.
	const TSharedPtr<const FVerseCodeModelField> RootField = Node->GetRootField().Pin();
	const bool bIsVar = RootField.IsValid() && RootField->GetStorage() == EVerseCodeModelFieldStorage::Var;
	if (bIsVar && !ResolveClass().IsValid())
	{
		return false;
	}

	// A requested override makes an inherited field writable before anything is written: the save will
	// declare it in this class, so the value the user types is what that declaration carries.
	return !Node->IsInherited() || Node->IsOverridePending();
}

bool SVerseDetailsPanel::IsRowEditable(const TSharedRef<FDetailsPanelNode>& Node) const
{
	switch (Node->GetKind())
	{
	case EDetailsPanelNodeKind::Field:
		return IsRowEditable(StaticCastSharedRef<FDetailsPanelFieldNode>(Node));

	case EDetailsPanelNodeKind::Function:
	{
		const TSharedRef<FDetailsPanelFunctionNode> FunctionNode = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node);
		if (!bIsEditable || FunctionNode->IsDeclarationRemoved())
		{
			return false;
		}

		// A requested override is this class's to edit before anything is written: the save declares it here.
		return !FunctionNode->IsInherited() || FunctionNode->IsOverridePending();
	}

	case EDetailsPanelNodeKind::Expression:
	{
		const TSharedRef<FDetailsPanelExpressionNode> ExpressionNode = StaticCastSharedRef<FDetailsPanelExpressionNode>(Node);
		const TSharedPtr<const FVerseCodeModelFunction> Function = ExpressionNode->ResolveFunction();
		return bIsEditable && Function.IsValid() && !Function->IsDeclarationRemoved() && !ExpressionNode->IsInherited();
	}

	default:
		return false;
	}
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeOverrideToggle(const TSharedRef<FDetailsPanelNode>& Node)
{
	if (!bIsEditable)
	{
		return SNullWidget::NullWidget;
	}

	// Both sides of the switch: Inherited is the state with no override, Override the state with one a
	// build has seen. Offering it only for Inherited would light the dot and then lose it on the next
	// compile, leaving no way back.
	bool bIsPending = false;
	UE::Core::FVersePath MemberVersePath;

	// What the program is asked about: a renamed member is compiled under its source path until a save and build.
	UE::Core::FVersePath ProgramVersePath;
	switch (Node->GetKind())
	{
	case EDetailsPanelNodeKind::Field:
	{
		const TSharedRef<FDetailsPanelFieldNode> FieldNode = StaticCastSharedRef<FDetailsPanelFieldNode>(Node);
		if (!FieldNode->IsRootField() || !(FieldNode->IsInherited() || FieldNode->IsOverride()) || FieldNode->HasAccessors())
		{
			return SNullWidget::NullWidget;
		}

		bIsPending = FieldNode->IsOverridePending();
		MemberVersePath = FieldNode->GetVersePath();
		const TSharedPtr<const FVerseCodeModelField> Field = FieldNode->GetRootField().Pin();
		ProgramVersePath = Field.IsValid() && Field->GetSourceVersePath().IsValid() ? Field->GetSourceVersePath() : MemberVersePath;
		break;
	}

	case EDetailsPanelNodeKind::Function:
	{
		const TSharedRef<FDetailsPanelFunctionNode> FunctionNode = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node);
		if (!(FunctionNode->IsInherited() || FunctionNode->IsOverride()) || FunctionNode->IsFinal())
		{
			return SNullWidget::NullWidget;
		}

		bIsPending = FunctionNode->IsOverridePending();
		MemberVersePath = FunctionNode->GetVersePath();
		const TSharedPtr<const FVerseCodeModelFunction> Function = FunctionNode->ResolveFunction();
		ProgramVersePath = Function.IsValid() && Function->GetSourceVersePath().IsValid() ? Function->GetSourceVersePath() : MemberVersePath;
		break;
	}

	default:
		return SNullWidget::NullWidget;
	}

	const bool bIsFunction = Node->GetKind() == EDetailsPanelNodeKind::Function;

	// Decided when the row is built: a toggle rebuilds the rows, so the tooltip never outlives its state.
	FText ToolTip;
	bool bCanToggle = true;
	if (bIsPending)
	{
		ToolTip = bIsFunction
			? LOCTEXT("ClearFunctionOverrideToolTip", "Stop overriding this inherited function. Nothing has been written yet, so the declaration simply will not be added.")
			: LOCTEXT("ClearOverrideToolTip", "Stop overriding this inherited field. Nothing has been written yet, so the declaration simply will not be added.");
	}
	else if (IsOverriddenHere(Node))
	{
		ToolTip = bIsFunction
			? LOCTEXT("RemoveFunctionOverrideToolTip", "Stop overriding this function. The declaration comes out of this class on the next save and the row goes back to the inherited one; the class that declares it is left alone.")
			: LOCTEXT("RemoveOverrideToolTip", "Stop overriding this field. The declaration comes out of this class on the next save and the row goes back to the inherited value; the class that declares it is left alone.");
	}
	else
	{
		// The same gate RequestFieldOverride and RequestFunctionOverride apply, shown as a disabled dot rather
		// than a click that only logs. A member no build has seen is left to the model's own skip.
		UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
		if (CodeModelSubsystem != nullptr && CodeModelSubsystem->GetMutableCodeModel().Program().HasVersePath(ProgramVersePath))
		{
			const FVerseCodeModelAccessCheck Access = CodeModelSubsystem->GetCodeModel().Validation().CanOverride(VersePath, ProgramVersePath);
			if (!Access.bAllowed)
			{
				bCanToggle = false;
				ToolTip = FText::Format(
					LOCTEXT("CannotOverrideToolTip", "This member cannot be overridden here: {0}"),
					FText::FromString(Access.Reason));
			}
		}

		if (bCanToggle)
		{
			ToolTip = FText::Format(
				bIsFunction
					? LOCTEXT("RequestFunctionOverrideToolTip", "Override this function. Saving declares it in this class with <override> and a body that calls the inherited one, leaving '{0}' alone.")
					: LOCTEXT("RequestOverrideToolTip", "Override this field, so its value can be edited here. Saving declares it in this class with <override>, leaving '{0}' alone."),
				MemberVersePath.AsText());
		}
	}

	return SNew(SButton)
		.ButtonStyle(FAppStyle::Get(), "SimpleButton")
		.ContentPadding(FMargin(2.0f, 0.0f))
		.IsEnabled(bCanToggle)
		.ToolTipText(ToolTip)
		.OnClicked(this, &SVerseDetailsPanel::OnToggleOverrideClicked, Node)
		[
			SNew(SImage)
			.Image(OverrideDotBrush.Get())
			.ColorAndOpacity_Lambda([this, Node]()
			{
				return IsOverriddenHere(Node) ? FStyleColors::Primary : FStyleColors::Hover;
			})
		];
}

FReply SVerseDetailsPanel::OnToggleOverrideClicked(TSharedRef<FDetailsPanelNode> Node)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<FVerseCodeModelClass> Class =
		CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().FindClass(VersePath).Pin() : nullptr;

	if (!Class.IsValid())
	{
		return FReply::Handled();
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("ToggleOverrideTransaction", "Change Verse Override"));

	// One call each way: the clear knows whether the override was only requested or has been written, and
	// either forgets the request or flags the declaration for removal.
	const FName MemberName = SVerseDetailsPanelPrivate::GetMemberName(*Node);
	bool bChanged = false;
	if (Node->GetKind() == EDetailsPanelNodeKind::Function)
	{
		const TSharedPtr<const FVerseCodeModelFunction> Function = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node)->ResolveFunction();
		bChanged = Function.IsValid()
			&& (IsOverriddenHere(Node)
				? Class->ClearFunctionOverride(*Function).IsValid()
				: Class->RequestFunctionOverride(*Function).IsValid());
	}
	else
	{
		bChanged = IsOverriddenHere(Node)
			? Class->ClearFieldOverride(MemberName).IsValid()
			: Class->RequestFieldOverride(MemberName).IsValid();
	}

	if (bChanged)
	{
		// The row's widgets are built read-only or not, so the row has to be generated again.
		Refresh();
	}

	return FReply::Handled();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeCollectionControls(const TSharedRef<FDetailsPanelNode>& Node)
{
	if (Node->GetKind() != EDetailsPanelNodeKind::Field)
	{
		return SNullWidget::NullWidget;
	}

	const TSharedRef<FDetailsPanelFieldNode> FieldNode = StaticCastSharedRef<FDetailsPanelFieldNode>(Node);
	if (!IsRowEditable(FieldNode))
	{
		return SNullWidget::NullWidget;
	}

	const bool bHoldsArray =
		SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelArrayValue>(FieldNode).IsValid();

	const bool bHoldsMap =
		SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelMapValue>(FieldNode).IsValid();

	const TSharedPtr<const FVerseCodeModelCompositeValue> Enclosing = FieldNode->ResolveEnclosingValue();
	const bool bIsElement = CastNode<FVerseCodeModelArrayValue>(Enclosing).IsValid();
	const bool bIsEntry = CastNode<FVerseCodeModelMapValue>(Enclosing).IsValid();

	// As for the value widget: a field declared by its type alone has no value, so no option to set or unset.
	const TSharedPtr<const FVerseCodeModelField> RootField = FieldNode->IsRootField() ? FieldNode->GetRootField().Pin() : nullptr;
	const bool bHoldsOption =
		SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelOptionValue>(FieldNode).IsValid()
		&& (!RootField.IsValid() || RootField->GetInitializer() != EVerseCodeModelFieldInitializer::Missing);

	if (!bHoldsArray && !bHoldsMap && !bHoldsOption && !bIsElement && !bIsEntry)
	{
		return SNullWidget::NullWidget;
	}

	TSharedRef<SHorizontalBox> Controls = SNew(SHorizontalBox);

	if (bHoldsOption)
	{
		// Here rather than in the value widget: a set option has a row under it, so it is drawn as a heading, which
		// has controls and no value widget.
		Controls->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("SetOptionToolTip", "Whether the option holds a value. Setting it gives it the default of its value type, to edit on the row under it. Unsetting it drops the value it holds."))
				.IsChecked_Lambda([FieldNode]()
				{
					const TSharedPtr<const FVerseCodeModelOptionValue> Option =
						SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelOptionValue>(FieldNode);
					if (!Option.IsValid())
					{
						return ECheckBoxState::Undetermined;
					}

					return Option->IsSet() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged(this, &SVerseDetailsPanel::OnOptionSetChanged, FieldNode)
			];
	}

	if (bHoldsArray)
	{
		Controls->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					"Icons.PlusCircle",
					LOCTEXT("AddElementToolTip", "Append an element, built from the array's declared element type."),
					FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnAddElementClicked, FieldNode))
			];
	}

	if (bHoldsMap)
	{
		Controls->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					"Icons.PlusCircle",
					LOCTEXT("AddMapEntryToolTip", "Append an entry, its key and its value built from the map's declared types. Set its key: until then it may equal another entry's."),
					FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnAddMapEntryClicked, FieldNode))
			];
	}

	if (bIsElement)
	{
		Controls->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					"Icons.Delete",
					LOCTEXT("RemoveElementToolTip", "Remove this element from the array."),
					FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnRemoveElementClicked, FieldNode))
			];
	}

	if (bIsEntry)
	{
		Controls->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					"Icons.Delete",
					LOCTEXT("RemoveMapEntryToolTip", "Remove this entry from the map."),
					FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnRemoveMapEntryClicked, FieldNode))
			];
	}

	return Controls;
}

FReply SVerseDetailsPanel::OnAddElementClicked(TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelArrayValue> Array =
		SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelArrayValue>(Node);

	if (Array.IsValid())
	{
		const FVerseEditScope Transaction(VersePath, LOCTEXT("AddElementTransaction", "Add Verse Array Element"));
		Array->AddElement();

		// The rows are built from the element count, so they no longer describe the array. A full refresh
		// rather than a tree refresh: the nodes themselves are what address the elements.
		Refresh();
	}

	return FReply::Handled();
}

FReply SVerseDetailsPanel::OnRemoveElementClicked(TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelArrayValue> Array =
		CastNode<FVerseCodeModelArrayValue>(Node->ResolveMutableEnclosingValue());

	const FVerseEditScope Transaction(VersePath, LOCTEXT("RemoveElementTransaction", "Remove Verse Array Element"));
	if (Array.IsValid() && Array->RemoveElementByName(Node->GetElementName()))
	{
		Refresh();
	}

	return FReply::Handled();
}

void SVerseDetailsPanel::OnOptionSetChanged(ECheckBoxState NewState, TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelOptionValue> Option =
		SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelOptionValue>(Node);

	const bool bSet = NewState == ECheckBoxState::Checked;
	if (!Option.IsValid() || Option->IsSet() == bSet)
	{
		return;
	}

	const FVerseEditScope Transaction(
		VersePath,
		bSet ? LOCTEXT("SetOptionTransaction", "Set Verse Option") : LOCTEXT("UnsetOptionTransaction", "Unset Verse Option"));
	const bool bChanged = bSet ? Option->Set().IsValid() : static_cast<bool>(Option->Unset());
	if (bChanged)
	{
		// The row under the option is there only while it holds a value.
		Refresh();
	}
}

FReply SVerseDetailsPanel::OnAddMapEntryClicked(TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelMapValue> Map =
		SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelMapValue>(Node);

	if (Map.IsValid())
	{
		const FVerseEditScope Transaction(VersePath, LOCTEXT("AddMapEntryTransaction", "Add Verse Map Entry"));
		Map->AddEntry();

		// As for an array's element: the rows are built from the entry count and address the entries by index.
		Refresh();
	}

	return FReply::Handled();
}

FReply SVerseDetailsPanel::OnRemoveMapEntryClicked(TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelMapValue> Map =
		CastNode<FVerseCodeModelMapValue>(Node->ResolveMutableEnclosingValue());

	const FVerseEditScope Transaction(VersePath, LOCTEXT("RemoveMapEntryTransaction", "Remove Verse Map Entry"));
	if (Map.IsValid() && Map->RemoveEntryAt(Map->GetElementIndex(Node->GetElementName())))
	{
		Refresh();
	}

	return FReply::Handled();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeRowControls(const TSharedRef<FDetailsPanelNode>& Node)
{
	if (!bIsEditable)
	{
		return SNullWidget::NullWidget;
	}

	// Each heading carries the add for what sits under it; no other group row - the class's own included - has
	// a control. A field needs its type picked, so its add opens the picker; a function's is a plain button.
	if (Node->GetKind() == EDetailsPanelNodeKind::Group)
	{
		const FDetailsPanelGroupNode& Group = static_cast<const FDetailsPanelGroupNode&>(*Node);
		if (!Group.IsHeading())
		{
			return SNullWidget::NullWidget;
		}

		if (Group.GetContent() == EDetailsPanelGroupContent::Attributes)
		{
			return SNew(SComboButton)
				.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButtonWithIcon")
				.ContentPadding(FMargin(2.0f, 0.0f))
				.HasDownArrow(false)
				.ToolTipText(LOCTEXT("AddAttributeToolTip", "Put an @attribute before the class's declaration, its arguments at their defaults."))
				.OnGetMenuContent(this, &SVerseDetailsPanel::MakeAddAttributeMenu, FName())
				.ButtonContent()
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.PlusCircle"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}

		if (Group.GetContent() == EDetailsPanelGroupContent::Fields)
		{
			return SNew(SComboButton)
				// The WithIcon variant's inner button is the icon-only "SimpleButton" the function heading's
				// plain add uses, so the two plus icons line up.
				.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButtonWithIcon")
				.ContentPadding(FMargin(2.0f, 0.0f))
				.HasDownArrow(false)
				.ToolTipText(LOCTEXT("AddFieldToolTip", "Declare a new <public> member of the chosen type at the end of the class."))
				.OnGetMenuContent(this, &SVerseDetailsPanel::MakeAddFieldMenu)
				.ButtonContent()
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.PlusCircle"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}

		return SVerseDetailsPanelPrivate::MakeIconButton(
			"Icons.PlusCircle",
			LOCTEXT("AddFunctionToolTip", "Declare a new <public> function at the end of the class."),
			FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnAddFunctionClicked));
	}

	// Removed outright, as a supertype the declaration names is: there is nothing else to do to one yet.
	if (Node->GetKind() == EDetailsPanelNodeKind::Attribute)
	{
		return SVerseDetailsPanelPrivate::MakeIconButton(
			"Icons.Delete",
			LOCTEXT("RemoveAttributeToolTip", "Take this attribute off the declaration on the next save."),
			FOnClicked::CreateSP(
				this,
				&SVerseDetailsPanel::OnRemoveAttributeClicked,
				StaticCastSharedRef<FDetailsPanelAttributeNode>(Node)->GetClassVersePath(),
				StaticCastSharedRef<FDetailsPanelAttributeNode>(Node)->GetOwnerFieldName()));
	}

	// Only a field of the class: a row addressing something inside a value is removed, when it can be, by
	// the control its enclosing composite puts there.
	if (Node->GetKind() == EDetailsPanelNodeKind::Field && !StaticCastSharedRef<FDetailsPanelFieldNode>(Node)->IsRootField())
	{
		return SNullWidget::NullWidget;
	}

	const bool bIsExpression = Node->GetKind() == EDetailsPanelNodeKind::Expression;

	TSharedRef<SHorizontalBox> Controls = SNew(SHorizontalBox);

	if (IsRowEditing(Node))
	{
		Controls->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					"Icons.Check",
					LOCTEXT("CommitFieldToolTip", "Done editing this member."),
					FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnCloseRowEditClicked))
			];

		// Nothing to revert to: a rename or a retype is already on the field, and the model keeps no
		// history of what it held before.
		Controls->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					"Icons.X",
					LOCTEXT("CloseFieldToolTip", "Stop editing this member. Edits already made are kept."),
					FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnCloseRowEditClicked))
			];

		return Controls;
	}

	// One button rather than one per action: a row carries several markers already, and every member of
	// the class would otherwise hold two more.
	Controls->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SComboButton)
			.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
			.ContentPadding(FMargin(2.0f, 0.0f))
			.HasDownArrow(false)
			.ToolTipText(bIsExpression
				? LOCTEXT("ExpressionActionsToolTip", "What can be done to this expression.")
				: LOCTEXT("FieldActionsToolTip", "What can be done to this member."))
			.OnGetMenuContent(bIsExpression
				? FOnGetContent::CreateSP(this, &SVerseDetailsPanel::MakeExpressionActionsMenu, StaticCastSharedRef<FDetailsPanelExpressionNode>(Node))
				: FOnGetContent::CreateSP(this, &SVerseDetailsPanel::MakeMemberActionsMenu, Node))
			.ButtonContent()
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.EllipsisVerticalNarrow"))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
		];

	return Controls;
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeMemberActionsMenu(TSharedRef<FDetailsPanelNode> Node)
{
	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.AddMenuEntry(
		LOCTEXT("EditField", "Edit"),
		Node->GetKind() == EDetailsPanelNodeKind::Function
			? LOCTEXT("EditFunctionToolTip", "Edit this function: its name, who can reach it, and where it is declared.")
			: LOCTEXT("EditFieldToolTip", "Edit this member: its name, its type, and where it is declared."),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this, Node]()
		{
			OnEditRowClicked(Node);
		})));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("RemoveField", "Delete"),
		LOCTEXT("RemoveFieldToolTip", "Remove this member's declaration from the class."),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this, Node]()
		{
			OnRemoveMemberClicked(Node);
		})));

	return MenuBuilder.MakeWidget();
}

bool SVerseDetailsPanel::IsRowEditing(const TSharedRef<FDetailsPanelNode>& Node) const
{
	return !EditingRow.IsEmpty() && Node->GetIdentity() == EditingRow;
}

FReply SVerseDetailsPanel::OnEditRowClicked(TSharedRef<FDetailsPanelNode> Node)
{
	// One row at a time, so this also closes whichever row was open.
	EditingRow = Node->GetIdentity();

	// A field's attributes appear under it only now, so the row opens to show them.
	const bool bHasAttributes = Node->GetKind() == EDetailsPanelNodeKind::Field
		&& Node->GetChildren().ContainsByPredicate([](const TSharedRef<FDetailsPanelNode>& Child) { return Child->GetKind() == EDetailsPanelNodeKind::Attribute; });
	if (bHasAttributes)
	{
		RowsTree->SetItemExpansion(Node, true);
	}

	RebuildRowWidgets();
	return FReply::Handled();
}

FReply SVerseDetailsPanel::OnCloseRowEditClicked()
{
	EditingRow.Reset();
	ExpressionEditMode = EVerseDetailsExpressionEditMode::Replace;
	bFocusEditingName = false;
	FunctionTextError = FText::GetEmpty();
	RebuildRowWidgets();
	return FReply::Handled();
}

/**
 * Throws away the generated row widgets so the rows are built again.
 *
 * A tree refresh is not enough: the view caches one widget per item and reuses it while the item is still
 * there, so a row whose content depends on panel state - which row is being edited - would keep the content
 * it was first built with.
 */
void SVerseDetailsPanel::RebuildRowWidgets()
{
	// The rows under a field depend on which row is being edited too.
	RowsTree->RequestTreeRefresh();
	RowsTree->RebuildList();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeRowFacts(const TSharedRef<FDetailsPanelFieldNode>& Node)
{
	const UE::Core::FVersePath& FieldVersePath = Node->GetVersePath();

	// The class the member is declared in, by name: the path it sits at is already the line above, and two
	// long paths just truncate to look like each other.
	const UE::Core::FVersePath EnclosingPath = GetVersePathParent(FieldVersePath);
	const FString DeclaringClass = EnclosingPath.IsValid()
		? GetVersePathLeaf(EnclosingPath)
		: FieldVersePath.ToString();

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SVerseDetailsPanelPrivate::MakeFactRow(LOCTEXT("FactVersePath", "Verse path"), FieldVersePath.ToString())
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SVerseDetailsPanelPrivate::MakeFactRow(
				Node->IsInherited()
					? LOCTEXT("FactInheritedFrom", "Inherited from")
					: LOCTEXT("FactDeclaredIn", "Declared in"),
				DeclaringClass)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			MakeFieldAttributesFact(Node)
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeFieldAttributesFact(const TSharedRef<FDetailsPanelFieldNode>& Node)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Node->GetRootField().Pin();
	if (!Node->IsRootField() || Node->IsInherited() || !Field.IsValid() || !IsRowEditable(Node))
	{
		return SNullWidget::NullWidget;
	}

	return SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(SVerseDetailsPanelPrivate::FieldNameColumnWidth)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("FactAttributes", "Attributes"))
				.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentGray"))
			]
		]

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(Field->GetAttributes().IsEmpty()
				? LOCTEXT("FactNoAttributes", "None")
				: LOCTEXT("FactAttributesBelow", "On the rows under this one"))
			.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentGray"))
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SComboButton)
			.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButtonWithIcon")
			.ContentPadding(FMargin(2.0f, 0.0f))
			.HasDownArrow(false)
			.ToolTipText(LOCTEXT("AddFieldAttributeToolTip", "Put an @attribute before the field's declaration, its arguments at their defaults."))
			.OnGetMenuContent(this, &SVerseDetailsPanel::MakeAddAttributeMenu, Field->GetName())
			.ButtonContent()
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.PlusCircle"))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAttributeMarker(const FVerseCodeModelMember& Member) const
{
	if (Member.GetAttributes().IsEmpty())
	{
		return SNullWidget::NullWidget;
	}

	TArray<FString> Names;
	for (const FVerseCodeModelAttribute& Attribute : Member.GetAttributes())
	{
		Names.Add(TEXT("@") + GetVersePathLeaf(Attribute.VersePath));
	}

	return SNew(STextBlock)
		.Text(INVTEXT("@"))
		.ToolTipText(FText::FromString(FString::Join(Names, TEXT("\n"))))
		.ColorAndOpacity(FSlateColor::UseSubduedForeground());
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeFunctionFacts(const TSharedRef<FDetailsPanelFunctionNode>& Node)
{
	const UE::Core::FVersePath& FunctionVersePath = Node->GetVersePath();

	const UE::Core::FVersePath EnclosingPath = GetVersePathParent(FunctionVersePath);
	const FString DeclaringClass = EnclosingPath.IsValid()
		? GetVersePathLeaf(EnclosingPath)
		: FunctionVersePath.ToString();

	const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();

	FText Body = LOCTEXT("FactBodyUnresolved", "Unknown: a Verse build has replaced this function.");
	if (Function.IsValid())
	{
		switch (Function->GetImplementation())
		{
		case EVerseCodeModelFunctionImplementation::Declared:
			Body = LOCTEXT("FactBodyDeclared", "In the Verse source.");
			break;

		case EVerseCodeModelFunctionImplementation::Missing:
			Body = LOCTEXT("FactBodyMissing", "None: a signature alone, for a subclass to implement.");
			break;

		case EVerseCodeModelFunctionImplementation::Native:
			Body = LOCTEXT("FactBodyNative", "In C++: the declaration is <native>.");
			break;
		}
	}

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SVerseDetailsPanelPrivate::MakeFactRow(LOCTEXT("FactVersePath", "Verse path"), FunctionVersePath.ToString())
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SVerseDetailsPanelPrivate::MakeFactRow(
				Node->IsInherited()
					? LOCTEXT("FactInheritedFrom", "Inherited from")
					: LOCTEXT("FactDeclaredIn", "Declared in"),
				DeclaringClass)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SVerseDetailsPanelPrivate::MakeFactRow(LOCTEXT("FactBody", "Body"), Body.ToString())
		];
}

EActiveTimerReturnType SVerseDetailsPanel::FocusPendingNameEdit(double CurrentTime, float DeltaTime)
{
	if (const TSharedPtr<SInlineEditableTextBlock> NameEdit = PendingNameEdit.Pin())
	{
		NameEdit->EnterEditingMode();
	}

	PendingNameEdit.Reset();
	return EActiveTimerReturnType::Stop;
}

/** The name, behind its access marker, which is laid out here so every row that has a name gets both. */
TSharedRef<SWidget> SVerseDetailsPanel::MakeNameWidget(const TSharedRef<FDetailsPanelNode>& Node)
{
	const TSharedPtr<const FVerseCodeModelMember> Member = ResolveMember(Node);

	TSharedRef<SWidget> NameText = SNullWidget::NullWidget;
	switch (Node->GetKind())
	{
	case EDetailsPanelNodeKind::Field:
		NameText = MakeNameTextWidget(StaticCastSharedRef<FDetailsPanelFieldNode>(Node));
		break;

	case EDetailsPanelNodeKind::Function:
	{
		// An override keeps the name it shadows, so only a function this class introduces can be renamed.
		const TSharedRef<FDetailsPanelFunctionNode> FunctionNode = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node);
		if (IsRowEditable(Node) && !FunctionNode->IsOverride() && !FunctionNode->IsOverridePending())
		{
			NameText = MakeEditableNameWidget(Node);
		}
		else
		{
			NameText = SNew(STextBlock)
				.Text(FText::FromName(SVerseDetailsPanelPrivate::GetMemberName(*Node)))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
		}
		break;
	}

	default:
		break;
	}

	// A row being edited shows the type in its picker instead.
	FString TypeText;
	if (Node->GetKind() == EDetailsPanelNodeKind::Field && !IsRowEditing(Node))
	{
		const TSharedPtr<const FVerseCodeModelValue> Value = StaticCastSharedRef<FDetailsPanelFieldNode>(Node)->ResolveValue();
		if (Value.IsValid())
		{
			TypeText = Value->GetDeclaredType().ToDisplayText();
		}
	}

	TSharedRef<SHorizontalBox> NameBox = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			Member.IsValid() ? MakeAccessMarker(*Member) : SNullWidget::NullWidget
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			Member.IsValid() && Node->GetKind() == EDetailsPanelNodeKind::Field ? MakeAttributeMarker(*Member) : SNullWidget::NullWidget
		];

	if (TypeText.IsEmpty())
	{
		NameBox->AddSlot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				NameText
			];

		return NameBox;
	}

	// The name keeps its width and the type takes what is left, so a column too narrow for both cuts the type short.
	NameBox->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			NameText
		];

	NameBox->AddSlot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		.Padding(6.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TypeText))
			.ToolTipText(FText::FromString(TypeText))
			.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		];

	return NameBox;
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeNameTextWidget(const TSharedRef<FDetailsPanelFieldNode>& Node)
{
	// A member of a value is named by its declaration elsewhere, and an inherited field by its base class -
	// overriding it does not change that: the override has to keep the name it shadows.
	if (!IsRowEditable(Node) || !Node->IsRootField() || Node->IsInherited())
	{
		return SNew(STextBlock)
			.Text(SVerseDetailsPanelPrivate::GetRowLabel(Node))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}

	return MakeEditableNameWidget(Node);
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeEditableNameWidget(const TSharedRef<FDetailsPanelNode>& Node)
{
	const TSharedRef<SInlineEditableTextBlock> NameEdit = SNew(SInlineEditableTextBlock)
		.Text(FText::FromName(SVerseDetailsPanelPrivate::GetMemberName(*Node)))
		.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		.OnVerifyTextChanged(this, &SVerseDetailsPanel::OnVerifyMemberName, Node)
		.OnTextCommitted(this, &SVerseDetailsPanel::OnMemberNameCommitted, Node)
		// The tree selects nothing, so without this a click would never start the edit.
		.IsSelected_Lambda([]() { return true; });

	// A member that was just added opens with its name ready to type over, but only once the widget exists:
	// entering edit mode before the row has been laid out does nothing.
	if (bFocusEditingName && IsRowEditing(Node))
	{
		bFocusEditingName = false;
		PendingNameEdit = NameEdit;
		RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateSP(this, &SVerseDetailsPanel::FocusPendingNameEdit));
	}

	return NameEdit;
}

bool SVerseDetailsPanel::OnVerifyMemberName(
	const FText& NewText,
	FText& OutErrorMessage,
	TSharedRef<FDetailsPanelNode> Node) const
{
	// The same two refusals a rename logs, answered here instead so the box reports them.
	const FString NewName = NewText.ToString();
	if (!UE::Core::FVersePath::IsValidIdent(*NewName, &OutErrorMessage))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	if (!Scope.IsValid())
	{
		return false;
	}

	const FName NewFName(*NewName);
	if (NewFName != SVerseDetailsPanelPrivate::GetMemberName(*Node) && Scope->IsNameDeclared(NewFName))
	{
		OutErrorMessage = FText::Format(
			LOCTEXT("FieldNameAlreadyUsed", "{0} is already declared. Please choose a unique name."), NewText);
		return false;
	}

	return true;
}

void SVerseDetailsPanel::OnMemberNameCommitted(
	const FText& NewText,
	ETextCommit::Type CommitType,
	TSharedRef<FDetailsPanelNode> Node)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	if (!Scope.IsValid())
	{
		return;
	}

	const FName MemberName = SVerseDetailsPanelPrivate::GetMemberName(*Node);
	const FName NewName(*NewText.ToString());
	const bool bIsFunction = Node->GetKind() == EDetailsPanelNodeKind::Function;

	const FVerseEditScope Transaction(
		VersePath,
		bIsFunction
			? LOCTEXT("RenameFunctionTransaction", "Rename Verse Function")
			: LOCTEXT("RenameFieldTransaction", "Rename Verse Field"));

	bool bRenamed = false;
	if (bIsFunction)
	{
		const TSharedPtr<const FVerseCodeModelFunction> Function = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node)->ResolveFunction();
		bRenamed = Function.IsValid() && Scope->RenameFunction(*Function, NewName);
	}
	else
	{
		bRenamed = Scope->RenameField(MemberName, NewName).bOk;
	}

	if (bRenamed)
	{
		// The rows carry the names they were built with, so the tree no longer describes the class.
		Refresh();
	}
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeTypeWidget(const TSharedRef<FDetailsPanelFieldNode>& Node)
{
	// The value carries the type its declaration gives it, so a member of another field's value has one too.
	const TSharedPtr<const FVerseCodeModelValue> Value = Node->ResolveValue();
	const FString TypeText = Value.IsValid() ? Value->GetDeclaredType().ToDisplayText() : FString();

	if (TypeText.IsEmpty())
	{
		return SNullWidget::NullWidget;
	}

	TSharedRef<SWidget> Label = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeVerseTypeSwatch(*Value)
		]

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TypeText))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		];

	// Only a field this class declares itself can be retyped: a member of a value is declared by the class it
	// belongs to, and an override has to keep the type it shadows.
	if (!IsRowEditable(Node) || !Node->IsRootField() || Node->IsInherited())
	{
		return Label;
	}

	return SNew(SBox)
		[
			SNew(SComboButton)
			.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
			.ContentPadding(FMargin(2.0f, 0.0f))
			.OnGetMenuContent(this, &SVerseDetailsPanel::MakeChangeTypeMenu, Node)
			.ButtonContent()
			[
				Label
			]
		];
}

TSharedPtr<const FVerseCodeModelMember> SVerseDetailsPanel::ResolveMember(const TSharedRef<FDetailsPanelNode>& Node) const
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	if (!Scope.IsValid())
	{
		return nullptr;
	}

	switch (Node->GetKind())
	{
	case EDetailsPanelNodeKind::Field:
	{
		// A member of another field's value has no declaration of its own here: the class that declares the
		// type it belongs to is what states who can reach it.
		const TSharedRef<FDetailsPanelFieldNode> FieldNode = StaticCastSharedRef<FDetailsPanelFieldNode>(Node);
		return FieldNode->IsRootField() ? Scope->GetField(FieldNode->GetName()).Pin() : nullptr;
	}

	case EDetailsPanelNodeKind::Function:
	{
		const TSharedRef<FDetailsPanelFunctionNode> FunctionNode = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node);
		return Scope->GetFunction(FunctionNode->GetName(), FunctionNode->GetSignature()).Pin();
	}

	default:
		return nullptr;
	}
}

TSharedPtr<FVerseCodeModelMember> SVerseDetailsPanel::ResolveMutableMember(const TSharedRef<FDetailsPanelNode>& Node)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	if (!Scope.IsValid())
	{
		return nullptr;
	}

	switch (Node->GetKind())
	{
	case EDetailsPanelNodeKind::Field:
	{
		const TSharedRef<FDetailsPanelFieldNode> FieldNode = StaticCastSharedRef<FDetailsPanelFieldNode>(Node);
		return FieldNode->IsRootField() ? Scope->GetMutableField(FieldNode->GetName()).Pin() : nullptr;
	}

	case EDetailsPanelNodeKind::Function:
	{
		const TSharedRef<FDetailsPanelFunctionNode> FunctionNode = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node);
		return Scope->GetMutableFunction(FunctionNode->GetName(), FunctionNode->GetSignature()).Pin();
	}

	default:
		return nullptr;
	}
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAccessMarker(const FVerseCodeModelMember& Member) const
{
	const EVerseCodeModelAccess Access = Member.GetAccess().GetLevel();

	const FText AccessName = FText::FromString(Member.GetAccess().ToText());

	const FText ToolTip = Member.GetAccess().IsExplicit()
		? AccessName
		: FText::Format(LOCTEXT("FieldAccessImplied", "{0}, which the declaration does not state"), AccessName);

	return SNew(SImage)
		.Image(SVerseDetailsPanelPrivate::GetAccessBrush(Access))
		.ColorAndOpacity(SVerseDetailsPanelPrivate::GetAccessColor(Access))
		.DesiredSizeOverride(FVector2D(10.0f, 10.0f))
		.ToolTipText(ToolTip);
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAccessWidget(const TSharedRef<FDetailsPanelNode>& Node)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	const TSharedPtr<const FVerseCodeModelMember> Member = ResolveMember(Node);
	if (!Scope.IsValid() || !Member.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	TSharedRef<SWidget> Label = SNew(STextBlock)
		.Text(FText::FromString(Member->GetAccess().ToText()))
		.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		.OverflowPolicy(ETextOverflowPolicy::Ellipsis);

	// A struct leaves nothing to pick, its fields having to be public, so it reads as a label like an
	// inherited row does rather than as a dropdown of one.
	if (!IsRowEditable(Node)
		|| !Member->IsAccessEditable()
		|| SVerseDetailsPanelPrivate::GetAssignableAccessLevels(*Scope).Num() < 2)
	{
		return Label;
	}

	return SNew(SComboButton)
		.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
		.ContentPadding(FMargin(2.0f, 0.0f))
		.ToolTipText(LOCTEXT("FieldAccessToolTip", "Who can reach this member. Written into its declaration on the next save."))
		.OnGetMenuContent(this, &SVerseDetailsPanel::MakeChangeAccessMenu, Node)
		.ButtonContent()
		[
			Label
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeChangeAccessMenu(TSharedRef<FDetailsPanelNode> Node)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	if (!Scope.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	const TArray<EVerseCodeModelAccess> Choices =
		SVerseDetailsPanelPrivate::GetAssignableAccessLevels(*Scope);

	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.BeginSection(NAME_None, LOCTEXT("FieldAccessMenuHeading", "Access"));

	for (const EVerseCodeModelAccess Choice : Choices)
	{
		MenuBuilder.AddMenuEntry(
			FUIAction(FExecuteAction::CreateSP(this, &SVerseDetailsPanel::ChangeMemberAccess, Node, Choice)),
			SNew(STextBlock)
			.Text(FText::FromString(LexToString(Choice))));
	}

	MenuBuilder.EndSection();

	return MenuBuilder.MakeWidget();
}

void SVerseDetailsPanel::ChangeMemberAccess(
	TSharedRef<FDetailsPanelNode> Node,
	EVerseCodeModelAccess NewAccess)
{
	const TSharedPtr<FVerseCodeModelMember> Member = ResolveMutableMember(Node);

	const FVerseEditScope Transaction(VersePath, LOCTEXT("ChangeAccessTransaction", "Change Verse Member Access"));
	if (Member.IsValid() && Member->SetAccess(NewAccess))
	{
		// The row is built with the level it had, and the modified marker reads the class, so both the
		// dropdown's label and the marker need the row generated again.
		Refresh();
	}
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeStorageWidget(const TSharedRef<FDetailsPanelFieldNode>& Node)
{
	if (!Node->IsRootField())
	{
		return SNullWidget::NullWidget;
	}

	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	const TSharedPtr<const FVerseCodeModelField> Field =
		Scope.IsValid() ? Scope->GetField(Node->GetName()).Pin() : nullptr;
	if (!Field.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	// Null for a module. Its storage is not offered either: the model writes no `var` at the top of a module.
	const FVerseCodeModelClass* const Class = CastNode<FVerseCodeModelClass>(Scope.Get());

	const bool bIsVar = Field->GetStorage() == EVerseCodeModelFieldStorage::Var;
	if (!IsRowEditable(Node)
		|| Field->GetOrigin() != EVerseCodeModelMemberOrigin::Declared
		|| Class == nullptr
		|| Class->GetClassKind() == EVerseCodeModelClassKind::Struct)
	{
		if (!bIsVar)
		{
			return SNullWidget::NullWidget;
		}

		return SNew(STextBlock)
			.Text(LOCTEXT("FieldStorageVar", "var"))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground());
	}

	return SNew(SCheckBox)
		.Style(FAppStyle::Get(), "DetailsView.ChannelToggleButton")
		.ToolTipText(LOCTEXT("FieldStorageToolTip", "Whether the field is a var. Written into its declaration on the next save."))
		.IsChecked(bIsVar ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
		.OnCheckStateChanged(this, &SVerseDetailsPanel::ChangeFieldStorage, Node)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("FieldStorageVar", "var"))
		];
}

void SVerseDetailsPanel::ChangeFieldStorage(ECheckBoxState NewState, TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	const TSharedPtr<FVerseCodeModelField> Field =
		Scope.IsValid() ? Scope->GetMutableField(Node->GetName()).Pin() : nullptr;

	const EVerseCodeModelFieldStorage NewStorage =
		NewState == ECheckBoxState::Checked ? EVerseCodeModelFieldStorage::Var : EVerseCodeModelFieldStorage::Value;

	const FVerseEditScope Transaction(VersePath, LOCTEXT("ChangeStorageTransaction", "Change Verse Field Storage"));
	if (Field.IsValid() && Field->SetStorage(NewStorage))
	{
		Refresh();
	}
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAddFieldMenu()
{
	return SNew(SVerseFieldTypePicker)
		.KeptListing(FieldTypeListing)
		.OwningClassVersePath(VersePath)
		.OnTypeChosen(SVerseFieldTypePicker::FOnTypeChosen::CreateLambda(
			[this](TSharedRef<FVerseCodeModelValue> Value)
			{
				AddFieldOfType(MoveTemp(Value));
			}));
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeChangeTypeMenu(TSharedRef<FDetailsPanelFieldNode> Node)
{
	return SNew(SVerseFieldTypePicker)
		.KeptListing(FieldTypeListing)
		.OwningClassVersePath(VersePath)
		.OnTypeChosen(SVerseFieldTypePicker::FOnTypeChosen::CreateLambda(
			[this, Node](TSharedRef<FVerseCodeModelValue> Value)
			{
				ChangeFieldType(Node, MoveTemp(Value));
			}));
}

void SVerseDetailsPanel::ChangeFieldType(
	TSharedRef<FDetailsPanelFieldNode> Node,
	TSharedRef<FVerseCodeModelValue> NewValue)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	const TSharedPtr<FVerseCodeModelField> Field =
		Scope.IsValid() ? Scope->GetMutableField(Node->GetName()).Pin() : nullptr;

	if (!Field.IsValid())
	{
		return;
	}

	// The picker hands a value either way; a field declared by its type alone takes only the type from it,
	// since changing its value would author the initializer it does not have.
	const FVerseEditScope Transaction(VersePath, LOCTEXT("ChangeTypeTransaction", "Change Verse Field Type"));
	const bool bChanged = Field->GetInitializer() == EVerseCodeModelFieldInitializer::Missing
		? Field->SetType(NewValue->GetDeclaredType())
		: Field->ChangeType(MoveTemp(NewValue));
	if (bChanged)
	{
		// The value widget is chosen by the value's kind, and the rows under a composite no longer address
		// anything, so the tree has to be rebuilt rather than redrawn.
		Refresh();
	}
}

void SVerseDetailsPanel::AddFieldOfType(TSharedRef<FVerseCodeModelValue> InitialValue)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const TSharedPtr<FVerseCodeModelScope> Scope = UE::VerseCodeModelDebugger::FindScope(CodeModel, VersePath);
	if (!Scope.IsValid())
	{
		return;
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("AddFieldTransaction", "Add Verse Field"));
	const FName FieldName = Scope->MakeUniqueFieldName(TEXT("NewField"));
	if (!Scope->AddField(FieldName, MoveTemp(InitialValue)).IsValid())
	{
		return;
	}

	// The rows are built from the field list, so it no longer describes the class.
	Refresh();

	// The new member opens in edit mode with its name ready to be typed over, which is the point of adding
	// from the heading: the auto-generated name is a placeholder, not a decision.
	OpenRowForEditing(FieldName, EDetailsPanelNodeKind::Field);
}

FReply SVerseDetailsPanel::OnAddFunctionClicked()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return FReply::Handled();
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const FVerseEditScope Transaction(VersePath, LOCTEXT("AddFunctionTransaction", "Add Verse Function"));

	// Imported as text because that is the one way the model takes a new function; a taken name gains a suffix.
	const TSharedPtr<FVerseCodeModelScope> Scope = UE::VerseCodeModelDebugger::FindHeldScope(CodeModel, VersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function =
		Scope.IsValid() ? Scope->ImportFunctionVerseText(TEXT("NewFunction<public>():void = {}")).Pin() : nullptr;
	if (!Function.IsValid())
	{
		return FReply::Handled();
	}

	Refresh();

	OpenRowForEditing(Function->GetName(), EDetailsPanelNodeKind::Function);
	return FReply::Handled();
}

void SVerseDetailsPanel::OpenRowForEditing(FName MemberName, EDetailsPanelNodeKind Kind)
{
	if (!RootNode.IsValid())
	{
		return;
	}

	TArray<TSharedRef<FDetailsPanelNode>> Ancestors;
	const TSharedPtr<FDetailsPanelNode> Node =
		SVerseDetailsPanelPrivate::FindMemberNode(RootNode.ToSharedRef(), Kind, MemberName, Ancestors);
	if (!Node.IsValid())
	{
		return;
	}

	// The groups over it start shut, and a row the view does not show cannot take the focus.
	for (const TSharedRef<FDetailsPanelNode>& Ancestor : Ancestors)
	{
		RowsTree->SetItemExpansion(Ancestor, true);
	}

	EditingRow = Node->GetIdentity();
	bFocusEditingName = true;
	RebuildRowWidgets();
}

void SVerseDetailsPanel::PasteOntoRow(TSharedRef<FDetailsPanelFieldNode> Node)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<FVerseCodeModelValue> Value = Node->ResolveMutableValue();
	if (CodeModelSubsystem == nullptr || !Value.IsValid())
	{
		return;
	}

	FString Text;
	FPlatformApplicationMisc::ClipboardPaste(Text);

	const FVerseEditScope Transaction(VersePath, LOCTEXT("PasteValueTransaction", "Paste Verse Value"));
	if (!Value->ImportVerseText(Text))
	{
		FMessageDialog::Open(
			EAppMsgType::Ok,
			FText::Format(
				LOCTEXT("PasteValueFailed", "The clipboard does not hold a value for '{0}'. See the Output Log for details."), FText::FromName(Node->GetName())));
		return;
	}

	// A composite may have changed shape, and the rows under it address its elements by index.
	Refresh();
}

bool SVerseDetailsPanel::CanPasteMember() const
{
	return bIsEditable && RootNode.IsValid();
}

void SVerseDetailsPanel::PasteMember()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || !CanPasteMember())
	{
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	FString Text;
	FPlatformApplicationMisc::ClipboardPaste(Text);

	const FVerseEditScope Transaction(VersePath, LOCTEXT("PasteFieldTransaction", "Paste Verse Member"));

	const TSharedPtr<FVerseCodeModelScope> Scope = UE::VerseCodeModelDebugger::FindHeldScope(CodeModel, VersePath);
	FVerseCodeModelClass* const Class = CastNode<FVerseCodeModelClass>(Scope.Get());
	if (Scope.IsValid() && Scope->CanImportFunctionVerseText(Text))
	{
		const TSharedPtr<FVerseCodeModelFunction> Function = Scope->ImportFunctionVerseText(Text).Pin();
		if (Function.IsValid())
		{
			Refresh();
			OpenRowForEditing(Function->GetName(), EDetailsPanelNodeKind::Function);
			return;
		}
	}

	// One pasted member is a candidate for a new name; a merged class is not.
	const bool bIsClassText = !CodeModel.Text().GetClassNameFromText(Text).IsEmpty();
	const TSharedPtr<FVerseCodeModelField> Field = Scope.IsValid() && !bIsClassText ? Scope->ImportFieldVerseText(Text).Pin() : nullptr;
	if (!Field.IsValid() && !(Class != nullptr && bIsClassText && Class->ImportMembersVerseText(Text)))
	{
		FMessageDialog::Open(
			EAppMsgType::Ok,
			FText::Format(
				LOCTEXT("PasteMemberFailed", "Nothing on the clipboard could be pasted into '{0}'. See the Output Log for details."), VersePath.AsText()));
		return;
	}

	Refresh();

	if (Field.IsValid())
	{
		OpenRowForEditing(Field->GetName(), EDetailsPanelNodeKind::Field);
	}
}

FReply SVerseDetailsPanel::OnRemoveMemberClicked(TSharedRef<FDetailsPanelNode> Node)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
	if (!Scope.IsValid())
	{
		return FReply::Handled();
	}

	// Null for a module, which overrides nothing.
	FVerseCodeModelClass* const Class = CastNode<FVerseCodeModelClass>(Scope.Get());

	const FName MemberName = SVerseDetailsPanelPrivate::GetMemberName(*Node);
	const bool bIsFunction = Node->GetKind() == EDetailsPanelNodeKind::Function;

	const FVerseEditScope Transaction(
		VersePath,
		bIsFunction
			? LOCTEXT("RemoveFunctionTransaction", "Remove Verse Function")
			: LOCTEXT("RemoveFieldTransaction", "Remove Verse Field"));

	// Deleting an override is dropping it, which keeps the declaration around to be kept again: removing it
	// outright and overriding anew would replace the body with a stub on the next save.
	bool bRemoved = false;
	if (bIsFunction)
	{
		const TSharedPtr<const FVerseCodeModelFunction> Function = StaticCastSharedRef<FDetailsPanelFunctionNode>(Node)->ResolveFunction();
		bRemoved = Function.IsValid()
			&& (Class != nullptr && IsOverriddenHere(Node) ? Class->ClearFunctionOverride(*Function).IsValid() : Scope->RemoveFunction(*Function).bOk);
	}
	else
	{
		bRemoved = Scope->RemoveField(MemberName).bOk;
	}

	if (bRemoved)
	{
		Refresh();
	}

	return FReply::Handled();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAmbiguousNameMarker(const TSharedRef<FDetailsPanelNode>& Node) const
{
	if (Node->GetKind() != EDetailsPanelNodeKind::Field
		|| !StaticCastSharedRef<FDetailsPanelFieldNode>(Node)->IsNameAmbiguous())
	{
		return SNullWidget::NullWidget;
	}

	return SNew(SImage)
		.Image(FAppStyle::GetBrush("Icons.Warning"))
		.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentYellow"))
		.DesiredSizeOverride(FVector2D(12.0f, 12.0f))
		.ToolTipText(LOCTEXT("AmbiguousNameToolTip", "Another member of this class has the same name, inherited from a different supertype. Verse refuses an unqualified reference to a name that names two members, and a member is written by name, so neither can be edited here."));
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeModifiedMarker(const TSharedRef<FDetailsPanelNode>& Node) const
{
	return SNew(STextBlock)
		.Text(LOCTEXT("ModifiedMarker", "*"))
		.ToolTipText(LOCTEXT("ModifiedMarkerToolTip", "This row or something under it has been edited since the last Verse build. Saving writes it to the file; compiling is what clears this."))
		.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentOrange"))
		// Hidden rather than Collapsed so appearing does not shift the row.
		.Visibility_Lambda([this, Node]()
		{
			// The class's own row answers for the class, which is the only place a change with no row of
			// its own can show: a removed field, or a declaration still waiting to be written.
			const bool bIsClassRow = RootNode.Get() == &Node.Get();

			const bool bModified = bIsClassRow ? IsClassModified() : Node->IsModified();
			return bModified ? EVisibility::Visible : EVisibility::Hidden;
		});
}

/**
 * Makes the customization for every row of a freshly built tree, depth first.
 *
 * Eager rather than on demand, because the tree view asks a node for its children before it generates
 * that node's row, and whether those children are offered is a customization option - so the answer has
 * to exist before the first row does.
 *
 * One instance per row, kept for as long as the tree lives: the view regenerates a row's widgets
 * whenever it scrolls back into view, and a customization holding row state would lose it. Keeping it
 * also keeps SharedThis delegates bound, since an SP delegate holds only a weak reference.
 */
TSharedRef<SWidget> SVerseDetailsPanel::MakeFieldRow(
	const TSharedRef<FDetailsPanelFieldNode>& Node,
	const FRowCustomization* Customization)
{
	TSharedPtr<IVerseDetailsCustomization> Instance;
	if (Customization != nullptr)
	{
		Instance = Customization->Customization;
	}

	if (Customization != nullptr && Customization->Options.bNameAboveValue)
	{
		return SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					MakeNameWidget(Node)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f, 0.0f, 0.0f)
				[
					IsRowEditing(Node) ? MakeStorageWidget(Node) : SNullWidget::NullWidget
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f, 0.0f, 0.0f)
				[
					IsRowEditing(Node) ? MakeTypeWidget(Node) : SNullWidget::NullWidget
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f, 0.0f, 0.0f)
				[
					IsRowEditing(Node) ? MakeAccessWidget(Node) : SNullWidget::NullWidget
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					MakeCollectionControls(Node)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					MakeOverrideToggle(Node)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					MakeRowControls(Node)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f, 0.0f, 0.0f)
				[
					MakeAmbiguousNameMarker(Node)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f, 0.0f, 0.0f)
				[
					MakeModifiedMarker(Node)
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 2.0f, 0.0f, 0.0f)
			[
				MakeRowValueWidget(Node, Instance)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				IsRowEditing(Node) ? MakeRowFacts(Node) : SNullWidget::NullWidget
			];
	}

	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(SVerseDetailsPanelPrivate::FieldNameColumnWidth)
			[
				MakeNameWidget(Node)
			]
		];

	// The type and the access level are part of editing a member rather than columns of the list, so a row
	// that is not being edited gives their width to the value instead.
	if (IsRowEditing(Node))
	{
		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				MakeStorageWidget(Node)
			];

		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				MakeTypeWidget(Node)
			];

		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				MakeAccessWidget(Node)
			];
	}

	Row->AddSlot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			MakeRowValueWidget(Node, Instance)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeCollectionControls(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeOverrideToggle(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeRowControls(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeAmbiguousNameMarker(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeModifiedMarker(Node)
		];

	if (!IsRowEditing(Node))
	{
		return Row;
	}

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			Row
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			MakeRowFacts(Node)
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAttributeRow(const TSharedRef<FDetailsPanelAttributeNode>& Node)
{
	// One value, as `@name("...")` passes, is edited here, where a field's value is. An archetype's members are edited
	// on the rows under this one, which then shows them summed up; arguments the model does not read are only shown.
	const TSharedPtr<FDetailsPanelFieldNode> ArgumentsNode = Node->GetArgumentsNode();
	const TSharedPtr<const FVerseCodeModelValue> Arguments = ArgumentsNode.IsValid() ? ArgumentsNode->ResolveValue() : nullptr;
	const bool bEditedHere = Arguments.IsValid()
		&& !Arguments->IsA<FVerseCodeModelCompositeValue>()
		&& !Arguments->IsA<FVerseCodeModelUnsupportedValue>();

	TSharedRef<SWidget> ArgumentsWidget = SNullWidget::NullWidget;
	if (bEditedHere)
	{
		ArgumentsWidget = MakeValueWidget(ArgumentsNode.ToSharedRef(), nullptr);
	}
	else
	{
		const TAttribute<FText> ArgumentsText = TAttribute<FText>::CreateLambda([Node]()
		{
			return FText::FromString(Node->MakeArgumentsText());
		});

		ArgumentsWidget = SNew(STextBlock)
			.Text(ArgumentsText)
			.ToolTipText(Node->HasUnsupportedArguments()
				? TAttribute<FText>(LOCTEXT("UnsupportedAttributeArgumentsToolTip", "The code model does not read these arguments, so they cannot be shown or edited here. A save keeps them as the source writes them."))
				: ArgumentsText)
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}

	return SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(SVerseDetailsPanelPrivate::FieldNameColumnWidth)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("@") + Node->GetName()))
				.ToolTipText(FText::FromString(Node->GetClassVersePath().ToString()))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
		]

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			ArgumentsWidget
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeRowControls(Node)
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeModifiedMarker(Node)
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeAddAttributeMenu(FName OwnerFieldName)
{
	return SNew(SVerseDefinitionPicker)
		.OnGatherEntries(SVerseDefinitionPicker::FOnGatherEntries::CreateSP(this, &SVerseDetailsPanel::GatherAttributeCandidates, OwnerFieldName))
		.OnCheckTypedPath(SVerseDefinitionPicker::FOnCheckTypedPath::CreateSP(this, &SVerseDetailsPanel::CheckAttributeCandidate, OwnerFieldName))
		.OnDefinitionChosen(SVerseDefinitionPicker::FOnDefinitionChosen::CreateSP(this, &SVerseDetailsPanel::OnAttributeChosen, OwnerFieldName));
}

void SVerseDetailsPanel::GatherAttributeCandidates(bool bShowAllPaths, TArray<FVerseDefinitionPickerEntry>& OutEntries, FName OwnerFieldName) const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	// bShowAllPaths is not applied: attribute classes can only be declared under an Epic Verse path, never this
	// project's, so a project-only list would always be empty.
	TArray<UE::Core::FVersePath> CandidateVersePaths;
	if (OwnerFieldName.IsNone())
	{
		CodeModelSubsystem->GetCodeModel().Query().GatherAttributeCandidates(VersePath, CandidateVersePaths);
	}
	else
	{
		CodeModelSubsystem->GetCodeModel().Query().GatherMemberAttributeCandidates(VersePath, EVerseCodeModelNodeKind::Field, CandidateVersePaths);
	}

	TArray<FVerseDefinitionPickerEntry> Candidates;
	for (const UE::Core::FVersePath& CandidateVersePath : CandidateVersePaths)
	{
		FVerseDefinitionPickerEntry& Entry = Candidates.AddDefaulted_GetRef();
		Entry.VersePath = CandidateVersePath;
		Entry.Label = GetVersePathLeaf(CandidateVersePath);
		Entry.Detail = GetVersePathParent(CandidateVersePath).ToString();
		Entry.DisabledReason = CheckAttributeCandidate(CandidateVersePath, OwnerFieldName);
	}

	Candidates.Sort([](const FVerseDefinitionPickerEntry& Left, const FVerseDefinitionPickerEntry& Right)
	{
		return Left.Label == Right.Label ? Left.Detail < Right.Detail : Left.Label < Right.Label;
	});
	OutEntries.Append(MoveTemp(Candidates));
}

FText SVerseDetailsPanel::CheckAttributeCandidate(const UE::Core::FVersePath& AttributeClassVersePath, FName OwnerFieldName) const
{
	if (!OwnerFieldName.IsNone())
	{
		const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
		const TSharedPtr<const FVerseCodeModelField> Field = Scope.IsValid() ? Scope->GetField(OwnerFieldName).Pin() : nullptr;
		if (!Field.IsValid())
		{
			return LOCTEXT("AttributeNoField", "The field is no longer in the code model.");
		}

		const FVerseCodeModelResult CanAdd = Field->CanAddAttribute(AttributeClassVersePath);
		if (CanAdd)
		{
			return FText::GetEmpty();
		}

		return CanAdd.Reason.IsEmpty() ? LOCTEXT("FieldAttributeRefused", "This attribute cannot be put on this field.") : CanAdd.Reason;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = ResolveClass();
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (!Class.IsValid() || CodeModelSubsystem == nullptr)
	{
		return LOCTEXT("AttributeNoClass", "The class is no longer in the code model.");
	}

	if (Class->CanAddAttribute(AttributeClassVersePath))
	{
		return FText::GetEmpty();
	}

	const bool bAlreadyCarried = Class->GetAttributes().ContainsByPredicate([&AttributeClassVersePath](const FVerseCodeModelAttribute& Attribute)
	{
		return Attribute.ClassVersePath == AttributeClassVersePath;
	});
	if (bAlreadyCarried)
	{
		return LOCTEXT("AttributeAlreadyCarried", "The class already carries this attribute.");
	}

	const FVerseCodeModelAccessCheck Check = CodeModelSubsystem->GetCodeModel().Validation().CanApplyAttribute(VersePath, AttributeClassVersePath);
	return Check.Reason.IsEmpty()
		? LOCTEXT("AttributeRefused", "This attribute cannot be put on this class.")
		: FText::FromString(Check.Reason);
}

void SVerseDetailsPanel::OnAttributeChosen(const UE::Core::FVersePath& AttributeClassVersePath, FName OwnerFieldName)
{
	const TSharedPtr<FVerseCodeModelClass> Class = OwnerFieldName.IsNone() ? ResolveClass() : nullptr;
	const TSharedPtr<FVerseCodeModelScope> Scope = OwnerFieldName.IsNone() ? nullptr : ResolveScope();
	const TSharedPtr<FVerseCodeModelField> Field = Scope.IsValid() ? Scope->GetMutableField(OwnerFieldName).Pin() : nullptr;
	if (!Class.IsValid() && !Field.IsValid())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' was not added: nothing in '%ls' to put it on (field '%ls').", *AttributeClassVersePath, *VersePath, *OwnerFieldName.ToString());
		return;
	}

	// With its arguments at their defaults, `@name{}`, when it has any the panel can edit: a bare `@name` holds no
	// arguments, and the model cannot give it some afterwards. Bare otherwise, which is also what puts back an
	// attribute the source writes, arguments included: the model refuses arguments made apart from those.
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<FVerseCodeModelValue> Arguments =
		CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().MakeValueForClass(AttributeClassVersePath) : nullptr;
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Arguments);

	bool bHasEditableArgument = false;
	for (int32 Index = 0; Archetype.IsValid() && Index < Archetype->GetElementNum(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelValue> Member = Archetype->GetElementValue(Index).Pin();
		bHasEditableArgument |= Member.IsValid() && !Member->IsA<FVerseCodeModelUnsupportedValue>();
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("AddAttributeTransaction", "Add Verse Attribute"));
	if (Field.IsValid())
	{
		const bool bFieldAddedWithArguments = bHasEditableArgument && Field->AddAttribute(AttributeClassVersePath, Arguments.ToSharedRef()).IsValid();
		if (const FVerseCodeModelResult Added = bFieldAddedWithArguments ? FVerseCodeModelResult::Ok() : Field->AddAttribute(AttributeClassVersePath); !Added)
		{
			UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' was not added to '%ls': %ls", *AttributeClassVersePath, *Field->GetVersePath(), *Added.Reason.ToString());
			return;
		}

		Refresh();
		return;
	}

	const bool bAddedWithArguments = bHasEditableArgument && Class->AddAttribute(AttributeClassVersePath, Arguments.ToSharedRef()).IsValid();
	if (const FVerseCodeModelResult Added = bAddedWithArguments ? FVerseCodeModelResult::Ok() : Class->AddAttribute(AttributeClassVersePath); !Added)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' was not added to '%ls': %ls", *AttributeClassVersePath, *VersePath, *Added.Reason.ToString());
		return;
	}

	Refresh();
}

FReply SVerseDetailsPanel::OnRemoveAttributeClicked(UE::Core::FVersePath AttributeClassVersePath, FName OwnerFieldName)
{
	if (!OwnerFieldName.IsNone())
	{
		const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope();
		const TSharedPtr<FVerseCodeModelField> Field = Scope.IsValid() ? Scope->GetMutableField(OwnerFieldName).Pin() : nullptr;
		if (!Field.IsValid())
		{
			return FReply::Handled();
		}

		const FVerseEditScope FieldTransaction(VersePath, LOCTEXT("RemoveFieldAttributeTransaction", "Remove Verse Attribute"));
		if (const FVerseCodeModelResult Removed = Field->RemoveAttribute(AttributeClassVersePath); !Removed)
		{
			UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' was not taken off '%ls': %ls", *AttributeClassVersePath, *Field->GetVersePath(), *Removed.Reason.ToString());
			return FReply::Handled();
		}

		Refresh();
		return FReply::Handled();
	}

	const TSharedPtr<FVerseCodeModelClass> Class = ResolveClass();
	if (!Class.IsValid())
	{
		return FReply::Handled();
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("RemoveAttributeTransaction", "Remove Verse Attribute"));
	if (const FVerseCodeModelResult Removed = Class->RemoveAttribute(AttributeClassVersePath); !Removed)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' was not taken off '%ls': %ls", *AttributeClassVersePath, *VersePath, *Removed.Reason.ToString());
		return FReply::Handled();
	}

	Refresh();
	return FReply::Handled();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeFunctionRow(const TSharedRef<FDetailsPanelFunctionNode>& Node)
{
	const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();

	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(SVerseDetailsPanelPrivate::FieldNameColumnWidth)
			[
				MakeNameWidget(Node)
			]
		];

	if (IsRowEditing(Node))
	{
		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				MakeAccessWidget(Node)
			];
	}

	// The signature stands where a field's value does; the whole declaration, body included, is a hover away.
	Row->AddSlot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Function.IsValid() ? SVerseDetailsPanelPrivate::MakeSignatureText(*Function) : FString()))
			.ToolTipText(FText::FromString(Function.IsValid() ? Function->GetDeclarationText() : FString()))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeOverrideToggle(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeRowControls(Node)
		];

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeModifiedMarker(Node)
		];

	if (!IsRowEditing(Node))
	{
		return Row;
	}

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			Row
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			MakeFunctionFacts(Node)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			MakeFunctionTextEditor(Node)
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeFunctionTextEditor(const TSharedRef<FDetailsPanelFunctionNode>& Node)
{
	// A signature alone, or a native, has no body to edit.
	const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();
	if (!Function.IsValid() || Function->GetImplementation() != EVerseCodeModelFunctionImplementation::Declared)
	{
		return SNullWidget::NullWidget;
	}

	const FString RowIdentity = Node->GetIdentity();
	const FString* Draft = FunctionTextDrafts.Find(RowIdentity);
	const bool bIsRowEditable = IsRowEditable(StaticCastSharedRef<FDetailsPanelNode>(Node));

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 4.0f, 0.0f, 0.0f)
		[
			SNew(SBox)
			.MaxDesiredHeight(280.0f)
			[
				SNew(SMultiLineEditableTextBox)
				.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
				.Text(FText::FromString(Draft != nullptr ? *Draft : Function->GetBodyText()))
				.IsReadOnly(!bIsRowEditable)
				.AutoWrapText(false)
				.ToolTipText(bIsRowEditable
					? LOCTEXT("FunctionTextToolTip", "The body alone; the signature is edited in the row above. Apply hands it to the model; Save writes the file.")
					: LOCTEXT("FunctionTextReadOnlyToolTip", "Declared by a supertype: edit it there, or override it here first."))
				.OnTextChanged(this, &SVerseDetailsPanel::OnFunctionTextChanged, RowIdentity)
			]
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(FunctionTextError)
			.ColorAndOpacity(FStyleColors::Error)
			.AutoWrapText(true)
			.Visibility(FunctionTextError.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SNew(SHorizontalBox)
			.Visibility(bIsRowEditable ? EVisibility::Visible : EVisibility::Collapsed)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SNew(SButton)
				.Text(LOCTEXT("ApplyFunctionText", "Apply"))
				.ToolTipText(LOCTEXT("ApplyFunctionTextToolTip", "Replace the function's body in the model with this text. The file is written on Save."))
				.IsEnabled(this, &SVerseDetailsPanel::IsFunctionTextDirty, Node)
				.OnClicked(this, &SVerseDetailsPanel::OnApplyFunctionTextClicked, Node)
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("RevertFunctionText", "Revert"))
				.ToolTipText(LOCTEXT("RevertFunctionTextToolTip", "Put the model's text back in the box."))
				.IsEnabled(this, &SVerseDetailsPanel::IsFunctionTextDirty, Node)
				.OnClicked(this, &SVerseDetailsPanel::OnRevertFunctionTextClicked, Node)
			]
		];
}

void SVerseDetailsPanel::OnFunctionTextChanged(const FText& NewText, FString RowIdentity)
{
	FunctionTextDrafts.Add(MoveTemp(RowIdentity), NewText.ToString());
	FunctionTextError = FText::GetEmpty();
}

bool SVerseDetailsPanel::IsFunctionTextDirty(TSharedRef<FDetailsPanelFunctionNode> Node) const
{
	const FString* Draft = FunctionTextDrafts.Find(Node->GetIdentity());
	const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();
	return Draft != nullptr && Function.IsValid() && *Draft != Function->GetBodyText();
}

FReply SVerseDetailsPanel::OnApplyFunctionTextClicked(TSharedRef<FDetailsPanelFunctionNode> Node)
{
	const FString RowIdentity = Node->GetIdentity();
	const FString* Draft = FunctionTextDrafts.Find(RowIdentity);
	const TSharedPtr<FVerseCodeModelMember> Member = ResolveMutableMember(Node);
	if (Draft == nullptr || !Member.IsValid() || Member->GetNodeKind() != EVerseCodeModelNodeKind::Function)
	{
		return FReply::Handled();
	}

	FVerseEditScope Transaction(VersePath, LOCTEXT("EditFunctionTextTransaction", "Edit Verse Function"));
	if (!StaticCastSharedPtr<FVerseCodeModelFunction>(Member)->SetBodyText(*Draft))
	{
		Transaction.Fail(FText::GetEmpty());
		FunctionTextError = LOCTEXT("FunctionTextRefused",
			"Not applied: the text has to parse as Verse statements. The Output Log says what did not.");
		RebuildRowWidgets();
		return FReply::Handled();
	}

	FunctionTextDrafts.Remove(RowIdentity);
	FunctionTextError = FText::GetEmpty();
	Refresh();
	return FReply::Handled();
}

FReply SVerseDetailsPanel::OnRevertFunctionTextClicked(TSharedRef<FDetailsPanelFunctionNode> Node)
{
	FunctionTextDrafts.Remove(Node->GetIdentity());
	FunctionTextError = FText::GetEmpty();
	RebuildRowWidgets();
	return FReply::Handled();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeExpressionRow(const TSharedRef<FDetailsPanelExpressionNode>& Node)
{
	const FVerseCodeModelExpr* Expr = Node->ResolveExpr();

	TSharedPtr<SWidget> ValueContent = MakeLiteralValueWidget(Node);
	if (ValueContent.IsValid())
	{
		ValueContent = SNew(SBox)
			.HAlign(HAlign_Left)
			.MinDesiredWidth(120.0f)
			.ToolTipText(FText::FromString(SVerseDetailsPanelPrivate::MakeExpressionToolTipText(*Node, Expr)))
			[
				ValueContent.ToSharedRef()
			];
	}
	else
	{
		ValueContent = SNew(STextBlock)
			.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
			.Text(FText::FromString(Expr != nullptr
				? SVerseDetailsPanelPrivate::GetFirstLine(Expr->ToVerseText())
				: LOCTEXT("ExpressionUnresolved", "<unresolved>").ToString()))
			.ToolTipText(FText::FromString(SVerseDetailsPanelPrivate::MakeExpressionToolTipText(*Node, Expr)))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}

	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(SVerseDetailsPanelPrivate::FieldNameColumnWidth)
			[
				SNew(STextBlock)
				.Text(FText::FromString(FString::Printf(TEXT("%s  %s"), *Node->GetStepLabel(), LexToString(Node->GetExprKind()))))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
		]

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			ValueContent.ToSharedRef()
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			MakeRowControls(Node)
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeModifiedMarker(Node)
		];

	if (!IsRowEditing(Node))
	{
		return Row;
	}

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			Row
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			MakeExpressionTextEditor(Node)
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeExpressionActionsMenu(TSharedRef<FDetailsPanelExpressionNode> Node)
{
	FMenuBuilder MenuBuilder(true, nullptr);
	AddExpressionMenuEntries(MenuBuilder, Node);
	return MenuBuilder.MakeWidget();
}

void SVerseDetailsPanel::AddExpressionMenuEntries(FMenuBuilder& MenuBuilder, const TSharedRef<FDetailsPanelExpressionNode>& Node)
{
	const FVerseCodeModelExpr* Expr = Node->ResolveExpr();

	SVerseDetailsPanelPrivate::AddCopyEntry(
		MenuBuilder,
		LOCTEXT("CopyExpression", "Copy"),
		LOCTEXT("CopyExpressionToolTip", "Copy this expression as Verse source, as a save would write it."),
		Expr != nullptr ? Expr->ToVerseText() : FString());

	if (Expr == nullptr || !IsRowEditable(Node))
	{
		return;
	}

	const auto AddEditEntry = [this, &MenuBuilder, &Node](const FText& Label, const FText& ToolTip, EVerseDetailsExpressionEditMode Mode)
	{
		MenuBuilder.AddMenuEntry(
			Label,
			ToolTip,
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &SVerseDetailsPanel::OpenExpressionEditor, Node, Mode)));
	};

	AddEditEntry(
		LOCTEXT("EditExpressionText", "Edit as Text"),
		LOCTEXT("EditExpressionTextToolTip", "Replace this expression with Verse text typed under the row."),
		EVerseDetailsExpressionEditMode::Replace);

	const bool bIsIdentifier = Node->GetExprKind() == FVerseCodeModelIdentifierExpr::StaticKind;
	if (bIsIdentifier || Node->GetExprKind() == FVerseCodeModelArchetypeExpr::StaticKind)
	{
		MenuBuilder.AddSubMenu(
			LOCTEXT("PickDefinition", "Pick Definition"),
			bIsIdentifier
				? LOCTEXT("PickIdentifierToolTip", "Name another definition here, spelled the way this function's body reaches it.")
				: LOCTEXT("PickArchetypeToolTip", "Instantiate another class or struct here, spelled the way this function's body reaches it. The arguments are kept."),
			FNewMenuDelegate::CreateSPLambda(this, [this, Node](FMenuBuilder& SubMenuBuilder)
			{
				SubMenuBuilder.AddWidget(MakePickDefinitionMenu(Node), FText::GetEmpty(), /*bNoIndent*/ true);
			}));
	}

	// The list edits sit on the child, which is what the user points at; its parent only appends.
	const int32 Index = Node->GetIndexInParent();
	const int32 SiblingNum = Index != INDEX_NONE ? SVerseDetailsPanelPrivate::GetListChildNum(Node->ResolveParentExpr()) : INDEX_NONE;
	if (SiblingNum != INDEX_NONE)
	{
		AddEditEntry(
			LOCTEXT("InsertExpressionBefore", "Insert Before"),
			LOCTEXT("InsertExpressionBeforeToolTip", "Put Verse text typed under the row before this one in its block or array."),
			EVerseDetailsExpressionEditMode::InsertBefore);

		AddEditEntry(
			LOCTEXT("InsertExpressionAfter", "Insert After"),
			LOCTEXT("InsertExpressionAfterToolTip", "Put Verse text typed under the row after this one in its block or array."),
			EVerseDetailsExpressionEditMode::InsertAfter);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("MoveExpressionUp", "Move Up"),
			LOCTEXT("MoveExpressionUpToolTip", "Swap this one with the one before it."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &SVerseDetailsPanel::MoveExpression, Node, -1),
				FCanExecuteAction::CreateLambda([Index]() { return Index > 0; })));

		MenuBuilder.AddMenuEntry(
			LOCTEXT("MoveExpressionDown", "Move Down"),
			LOCTEXT("MoveExpressionDownToolTip", "Swap this one with the one after it."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &SVerseDetailsPanel::MoveExpression, Node, 1),
				FCanExecuteAction::CreateLambda([Index, SiblingNum]() { return Index < SiblingNum - 1; })));

		MenuBuilder.AddMenuEntry(
			LOCTEXT("RemoveExpression", "Remove"),
			LOCTEXT("RemoveExpressionToolTip", "Take this one out of its block or array."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &SVerseDetailsPanel::RemoveExpression, Node)));
	}

	if (SVerseDetailsPanelPrivate::GetListChildNum(Expr) != INDEX_NONE)
	{
		AddEditEntry(
			LOCTEXT("AppendExpression", "Append"),
			LOCTEXT("AppendExpressionToolTip", "Put Verse text typed under the row last in this block or array."),
			EVerseDetailsExpressionEditMode::Append);
	}
}

TSharedPtr<SWidget> SVerseDetailsPanel::MakeLiteralValueWidget(const TSharedRef<FDetailsPanelExpressionNode>& Node)
{
	using namespace SVerseDetailsPanelPrivate;

	const FVerseCodeModelLiteralExpr* Literal = CastNode<FVerseCodeModelLiteralExpr>(Node->ResolveExpr());
	const TSharedPtr<const FVerseCodeModelValue> Value = Literal != nullptr ? Literal->GetValue().Pin() : nullptr;
	if (!Value.IsValid())
	{
		return nullptr;
	}

	const bool bIsRowEditable = IsRowEditable(Node);

	// Each commit compares first: an unchanged one would still record an undo step that undoes nothing.
	if (Value->IsA<FVerseCodeModelLogicValue>())
	{
		return SNew(SCheckBox)
			.IsEnabled(bIsRowEditable)
			.IsChecked_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelLogicValue> Logic = ResolveLiteralValueAs<FVerseCodeModelLogicValue>(Node);
				if (!Logic.IsValid())
				{
					return ECheckBoxState::Undetermined;
				}

				return Logic->GetValue() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
			})
			.OnCheckStateChanged_Lambda([this, Node](ECheckBoxState NewState)
			{
				const bool bNewValue = NewState == ECheckBoxState::Checked;
				const TSharedPtr<const FVerseCodeModelLogicValue> Logic = ResolveLiteralValueAs<FVerseCodeModelLogicValue>(Node);
				if (Logic.IsValid() && Logic->GetValue() != bNewValue)
				{
					EditLiteralValue(Node, [bNewValue](FVerseCodeModelValue& Edited) { return SetLiteralValue<FVerseCodeModelLogicValue>(Edited, bNewValue); });
				}
			});
	}

	if (Value->IsA<FVerseCodeModelIntValue>())
	{
		return SNew(SNumericEntryBox<int64>)
			.IsEnabled(bIsRowEditable)
			.AllowSpin(false)
			.Value_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelIntValue> Int = ResolveLiteralValueAs<FVerseCodeModelIntValue>(Node);
				return Int.IsValid() ? TOptional<int64>(Int->GetValue()) : TOptional<int64>();
			})
			.OnValueCommitted_Lambda([this, Node](int64 NewValue, ETextCommit::Type)
			{
				const TSharedPtr<const FVerseCodeModelIntValue> Int = ResolveLiteralValueAs<FVerseCodeModelIntValue>(Node);
				if (Int.IsValid() && Int->GetValue() != NewValue)
				{
					EditLiteralValue(Node, [NewValue](FVerseCodeModelValue& Edited) { return SetLiteralValue<FVerseCodeModelIntValue>(Edited, NewValue); });
				}
			});
	}

	if (Value->IsA<FVerseCodeModelFloatValue>())
	{
		return SNew(SNumericEntryBox<double>)
			.IsEnabled(bIsRowEditable)
			.AllowSpin(false)
			.Value_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelFloatValue> Float = ResolveLiteralValueAs<FVerseCodeModelFloatValue>(Node);
				return Float.IsValid() ? TOptional<double>(Float->GetValue()) : TOptional<double>();
			})
			.OnValueCommitted_Lambda([this, Node](double NewValue, ETextCommit::Type)
			{
				const TSharedPtr<const FVerseCodeModelFloatValue> Float = ResolveLiteralValueAs<FVerseCodeModelFloatValue>(Node);
				if (Float.IsValid() && Float->GetValue() != NewValue)
				{
					EditLiteralValue(Node, [NewValue](FVerseCodeModelValue& Edited) { return SetLiteralValue<FVerseCodeModelFloatValue>(Edited, NewValue); });
				}
			});
	}

	if (Value->IsA<FVerseCodeModelStringValue>())
	{
		return SNew(SEditableTextBox)
			.IsEnabled(bIsRowEditable)
			// The literal writes the string between quotes exactly as held.
			.HintText(LOCTEXT("StringLiteralHint", "Escapes such as \\\" are typed as written"))
			.Text_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelStringValue> String = ResolveLiteralValueAs<FVerseCodeModelStringValue>(Node);
				return String.IsValid() ? FText::FromString(String->GetValue()) : FText::GetEmpty();
			})
			.OnTextCommitted_Lambda([this, Node](const FText& NewText, ETextCommit::Type)
			{
				const FString NewValue = NewText.ToString();
				const TSharedPtr<const FVerseCodeModelStringValue> String = ResolveLiteralValueAs<FVerseCodeModelStringValue>(Node);
				if (String.IsValid() && String->GetValue() != NewValue)
				{
					EditLiteralValue(Node, [&NewValue](FVerseCodeModelValue& Edited) { return SetLiteralValue<FVerseCodeModelStringValue>(Edited, NewValue); });
				}
			});
	}

	return nullptr;
}

void SVerseDetailsPanel::EditLiteralValue(TSharedRef<FDetailsPanelExpressionNode> Node, TFunctionRef<bool(FVerseCodeModelValue&)> Edit)
{
	FVerseCodeModelLiteralExpr* Literal = CastNode<FVerseCodeModelLiteralExpr>(Node->ResolveMutableExpr());
	const TSharedPtr<FVerseCodeModelValue> Value = Literal != nullptr ? Literal->GetMutableValue().Pin() : nullptr;
	if (!Value.IsValid())
	{
		return;
	}

	FVerseEditScope Transaction(VersePath, LOCTEXT("EditLiteralTransaction", "Edit Verse Literal"));
	if (!Edit(*Value))
	{
		Transaction.Fail(FText::GetEmpty());
		FMessageDialog::Open(
			EAppMsgType::Ok,
			LOCTEXT("EditLiteralRefused", "The value was not applied: it has no Verse spelling, or the body no longer parsed with it. See the Output Log for details."));
		return;
	}

	DropDraftsUnder(Node->GetFunctionIdentity());
	Refresh();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakePickDefinitionMenu(TSharedRef<FDetailsPanelExpressionNode> Node)
{
	// Only a class or a struct is constructed; an identifier can name an interface as a type as well.
	const bool bIsIdentifier = Node->GetExprKind() == FVerseCodeModelIdentifierExpr::StaticKind;
	const EVerseCodeModelListingKinds ListedKinds = bIsIdentifier
		? EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Struct | EVerseCodeModelListingKinds::Interface
		: EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Struct;

	return SNew(SVerseDefinitionPicker)
		.OnGatherEntries(SVerseDefinitionPicker::FOnGatherEntries::CreateSP(this, &SVerseDetailsPanel::GatherDefinitionCandidates, Node))
		.ListedKinds(ListedKinds)
		.ListedHeading(bIsIdentifier ? LOCTEXT("TypesHeading", "Types") : LOCTEXT("ConstructibleHeading", "Classes and structs"))
		.ProjectRootVersePaths_Static(&VerseCodeModelDebugger::GetProjectRootVersePaths)
		.OnCheckListedPath(SVerseDefinitionPicker::FOnCheckListedPath::CreateSP(this, &SVerseDetailsPanel::CheckDefinitionCandidate, Node))
		.OnCheckTypedPath(SVerseDefinitionPicker::FOnCheckTypedPath::CreateSPLambda(this, [this, Node](const UE::Core::FVersePath& TypedVersePath)
		{
			// HasVersePath answers for classes only: a member is found in the program, or, before a build, on its class.
			UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
			if (CodeModelSubsystem != nullptr)
			{
				const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();
				const TSharedPtr<FVerseCodeModelClass> Owner = CodeModel.FindClass(GetVersePathParent(TypedVersePath)).Pin();
				const bool bKnown = CodeModel.Program().HasVersePath(TypedVersePath)
					|| CodeModel.Query().HasVersePath(TypedVersePath)
					|| (Owner.IsValid() && Owner->IsNameDeclared(FName(*GetVersePathLeaf(TypedVersePath))));
				if (!bKnown)
				{
					return LOCTEXT("PickUnknownPath", "Nothing the code model knows is at this path.");
				}
			}

			return CheckDefinitionCandidate(TypedVersePath, Node);
		}))
		.OnDefinitionChosen(SVerseDefinitionPicker::FOnDefinitionChosen::CreateSP(this, &SVerseDetailsPanel::OnDefinitionPicked, Node));
}

void SVerseDetailsPanel::GatherDefinitionCandidates(
	bool bShowAllPaths,
	TArray<FVerseDefinitionPickerEntry>& OutEntries,
	TSharedRef<FDetailsPanelExpressionNode> Node) const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();
	if (CodeModelSubsystem == nullptr || !Function.IsValid())
	{
		return;
	}

	const bool bIsIdentifier = Node->GetExprKind() == FVerseCodeModelIdentifierExpr::StaticKind;

	const auto AddHeading = [&OutEntries](const FText& Heading)
	{
		FVerseDefinitionPickerEntry Entry;
		Entry.Label = Heading.ToString();
		OutEntries.Add(MoveTemp(Entry));
	};

	const auto ByName = [](const FVerseDefinitionPickerEntry& Left, const FVerseDefinitionPickerEntry& Right)
	{
		return Left.Label == Right.Label ? Left.Detail < Right.Detail : Left.Label < Right.Label;
	};

	if (bIsIdentifier)
	{
		// Overloads share a Verse path: one row each.
		TArray<FVerseDefinitionPickerEntry> Members;
		TSet<FString> Seen;
		const auto AddMember = [this, &Members, &Seen, &Node](const FVerseCodeModelMember& Member, const FText& KindText)
		{
			const UE::Core::FVersePath& MemberVersePath = Member.GetVersePath();
			bool bAlreadySeen = false;
			Seen.Add(MemberVersePath.ToString(), &bAlreadySeen);
			if (bAlreadySeen)
			{
				return;
			}

			FVerseDefinitionPickerEntry Entry;
			Entry.VersePath = MemberVersePath;
			Entry.Label = Member.GetName().ToString();
			Entry.Detail = FString::Printf(TEXT("%s of %s"), *KindText.ToString(), *GetVersePathLeaf(GetVersePathParent(MemberVersePath)));
			Entry.DisabledReason = CheckDefinitionCandidate(MemberVersePath, Node);
			Members.Add(MoveTemp(Entry));
		};

		if (const TSharedPtr<FVerseCodeModelScope> Scope = ResolveScope())
		{
			for (const TSharedRef<const FVerseCodeModelField>& Field : Scope->GetFields(EVerseCodeModelFieldFilter::All))
			{
				AddMember(*Field, LOCTEXT("FieldKind", "field"));
			}

			for (const TSharedRef<const FVerseCodeModelFunction>& Member : Scope->GetFunctions(EVerseCodeModelFieldFilter::All))
			{
				AddMember(*Member, LOCTEXT("FunctionKind", "function"));
			}
		}

		Members.Sort(ByName);
		if (!Members.IsEmpty())
		{
			AddHeading(LOCTEXT("MembersHeading", "Members"));
			OutEntries.Append(MoveTemp(Members));
		}
	}

	// The types come after these, from the picker's own listing: see MakePickDefinitionMenu.
}

FText SVerseDetailsPanel::CheckDefinitionCandidate(const UE::Core::FVersePath& CandidateVersePath, TSharedRef<FDetailsPanelExpressionNode> Node) const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();
	if (CodeModelSubsystem == nullptr || !Function.IsValid())
	{
		return LOCTEXT("PickNoFunction", "The function this expression belongs to is no longer in the model.");
	}

	const FVerseCodeModelQuery& Query = CodeModelSubsystem->GetCodeModel().Query();
	const bool bIsIdentifier = Node->GetExprKind() == FVerseCodeModelIdentifierExpr::StaticKind;
	if (!bIsIdentifier)
	{
		const EVersePathKind Kind = Query.GetVersePathKind(CandidateVersePath);
		if (Kind != EVersePathKind::Class && Kind != EVersePathKind::Struct)
		{
			return LOCTEXT("PickNotConstructible", "Only a class or a struct can be instantiated.");
		}
	}

	const FVerseCodeModelAccessCheck Access = bIsIdentifier ? Function->CanRead(CandidateVersePath) : Function->CanConstruct(CandidateVersePath);
	return Access.bAllowed ? FText::GetEmpty() : FText::FromString(Access.Reason);
}

void SVerseDetailsPanel::OnDefinitionPicked(const UE::Core::FVersePath& DefinitionVersePath, TSharedRef<FDetailsPanelExpressionNode> Node)
{
	const FVerseCodeModelFunction* Function = Node->ResolveMutableFunction();
	FVerseCodeModelExpr* Expr = Node->ResolveMutableExpr();
	if (Function == nullptr || Expr == nullptr)
	{
		return;
	}

	// Made before the transaction opens: a refusal or an unchanged spelling has nothing to record.
	// Null from either maker means no name in the body's scope reaches the definition; the log says which.
	FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Expr);
	const TSharedPtr<FVerseCodeModelExpr> Made = Archetype != nullptr
		? StaticCastSharedPtr<FVerseCodeModelExpr>(Function->MakeArchetype(DefinitionVersePath))
		: StaticCastSharedPtr<FVerseCodeModelExpr>(Function->MakeIdentifier(DefinitionVersePath));

	bool bApplied = false;
	if (Made.IsValid())
	{
		// Only the spelling is taken from the made archetype, which has no arguments: replacing the node would drop them.
		const FString NewText = Archetype != nullptr ? StaticCastSharedPtr<FVerseCodeModelArchetypeExpr>(Made)->GetTypeText() : Made->ToVerseText();
		const FString OldText = Archetype != nullptr ? Archetype->GetTypeText() : Expr->ToVerseText();
		if (NewText == OldText)
		{
			return;
		}

		FVerseEditScope Transaction(VersePath, LOCTEXT("PickDefinitionTransaction", "Pick Verse Definition"));
		if (Archetype != nullptr)
		{
			bApplied = Archetype->SetTypeText(NewText);
		}
		else
		{
			// The comment above a statement lives on its node, which the made one replaces.
			Made->SetPrefixComment(Expr->GetPrefixComment());
			FVerseCodeModelExpr* ParentExpr = Node->ResolveMutableParentExpr();
			bApplied = ParentExpr != nullptr && ParentExpr->ReplaceChildExpression(*Expr, Made.ToSharedRef());
		}

		if (!bApplied)
		{
			Transaction.Fail(FText::GetEmpty());
		}
	}

	if (!bApplied)
	{
		FMessageDialog::Open(
			EAppMsgType::Ok,
			FText::Format(
				LOCTEXT("PickDefinitionRefused", "'{0}' could not be named here: no name in this function's scope reaches it (a `using` may be needed), the slot does not take it, or the body no longer parsed with it. See the Output Log for details."),
				DefinitionVersePath.AsText()));
		return;
	}

	DropDraftsUnder(Node->GetFunctionIdentity());
	Refresh();
}

void SVerseDetailsPanel::OpenExpressionEditor(TSharedRef<FDetailsPanelExpressionNode> Node, EVerseDetailsExpressionEditMode Mode)
{
	// One row at a time, as OnEditRowClicked: this closes whichever row was open, the function's own included.
	EditingRow = Node->GetIdentity();
	ExpressionEditMode = Mode;
	FunctionTextError = FText::GetEmpty();
	RebuildRowWidgets();
}

FString SVerseDetailsPanel::GetExpressionEditorSeed(const TSharedRef<FDetailsPanelExpressionNode>& Node) const
{
	if (ExpressionEditMode != EVerseDetailsExpressionEditMode::Replace)
	{
		return FString();
	}

	// The body block is applied through SetBodyText, so it starts from the text the function holds, as the function
	// row's own box does.
	if (Node->IsBodyRoot())
	{
		const TSharedPtr<const FVerseCodeModelFunction> Function = Node->ResolveFunction();
		return Function.IsValid() ? Function->GetBodyText() : FString();
	}

	const FVerseCodeModelExpr* Expr = Node->ResolveExpr();
	return Expr != nullptr ? Expr->ToVerseText() : FString();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeExpressionTextEditor(const TSharedRef<FDetailsPanelExpressionNode>& Node)
{
	const FVerseCodeModelExpr* Expr = Node->ResolveExpr();
	if (Expr == nullptr)
	{
		return SNullWidget::NullWidget;
	}

	const bool bIsRowEditable = IsRowEditable(Node);
	const FString DraftKey = SVerseDetailsPanelPrivate::MakeExpressionDraftKey(*Node, ExpressionEditMode);
	const FString* Draft = FunctionTextDrafts.Find(DraftKey);

	FText Caption;
	switch (ExpressionEditMode)
	{
	case EVerseDetailsExpressionEditMode::InsertBefore:
		Caption = LOCTEXT("InsertExpressionBeforeCaption", "Insert before this expression:");
		break;
	case EVerseDetailsExpressionEditMode::InsertAfter:
		Caption = LOCTEXT("InsertExpressionAfterCaption", "Insert after this expression:");
		break;
	case EVerseDetailsExpressionEditMode::Append:
		Caption = LOCTEXT("AppendExpressionCaption", "Append to this expression:");
		break;
	default:
		Caption = LOCTEXT("ReplaceExpressionCaption", "Replace this expression with:");
		break;
	}

	TSharedRef<SVerticalBox> Editor = SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 4.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(Caption)
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SNew(SBox)
			.MaxDesiredHeight(280.0f)
			[
				SNew(SMultiLineEditableTextBox)
				.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
				.Text(FText::FromString(Draft != nullptr ? *Draft : GetExpressionEditorSeed(Node)))
				.IsReadOnly(!bIsRowEditable)
				.AutoWrapText(false)
				.ToolTipText(LOCTEXT("ExpressionTextToolTip", "One expression or statement, starting at no indentation; several lines for a block. Apply hands it to the model; Save writes the file."))
				.OnTextChanged(this, &SVerseDetailsPanel::OnExpressionTextChanged, DraftKey)
			]
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(FunctionTextError)
			.ColorAndOpacity(FStyleColors::Error)
			.AutoWrapText(true)
			.Visibility(FunctionTextError.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(12.0f, 2.0f, 0.0f, 0.0f)
		[
			SNew(SHorizontalBox)
			.Visibility(bIsRowEditable ? EVisibility::Visible : EVisibility::Collapsed)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SNew(SButton)
				.Text(LOCTEXT("ApplyExpressionText", "Apply"))
				.ToolTipText(LOCTEXT("ApplyExpressionTextToolTip", "Hand this text to the model. The file is written on Save."))
				.IsEnabled(this, &SVerseDetailsPanel::IsExpressionTextDirty, Node)
				.OnClicked(this, &SVerseDetailsPanel::OnApplyExpressionTextClicked, Node)
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("RevertExpressionText", "Revert"))
				.ToolTipText(LOCTEXT("RevertExpressionTextToolTip", "Put the model's text back in the box."))
				.IsEnabled(this, &SVerseDetailsPanel::IsExpressionTextDirty, Node)
				.OnClicked(this, &SVerseDetailsPanel::OnRevertExpressionTextClicked, Node)
			]
		];

	if (ExpressionEditMode != EVerseDetailsExpressionEditMode::Replace)
	{
		return Editor;
	}

	const FString CommentKey = SVerseDetailsPanelPrivate::MakeExpressionCommentDraftKey(*Node);
	const FString* CommentDraft = FunctionTextDrafts.Find(CommentKey);

	Editor->AddSlot()
		.AutoHeight()
		.Padding(12.0f, 6.0f, 0.0f, 0.0f)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("ExpressionCommentLabel", "Comment"))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(SMultiLineEditableTextBox)
				.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
				.Text(FText::FromString(CommentDraft != nullptr ? *CommentDraft : Expr->GetPrefixComment()))
				.IsReadOnly(!bIsRowEditable)
				.AutoWrapText(false)
				.ToolTipText(LOCTEXT("ExpressionCommentToolTip", "The lines written above the expression, without the #. Empty for none."))
				.OnTextChanged(this, &SVerseDetailsPanel::OnExpressionTextChanged, CommentKey)
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Top)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("ApplyExpressionComment", "Apply"))
				.ToolTipText(LOCTEXT("ApplyExpressionCommentToolTip", "Set the comment above this expression in the model."))
				.Visibility(bIsRowEditable ? EVisibility::Visible : EVisibility::Collapsed)
				.IsEnabled(this, &SVerseDetailsPanel::IsExpressionCommentDirty, Node)
				.OnClicked(this, &SVerseDetailsPanel::OnApplyExpressionCommentClicked, Node)
			]
		];

	return Editor;
}

void SVerseDetailsPanel::OnExpressionTextChanged(const FText& NewText, FString DraftKey)
{
	FunctionTextDrafts.Add(MoveTemp(DraftKey), NewText.ToString());
	FunctionTextError = FText::GetEmpty();
}

bool SVerseDetailsPanel::IsExpressionTextDirty(TSharedRef<FDetailsPanelExpressionNode> Node) const
{
	const FString* Draft = FunctionTextDrafts.Find(SVerseDetailsPanelPrivate::MakeExpressionDraftKey(*Node, ExpressionEditMode));
	return Draft != nullptr && *Draft != GetExpressionEditorSeed(Node);
}

bool SVerseDetailsPanel::IsExpressionCommentDirty(TSharedRef<FDetailsPanelExpressionNode> Node) const
{
	const FString* Draft = FunctionTextDrafts.Find(SVerseDetailsPanelPrivate::MakeExpressionCommentDraftKey(*Node));
	const FVerseCodeModelExpr* Expr = Node->ResolveExpr();
	return Draft != nullptr && Expr != nullptr && *Draft != Expr->GetPrefixComment();
}

FReply SVerseDetailsPanel::OnApplyExpressionTextClicked(TSharedRef<FDetailsPanelExpressionNode> Node)
{
	const FString DraftKey = SVerseDetailsPanelPrivate::MakeExpressionDraftKey(*Node, ExpressionEditMode);
	const FString* Draft = FunctionTextDrafts.Find(DraftKey);
	FVerseCodeModelFunction* Function = Node->ResolveMutableFunction();
	if (Draft == nullptr || Function == nullptr)
	{
		return FReply::Handled();
	}

	const bool bIsReplace = ExpressionEditMode == EVerseDetailsExpressionEditMode::Replace;
	const bool bReplacesBody = bIsReplace && Node->IsBodyRoot();

	// Parsed before the transaction opens: text the parser refuses changes nothing, so there is nothing to record.
	TSharedPtr<FVerseCodeModelExpr> Parsed;
	if (!bReplacesBody)
	{
		Parsed = Function->ParseExpr(*Draft);
		if (!Parsed.IsValid())
		{
			FunctionTextError = LOCTEXT("ExpressionTextRefused",
				"Not applied: the text has to parse as a Verse expression or statements. The Output Log says what did not.");
			RebuildRowWidgets();
			return FReply::Handled();
		}

		const bool bParsedBlock = Parsed->GetNodeKind() == FVerseCodeModelBlockExpr::StaticKind;
		const bool bTargetIsBlock = bIsReplace && Node->GetExprKind() == FVerseCodeModelBlockExpr::StaticKind;
		if (bParsedBlock && !bTargetIsBlock)
		{
			// A block's ReplaceChildExpression takes any expression, so several statements would nest as one block statement.
			FunctionTextError = LOCTEXT("ExpressionTextSeveral",
				"Not applied: several statements were given where one expression goes. Insert them one at a time, or edit the enclosing block.");
			RebuildRowWidgets();
			return FReply::Handled();
		}

		// A clause of one statement parses as that statement, and the slot takes a block.
		if (bTargetIsBlock && !bParsedBlock)
		{
			Parsed = FVerseCodeModelExpr::Make<FVerseCodeModelBlockExpr>(TArray<TSharedRef<FVerseCodeModelExpr>>{ Parsed.ToSharedRef() });
		}
	}

	FVerseEditScope Transaction(VersePath, LOCTEXT("EditExpressionTransaction", "Edit Verse Expression"));

	bool bApplied = false;
	if (bReplacesBody)
	{
		bApplied = Function->SetBodyText(*Draft);
	}
	else if (bIsReplace)
	{
		FVerseCodeModelExpr* ParentExpr = Node->ResolveMutableParentExpr();
		const FVerseCodeModelExpr* Child = Node->ResolveExpr();
		bApplied = ParentExpr != nullptr && Child != nullptr && ParentExpr->ReplaceChildExpression(*Child, Parsed.ToSharedRef());
	}
	else
	{
		const bool bAppends = ExpressionEditMode == EVerseDetailsExpressionEditMode::Append;
		FVerseCodeModelExpr* List = bAppends ? Node->ResolveMutableExpr() : Node->ResolveMutableParentExpr();

		int32 Index = INDEX_NONE;
		if (bAppends)
		{
			Index = SVerseDetailsPanelPrivate::GetListChildNum(List);
		}
		else if (Node->GetIndexInParent() != INDEX_NONE)
		{
			Index = Node->GetIndexInParent() + (ExpressionEditMode == EVerseDetailsExpressionEditMode::InsertAfter ? 1 : 0);
		}

		bApplied = Index != INDEX_NONE && SVerseDetailsPanelPrivate::InsertIntoList(List, Index, Parsed.ToSharedRef());
	}

	if (!bApplied)
	{
		Transaction.Fail(FText::GetEmpty());
		FunctionTextError = LOCTEXT("ExpressionEditRefused",
			"Not applied: the slot does not take that kind of expression, or the body no longer parsed with the change. The Output Log says which.");
		RebuildRowWidgets();
		return FReply::Handled();
	}

	// Every draft under the function was typed against the tree before this edit, the function's own box included.
	DropDraftsUnder(Node->GetFunctionIdentity());
	FunctionTextError = FText::GetEmpty();
	ExpressionEditMode = EVerseDetailsExpressionEditMode::Replace;
	Refresh();
	return FReply::Handled();
}

FReply SVerseDetailsPanel::OnRevertExpressionTextClicked(TSharedRef<FDetailsPanelExpressionNode> Node)
{
	FunctionTextDrafts.Remove(SVerseDetailsPanelPrivate::MakeExpressionDraftKey(*Node, ExpressionEditMode));
	FunctionTextError = FText::GetEmpty();
	RebuildRowWidgets();
	return FReply::Handled();
}

FReply SVerseDetailsPanel::OnApplyExpressionCommentClicked(TSharedRef<FDetailsPanelExpressionNode> Node)
{
	const FString* Draft = FunctionTextDrafts.Find(SVerseDetailsPanelPrivate::MakeExpressionCommentDraftKey(*Node));
	FVerseCodeModelExpr* Expr = Node->ResolveMutableExpr();
	if (Draft == nullptr || Expr == nullptr)
	{
		return FReply::Handled();
	}

	FVerseEditScope Transaction(VersePath, LOCTEXT("EditExpressionCommentTransaction", "Edit Verse Comment"));
	if (!Expr->SetPrefixComment(*Draft))
	{
		Transaction.Fail(FText::GetEmpty());
		FunctionTextError = LOCTEXT("ExpressionCommentRefused",
			"Not applied: the body no longer parsed with this comment. The Output Log says why.");
		RebuildRowWidgets();
		return FReply::Handled();
	}

	DropDraftsUnder(Node->GetFunctionIdentity());
	FunctionTextError = FText::GetEmpty();
	Refresh();
	return FReply::Handled();
}

void SVerseDetailsPanel::RemoveExpression(TSharedRef<FDetailsPanelExpressionNode> Node)
{
	FVerseCodeModelExpr* ParentExpr = Node->ResolveMutableParentExpr();

	FVerseEditScope Transaction(VersePath, LOCTEXT("RemoveExpressionTransaction", "Remove Verse Expression"));
	if (!SVerseDetailsPanelPrivate::RemoveFromList(ParentExpr, Node->GetIndexInParent()))
	{
		Transaction.Fail(FText::GetEmpty());
		FMessageDialog::Open(
			EAppMsgType::Ok,
			LOCTEXT("RemoveExpressionFailed", "The expression could not be taken out: the body no longer parsed without it. See the Output Log for details."));
		return;
	}

	// The removed row, or one under it, no longer names anything.
	const FString Identity = Node->GetIdentity();
	if (EditingRow == Identity || EditingRow.StartsWith(Identity + TEXT(".")))
	{
		EditingRow.Reset();
		ExpressionEditMode = EVerseDetailsExpressionEditMode::Replace;
	}

	DropDraftsUnder(Node->GetFunctionIdentity());
	Refresh();
}

void SVerseDetailsPanel::MoveExpression(TSharedRef<FDetailsPanelExpressionNode> Node, int32 Delta)
{
	FVerseCodeModelExpr* ParentExpr = Node->ResolveMutableParentExpr();
	const int32 Index = Node->GetIndexInParent();

	FVerseEditScope Transaction(VersePath, LOCTEXT("MoveExpressionTransaction", "Move Verse Expression"));
	if (Index == INDEX_NONE || !SVerseDetailsPanelPrivate::MoveInList(ParentExpr, Index, Index + Delta))
	{
		Transaction.Fail(FText::GetEmpty());
		return;
	}

	// The row being edited follows its node, whose path now ends one place over; a row under it closes instead.
	const FString Identity = Node->GetIdentity();
	if (EditingRow == Identity)
	{
		FVerseCodeModelNodePath MovedPath = Node->GetPath();
		MovedPath.Steps.Last().Index += Delta;
		EditingRow = FDetailsPanelExpressionNode::MakeIdentity(Node->GetFunctionIdentity(), MovedPath);
	}
	else if (EditingRow.StartsWith(Identity + TEXT(".")))
	{
		EditingRow.Reset();
		ExpressionEditMode = EVerseDetailsExpressionEditMode::Replace;
	}

	DropDraftsUnder(Node->GetFunctionIdentity());
	Refresh();
}

void SVerseDetailsPanel::DropDraftsUnder(const FString& FunctionIdentity)
{
	const FString Prefix = FunctionIdentity + TEXT("/");
	for (TMap<FString, FString>::TIterator It(FunctionTextDrafts); It; ++It)
	{
		if (It.Key() == FunctionIdentity || It.Key().StartsWith(Prefix))
		{
			It.RemoveCurrent();
		}
	}
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeRowValueWidget(
	const TSharedRef<FDetailsPanelFieldNode>& Node,
	const TSharedPtr<IVerseDetailsCustomization>& Customization)
{
	const TSharedPtr<const FVerseCodeModelValue> Value = Node->ResolveValue();
	if (Value.IsValid() && Value->IsA<FVerseCodeModelUnknownDefaultValue>())
	{
		return MakeUnknownDefaultValueWidget(Node);
	}

	const TSharedRef<SWidget> ValueWidget = MakeValueWidget(Node, Customization);

	// Only where the member holds no value of its own to edit: one the model does not read, as a message left to a
	// digest's default, and one that already names something. A literal is replaced by a name from elsewhere.
	const bool bHoldsNoLiteral = Value.IsValid() && (Value->IsA<FVerseCodeModelUnsupportedValue>() || Value->IsA<FVerseCodeModelExpressionValue>());
	const bool bIsArchetypeMember = CastNode<FVerseCodeModelArchetypeValue>(Node->ResolveEnclosingValue()).IsValid();
	if (!bHoldsNoLiteral || !bIsArchetypeMember || !IsRowEditable(Node))
	{
		return ValueWidget;
	}

	return SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			ValueWidget
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SComboButton)
			.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButtonWithIcon")
			.ContentPadding(FMargin(2.0f, 0.0f))
			.HasDownArrow(false)
			.ToolTipText(LOCTEXT("NameConstantToolTip", "Make this member the name of a constant of its type, which the next save writes."))
			.OnGetMenuContent(this, &SVerseDetailsPanel::MakeNameConstantMenu, Node)
			.ButtonContent()
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.Link"))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
		];
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeNameConstantMenu(TSharedRef<FDetailsPanelFieldNode> Node)
{
	return SNew(SVerseDefinitionPicker)
		.OnGatherEntries(SVerseDefinitionPicker::FOnGatherEntries::CreateSP(this, &SVerseDetailsPanel::GatherNameableConstants, Node))
		.OnCheckTypedPath(SVerseDefinitionPicker::FOnCheckTypedPath::CreateSP(this, &SVerseDetailsPanel::CheckNameableConstant, Node))
		.OnDefinitionChosen(SVerseDefinitionPicker::FOnDefinitionChosen::CreateSP(this, &SVerseDetailsPanel::OnNameableConstantChosen, Node));
}

void SVerseDetailsPanel::GatherNameableConstants(bool bShowAllPaths, TArray<FVerseDefinitionPickerEntry>& OutEntries, TSharedRef<FDetailsPanelFieldNode> Node) const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<const FVerseCodeModelValue> Value = Node->ResolveValue();
	if (CodeModelSubsystem == nullptr || !Value.IsValid())
	{
		return;
	}

	TArray<UE::Core::FVersePath> ConstantVersePaths;
	CodeModelSubsystem->GetCodeModel().Query().GatherConstantCandidates(Value->GetDeclaredType(), VersePath, ConstantVersePaths);
	UE_LOGF(LogVerseCodeModelDebugger, Log, "%d constants of type '%ls' that '%ls' may name for '%ls'.",
		ConstantVersePaths.Num(), *Value->GetDeclaredType().ToDisplayText(), *VersePath, *Node->GetElementName().ToString());

	for (const UE::Core::FVersePath& ConstantVersePath : ConstantVersePaths)
	{
		FVerseDefinitionPickerEntry& Entry = OutEntries.AddDefaulted_GetRef();
		Entry.VersePath = ConstantVersePath;
		Entry.Label = GetVersePathLeaf(ConstantVersePath);
		Entry.Detail = GetVersePathParent(ConstantVersePath).ToString();
		Entry.DisabledReason = CheckNameableConstant(ConstantVersePath, Node);
	}
}

FText SVerseDetailsPanel::CheckNameableConstant(const UE::Core::FVersePath& ConstantVersePath, TSharedRef<FDetailsPanelFieldNode> Node) const
{
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Node->ResolveEnclosingValue());
	if (!Archetype.IsValid())
	{
		return LOCTEXT("NameConstantNoArchetype", "The member is no longer in the code model.");
	}

	const FVerseCodeModelResult CanName = Archetype->CanNameMemberDefinition(Node->GetElementName(), ConstantVersePath);
	if (CanName)
	{
		return FText::GetEmpty();
	}

	return CanName.Reason.IsEmpty() ? LOCTEXT("NameConstantRefused", "This member cannot name this constant.") : CanName.Reason;
}

void SVerseDetailsPanel::OnNameableConstantChosen(const UE::Core::FVersePath& ConstantVersePath, TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Node->ResolveMutableEnclosingValue());
	if (!Archetype.IsValid())
	{
		return;
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("NameConstantTransaction", "Name a Verse Constant"));
	if (const FVerseCodeModelResult Named = Archetype->NameMemberDefinition(Node->GetElementName(), ConstantVersePath); !Named)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' does not name '%ls': %ls", *Node->GetElementName().ToString(), *ConstantVersePath, *Named.Reason.ToString());
		return;
	}

	// The row now holds a value of another kind, so its widget has to be made again.
	Refresh();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeUnknownDefaultValueWidget(const TSharedRef<FDetailsPanelFieldNode>& Node)
{
	TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("UnknownDefaultValue", "default"))
			.ToolTipText(LOCTEXT("UnknownDefaultValueToolTip", "The source does not write this member, so it takes the default its declaration gives. The code model cannot read that default: the program has the declaration from a digest, which leaves defaults out."))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		];

	// A button rather than a widget that writes on its first commit: the member has no value to show in one, and
	// one that lost focus would write the type's default over a declared default nobody chose to replace.
	const bool bIsArchetypeMember = CastNode<FVerseCodeModelArchetypeValue>(Node->ResolveEnclosingValue()).IsValid();
	if (bIsArchetypeMember && IsRowEditable(Node))
	{
		Box->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SVerseDetailsPanelPrivate::MakeIconButton(
					"Icons.PlusCircle",
					LOCTEXT("AddMemberInitializerToolTip", "Give this member a value, which the next save writes."),
					FOnClicked::CreateSP(this, &SVerseDetailsPanel::OnAddMemberInitializerClicked, Node))
			];
	}

	return Box;
}

FReply SVerseDetailsPanel::OnAddMemberInitializerClicked(TSharedRef<FDetailsPanelFieldNode> Node)
{
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Node->ResolveMutableEnclosingValue());
	if (!Archetype.IsValid())
	{
		return FReply::Handled();
	}

	const FVerseEditScope Transaction(VersePath, LOCTEXT("AddMemberInitializerTransaction", "Give Verse Member a Value"));
	if (Archetype->AddMemberInitializer(Node->GetElementName()).IsValid())
	{
		// The row now holds a value of another kind, so its widget has to be made again.
		Refresh();
	}

	return FReply::Handled();
}

TSharedRef<SWidget> SVerseDetailsPanel::MakeValueWidget(
	const TSharedRef<FDetailsPanelFieldNode>& Node,
	const TSharedPtr<IVerseDetailsCustomization>& Customization) const
{
	// Ahead of the customization: a field declared by its type alone has no value, and what the model holds
	// for it stands in for one, which an editing widget would author an initializer through.
	if (Node->IsRootField())
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Node->GetRootField().Pin();
		if (Field.IsValid() && Field->GetInitializer() == EVerseCodeModelFieldInitializer::Missing)
		{
			return SNullWidget::NullWidget;
		}
	}

	const bool bIsRowEditable = IsRowEditable(Node);

	if (Customization.IsValid())
	{
		return Customization->MakeValueWidget(FVerseDetailsRowHandle(Node, VersePath, bIsRowEditable));
	}

	const TSharedPtr<const FVerseCodeModelValue> Value = Node->ResolveValue();
	if (!Value.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	if (Value->IsA<FVerseCodeModelLogicValue>())
	{
		return SNew(SCheckBox)
			.IsEnabled(bIsRowEditable)
			.IsChecked_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelLogicValue> Logic =
					SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelLogicValue>(Node);
				if (!Logic.IsValid())
				{
					return ECheckBoxState::Undetermined;
				}

				return Logic->GetValue() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
			})
			.OnCheckStateChanged_Lambda([Node, ClassVersePath = VersePath](ECheckBoxState NewState)
			{
				const TSharedPtr<FVerseCodeModelLogicValue> Logic =
					SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelLogicValue>(Node);
				// An unchanged commit would still record the value's original, an undo step that undoes nothing.
				if (Logic.IsValid() && Logic->GetValue() != (NewState == ECheckBoxState::Checked))
				{
					const FVerseEditScope Transaction(ClassVersePath, LOCTEXT("SetValueTransaction", "Set Verse Field Value"));
					Logic->SetValue(NewState == ECheckBoxState::Checked);
				}
			});
	}

	if (Value->IsA<FVerseCodeModelIntValue>())
	{
		return SNew(SNumericEntryBox<int64>)
			.IsEnabled(bIsRowEditable)
			.AllowSpin(false)
			.Value_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelIntValue> Int =
					SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelIntValue>(Node);
				return Int.IsValid() ? TOptional<int64>(Int->GetValue()) : TOptional<int64>();
			})
			.OnValueCommitted_Lambda([Node, ClassVersePath = VersePath](int64 NewValue, ETextCommit::Type)
			{
				const TSharedPtr<FVerseCodeModelIntValue> Int =
					SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelIntValue>(Node);
				if (Int.IsValid() && Int->GetValue() != NewValue)
				{
					const FVerseEditScope Transaction(ClassVersePath, LOCTEXT("SetValueTransaction", "Set Verse Field Value"));
					Int->SetValue(NewValue);
				}
			});
	}

	if (Value->IsA<FVerseCodeModelFloatValue>())
	{
		return SNew(SNumericEntryBox<double>)
			.IsEnabled(bIsRowEditable)
			.AllowSpin(false)
			.Value_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelFloatValue> Float =
					SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelFloatValue>(Node);
				return Float.IsValid() ? TOptional<double>(Float->GetValue()) : TOptional<double>();
			})
			.OnValueCommitted_Lambda([Node, ClassVersePath = VersePath](double NewValue, ETextCommit::Type)
			{
				const TSharedPtr<FVerseCodeModelFloatValue> Float =
					SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelFloatValue>(Node);
				if (Float.IsValid() && Float->GetValue() != NewValue)
				{
					const FVerseEditScope Transaction(ClassVersePath, LOCTEXT("SetValueTransaction", "Set Verse Field Value"));
					Float->SetValue(NewValue);
				}
			});
	}

	if (Value->IsA<FVerseCodeModelStringValue>())
	{
		return SNew(SEditableTextBox)
			.IsEnabled(bIsRowEditable)
			.Text_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelStringValue> String =
					SVerseDetailsPanelPrivate::ResolveValueAs<FVerseCodeModelStringValue>(Node);
				return String.IsValid() ? FText::FromString(String->GetValue()) : FText::GetEmpty();
			})
			.OnTextCommitted_Lambda([Node, ClassVersePath = VersePath](const FText& NewText, ETextCommit::Type)
			{
				const TSharedPtr<FVerseCodeModelStringValue> String =
					SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelStringValue>(Node);
				if (String.IsValid() && String->GetValue() != NewText.ToString())
				{
					const FVerseEditScope Transaction(ClassVersePath, LOCTEXT("SetValueTransaction", "Set Verse Field Value"));
					String->SetValue(NewText.ToString());
				}
			});
	}

	if (Value->IsA<FVerseCodeModelChar8Value>() || Value->IsA<FVerseCodeModelChar32Value>())
	{
		// Shown as Verse spells it rather than as the character alone: most code units and many code points have no
		// glyph to show, and the spelling is what the save writes.
		return SNew(SEditableTextBox)
			.IsEnabled(bIsRowEditable)
			.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
			.ToolTipText(LOCTEXT("CharValueToolTip", "Type the character itself, or Verse source for one that cannot be typed: '\\n', 0o0A for a char's code unit, 0u1F600 for a char32's code point."))
			.Text_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelValue> Current = Node->ResolveValue();
				return Current.IsValid() ? FText::FromString(Current->ToDisplayString()) : FText::GetEmpty();
			})
			.OnTextCommitted_Lambda([Node, ClassVersePath = VersePath](const FText& NewText, ETextCommit::Type)
			{
				const TSharedPtr<FVerseCodeModelValue> Current = Node->ResolveMutableValue();
				const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
				// The spelling the box was showing, committed again by a focus change: not an edit.
				if (!Current.IsValid() || CodeModelSubsystem == nullptr || Current->ToDisplayString() == NewText.ToString())
				{
					return;
				}

				// A refusal leaves the value as it was, which the box then shows again; the model logs the reason.
				const FVerseEditScope Transaction(ClassVersePath, LOCTEXT("SetValueTransaction", "Set Verse Field Value"));
				SVerseDetailsPanelPrivate::SetCharFromText(CodeModelSubsystem->GetCodeModel(), *Current, NewText.ToString());
			});
	}

	if (Value->IsA<FVerseCodeModelRationalValue>())
	{
		return SNew(SEditableTextBox)
			.IsEnabled(bIsRowEditable)
			.ToolTipText(LOCTEXT("RationalValueToolTip", "A whole number, or a fraction typed as N/D, which is held in lowest terms. A save writes a fraction as `N/D or 0`: Verse has no rational literal, and a division is an initializer only inside an `or`."))
			.Text_Lambda([Node]()
			{
				const TSharedPtr<const FVerseCodeModelValue> Current = Node->ResolveValue();
				return Current.IsValid() ? FText::FromString(Current->ToDisplayString()) : FText::GetEmpty();
			})
			.OnTextCommitted_Lambda([Node, ClassVersePath = VersePath](const FText& NewText, ETextCommit::Type)
			{
				const TSharedPtr<FVerseCodeModelRationalValue> Rational =
					SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelRationalValue>(Node);
				const TOptional<FVerseCodeModelRational> Typed = SVerseDetailsPanelPrivate::ParseRationalText(NewText.ToString());
				// Text that is no fraction leaves the value as it was, which the box then shows again; so does the
				// text the box was showing, committed again by a focus change.
				if (!Rational.IsValid() || !Typed.IsSet() || Rational->ToDisplayString() == NewText.ToString())
				{
					return;
				}

				const FVerseEditScope Transaction(ClassVersePath, LOCTEXT("SetValueTransaction", "Set Verse Field Value"));
				Rational->SetValue(*Typed);
			});
	}

	if (Value->IsA<FVerseCodeModelReferenceValue>())
	{
		// A pick among what the declared type admits: the enumerators of an enumeration, the classes under a
		// subtype bound. Listed when opened, since what is under a bound changes with every build.
		return SNew(SComboButton)
			.IsEnabled(bIsRowEditable)
			.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
			.OnGetMenuContent_Lambda([Node, ClassVersePath = VersePath]() -> TSharedRef<SWidget>
			{
				FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);

				const TSharedPtr<const FVerseCodeModelValue> Current = Node->ResolveValue();
				UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
				if (!Current.IsValid() || CodeModelSubsystem == nullptr)
				{
					return MenuBuilder.MakeWidget();
				}

				const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

				TArray<UE::Core::FVersePath> Candidates;
				CodeModel.Query().GatherReferenceCandidates(Current->GetDeclaredType(), Candidates);
				for (const UE::Core::FVersePath& Candidate : Candidates)
				{
					MenuBuilder.AddMenuEntry(
						FText::FromString(GetVersePathLeaf(Candidate)),
						FText::FromString(Candidate.ToString()),
						FSlateIcon(),
						FUIAction(FExecuteAction::CreateLambda([Node, ClassVersePath, Candidate]()
						{
							const TSharedPtr<FVerseCodeModelReferenceValue> Reference =
								SVerseDetailsPanelPrivate::ResolveMutableValueAs<FVerseCodeModelReferenceValue>(Node);
							if (Reference.IsValid() && Reference->GetReferencedVersePath() != Candidate)
							{
								const FVerseEditScope Transaction(ClassVersePath, LOCTEXT("SetValueTransaction", "Set Verse Field Value"));
								Reference->SetReferencedVersePath(Candidate);
							}
						})));
				}

				return MenuBuilder.MakeWidget();
			})
			.ButtonContent()
			[
				SNew(STextBlock)
				.Text_Lambda([Node]()
				{
					const TSharedPtr<const FVerseCodeModelValue> Current = Node->ResolveValue();
					return Current.IsValid() ? FText::FromString(Current->ToDisplayString()) : FText::GetEmpty();
				})
			];
	}

	// External, Unsupported, an option, a tuple, a map, and an archetype whose type had nothing to expand: shown as the
	// model renders them, which for Unsupported names the AST node that was not understood. Read-only here: the value a
	// set option holds, each element of a tuple, and each entry of a map with its key and its value has a row of its own
	// to edit it from; a map's entries are added and removed, and an option is set and unset, by the row controls.
	return SNew(STextBlock)
		.Text_Lambda([Node]()
		{
			const TSharedPtr<const FVerseCodeModelValue> Current = Node->ResolveValue();
			return Current.IsValid() ? FText::FromString(Current->ToDisplayString()) : FText::GetEmpty();
		})
		.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentGray"));
}

FText SVerseDetailsPanel::GetTitleText() const
{
	// Constant: the class is named by the tree's root row now, and the header would only repeat it.
	return LOCTEXT("DetailsTitle", "Details");
}

FText SVerseDetailsPanel::GetMessageText() const
{
	return Message;
}

EVisibility SVerseDetailsPanel::GetMessageVisibility() const
{
	return Message.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SVerseDetailsPanel::GetRowsVisibility() const
{
	// Shown for a class with no fields too, where the only row is the class's own. An interface declaring
	// nothing but functions has no fields by construction, and its row is what carries the implementors.
	return RootNode.IsValid() ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SVerseDetailsPanel::GetEditingVisibility() const
{
	return RootNode.IsValid() && bIsEditable ? EVisibility::Visible : EVisibility::Collapsed;
}

bool SVerseDetailsPanel::IsClassModified() const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<const FVerseCodeModelScope> Scope =
		CodeModelSubsystem != nullptr ? UE::VerseCodeModelDebugger::FindScope(CodeModelSubsystem->GetCodeModel(), VersePath) : nullptr;

	return Scope.IsValid() && Scope->IsModified();
}

bool SVerseDetailsPanel::HasUnsavedChanges() const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr && UE::VerseCodeModelDebugger::HasUnwrittenChanges(CodeModelSubsystem->GetCodeModel(), VersePath);
}

bool SVerseDetailsPanel::IsSaveEnabled() const
{
	// Asked of the class, not of the node tree. A row reports only whether its *value* differs, so a
	// change with no value behind it - a removed field, a declaration waiting to be written, a rename,
	// a retype - would leave Save greyed out with the edit stranded in memory.
	return RootNode.IsValid() && HasUnsavedChanges();
}

FReply SVerseDetailsPanel::OnSaveClicked()
{
	SaveShownClass();
	return FReply::Handled();
}

FReply SVerseDetailsPanel::OnDiscardEditsClicked()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return FReply::Handled();
	}

	const EAppReturnType::Type Answer = FMessageDialog::Open(
		EAppMsgType::YesNo,
		LOCTEXT("DiscardEditsConfirm", "Drop every unsaved edit the code model holds, in every class, and go back to what the last Verse build compiled?\n\nFiles already saved are not touched. The editor's undo history is cleared, and this cannot be undone."));
	if (Answer != EAppReturnType::Yes)
	{
		return FReply::Handled();
	}

	if (!CodeModelSubsystem->GetMutableCodeModel().DiscardEdits())
	{
		FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("DiscardEditsFailed", "The edits were not discarded. See the Output Log for details."));
		return FReply::Handled();
	}

	if (UVerseSourceDocumentSubsystem* DocumentSubsystem = UVerseSourceDocumentSubsystem::Get())
	{
		DocumentSubsystem->NotifyHostModelEditsDiscarded();
	}

	// Last: the text adopted again above made an undo entry of its own, and every earlier one is of edits now gone.
	if (GEditor != nullptr)
	{
		GEditor->ResetTransaction(LOCTEXT("DiscardEditsUndoReset", "Discard Verse Code Model Edits"));
	}

	return FReply::Handled();
}

bool SVerseDetailsPanel::SaveShownClass()
{
	if (OnConfirmSave.IsBound() && !OnConfirmSave.Execute(VersePath))
	{
		return false;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return false;
	}

	FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

	// A module's save can make a file: the one a member added to a folder module is written to.
	TArray<FString> NewFilePaths;
	if (CodeModel.Query().GetVersePathKind(VersePath) == EVersePathKind::Module)
	{
		TMap<FString, FString> SavedTexts;
		CodeModel.Source().RegenerateModuleSourceTexts(VersePath, SavedTexts);
		for (const TPair<FString, FString>& SavedText : SavedTexts)
		{
			if (!FPaths::FileExists(SavedText.Key))
			{
				NewFilePaths.Add(SavedText.Key);
			}
		}
	}

	if (!UE::VerseCodeModel::SaveThroughSourceControl(CodeModel, VersePath))
	{
		UE_LOGF(LogVerseCodeModelDebugger, Error, "Could not save '%ls'.", *VersePath);

		FMessageDialog::Open(
			EAppMsgType::Ok,
			FText::Format(
				LOCTEXT("SaveFailed", "Could not save '{0}'. See the Output Log for details."), VersePath.AsText()));
		return false;
	}

	UE_LOGF(LogVerseCodeModelDebugger, Log, "Saved '%ls' from the details panel.", *VersePath);

	// Trap: the save does not tell the asset registry of a file it creates, and a build takes its Verse files from the
	// registry: without this the next build does not compile the file.
	for (const FString& NewFilePath : NewFilePaths)
	{
		const bool bIsOnDisk = FPaths::FileExists(NewFilePath);
		const bool bIsRegistered = bIsOnDisk && IAssetRegistry::GetChecked().VerseCreated(NewFilePath);
		UE_LOGF(LogVerseCodeModelDebugger, Log, "New file '%ls' of the module '%ls': on disk %d, taken by the asset registry %d.",
			*NewFilePath, *VersePath, bIsOnDisk, bIsRegistered);
	}

	if (!NewFilePaths.IsEmpty())
	{
		// The file may be the first of its package, which the cached package list would not have.
		ISolarisModule::Get().InvalidateCachedAllVersePackages();
	}

	OnClassSaved.ExecuteIfBound(VersePath);
	return true;
}

void SVerseDetailsPanel::SetOnClassSaved(FOnClassSaved InDelegate)
{
	OnClassSaved = MoveTemp(InDelegate);
}

void SVerseDetailsPanel::SetOnConfirmSave(FOnConfirmSave InDelegate)
{
	OnConfirmSave = MoveTemp(InDelegate);
}

void SVerseDetailsPanel::SetOnNavigateToClass(FOnNavigateToClass InDelegate)
{
	OnNavigateToClass = MoveTemp(InDelegate);
}

#undef LOCTEXT_NAMESPACE
