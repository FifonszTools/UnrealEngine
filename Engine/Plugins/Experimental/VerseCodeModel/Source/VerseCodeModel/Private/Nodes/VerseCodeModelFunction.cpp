// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelFunction.h"

#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Read/VerseCodeModelExtractBody.h"
#include "Templates/Function.h"
#include "uLang/Parser/ReservedSymbols.h"
#include "uLang/Syntax/VstNode.h"
#include "uLang/Syntax/VstPrint.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "Write/VerseCodeModelWrite.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelFunction)

FVerseCodeModelFunction::FVerseCodeModelFunction(FPrivateToken, FName InName, UE::Core::FVersePath InVersePath)
	: FVerseCodeModelMember(InName, MoveTemp(InVersePath))
{
}

FVerseCodeModelFunction::~FVerseCodeModelFunction() = default;

bool FVerseCodeModelFunction::IsModified() const
{
	return WriteIntent != EVerseCodeModelWriteIntent::Keep
		|| !Name.IsEqual(SourceName, ENameCase::CaseSensitive)
		|| Access.IsChanged();
}

bool FVerseCodeModelFunction::IsOverrideOf(const FVerseCodeModelMember& Overridden) const
{
	// Overloads share one path, so the signature tells them apart.
	return FVerseCodeModelMember::IsOverrideOf(Overridden)
		&& Overridden.GetNodeKind() == EVerseCodeModelNodeKind::Function
		&& Signature == static_cast<const FVerseCodeModelFunction&>(Overridden).Signature;
}

bool FVerseCodeModelFunction::Matches(FName FunctionName, const FString& InSignature) const
{
	const FString& Key = Signature.IsEmpty() ? Parsed.ParametersText : Signature;
	return Name.IsEqual(FunctionName, ENameCase::CaseSensitive) && (InSignature.IsEmpty() || Key == InSignature);
}

bool FVerseCodeModelFunction::SetDeclarationText(const FString& Text)
{
	namespace Private = UE::VerseCodeModel::Private;
	using UE::VerseCodeModel::FModelBuilder;
	using UE::VerseCodeModel::FWriter;

	const FString NameText = Name.ToString();
	const FVerseCodeModelScope* OwnerScope = GetOwningScope();
	if (OwnerScope == nullptr || IsDeclarationRemoved())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a declaration held here, so its text cannot change.", *NameText);
		return false;
	}

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet)) : nullptr;
	if (Payload == nullptr || !Private::IsFunctionDeclarationVst(*Payload))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The text is not a function declaration.");
		return false;
	}

	const Verse::Vst::Node& NameVst = *Private::GetFunctionNameVst(*Payload);
	if (!Private::ToFString(NameVst.As<Verse::Vst::Identifier>()._OriginalCode).Equals(NameText, ESearchCase::CaseSensitive))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The text declares a name other than '%ls'; a rename is its own edit.", *NameText);
		return false;
	}

	const Verse::Vst::Node* NameAux = NameVst.GetAux().IsValid() ? &*NameVst.GetAux() : nullptr;
	const bool bDeclaresOverride = NameAux != nullptr && Private::FindIdentifierVst(*NameAux, Private::OverrideAttributeName) != nullptr;
	if (bDeclaresOverride != (Origin == EVerseCodeModelMemberOrigin::Override))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' %ls an inherited function, and the text has to say the same.",
			*NameText, Origin == EVerseCodeModelMemberOrigin::Override ? TEXT("overrides") : TEXT("does not override"));
		return false;
	}

	TArray<FString> CallSpecifiers;
	Private::GetFunctionCallSpecifiers(*Payload, CallSpecifiers);
	if (CallSpecifiers.Contains(Private::GetReservedSymbolText(uLang::EReservedSymbol::Native)))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be declared native from here: the body would be in C++.", *NameText);
		return false;
	}

	FModelBuilder::SetFunctionDeclaration(*this, *Payload, false);
	// Let go now rather than on the next read: a node still held from the tree then has no parent, no path and
	// no function to write to, instead of a parent that answers for text it no longer stands for.
	DropStaleBody();
	const UE::Core::FVersePath OwnerVersePath = OwnerScope->GetVersePath();
	// Planned instead: the scope resolves a type named in it, OwnerScope->ParseType(TypeText), so no model handle leaves
	// the scope; RequestFunctionOverride would use the same.
	const FVerseCodeModel& CodeModel = *OwnerScope->GetCodeModel();
	FModelBuilder::ResolveFunctionParameterTypes(*this, [&OwnerVersePath, &CodeModel](const FString& TypeText)
	{
		return CodeModel.Text().ParseType(TypeText, OwnerVersePath);
	});

	const Verse::Vst::Node* AccessVst = NameAux != nullptr ? FWriter::FindAccessSpecifierVst(*NameAux) : nullptr;
	const TOptional<EVerseCodeModelAccess> StatedAccess = AccessVst != nullptr
		? Private::ParseAccess(Private::ToFString(AccessVst->As<Verse::Vst::Identifier>()._OriginalCode))
		: TOptional<EVerseCodeModelAccess>();
	if (AccessVst != nullptr && StatedAccess.IsSet() && IsAccessEditable())
	{
		TArray<FString> ScopeTexts;
		FWriter::CollectAccessScopesVst(*AccessVst, ScopeTexts);
		const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Private::ParseAccessSpecifier(*StatedAccess, ScopeTexts);
		UE_CLOGF(!Specifier.IsSet(), LogVerseCodeModel, Log, "The access level of '%ls' names no module it can spell; it is left as it was.", *Name.ToString());
		if (Specifier.IsSet())
		{
			Access.SetSpecifier(Specifier.GetValue());
		}
	}

	if (WriteIntent == EVerseCodeModelWriteIntent::Keep)
	{
		WriteIntent = EVerseCodeModelWriteIntent::Rewrite;
	}

	// Text that declares what the source does is not left as an edit to write.
	FWriter::KeepFunctionDeclaredAsSource(*this);
	return true;
}

// Every declaration edit goes the same way: a clone of the parsed declaration is edited in place, then printed back,
// so whatever the edit does not touch keeps the parser's spelling.
static bool EditDeclarationVst(FVerseCodeModelFunction& Function, TFunctionRef<bool(Verse::Vst::Node&)> Edit)
{
	namespace Private = UE::VerseCodeModel::Private;

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Function.GetDeclarationText());
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet)) : nullptr;
	if (Payload == nullptr)
	{
		return false;
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Node> Edited = Payload->CloneNode();
	return Edit(*Edited) && Function.SetDeclarationText(Private::ToFString(Verse::PrettyPrintVstWithIndent(Edited)).TrimStartAndEnd());
}

/** Whether Edit takes on a clone of the parsed declaration, the declaration itself left as it is. */
static bool CanEditDeclarationVst(const FVerseCodeModelFunction& Function, TFunctionRef<bool(Verse::Vst::Node&)> Edit)
{
	namespace Private = UE::VerseCodeModel::Private;

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Function.GetDeclarationText());
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet)) : nullptr;
	if (Payload == nullptr)
	{
		return false;
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Node> Edited = Payload->CloneNode();
	return Edit(*Edited);
}

/** Puts `<SpecifierText>` on the declaration's name, or takes it off; false when there is no name, or no such specifier to take off. */
static bool EditNameSpecifierVst(Verse::Vst::Node& DeclarationVst, const FString& SpecifierText, bool bAdd)
{
	namespace Private = UE::VerseCodeModel::Private;

	Verse::Vst::Node* NameVst = Private::GetMutableFunctionNameVst(DeclarationVst);
	if (NameVst == nullptr)
	{
		return false;
	}
	if (bAdd)
	{
		UE::VerseCodeModel::FWriter::AppendNameSpecifierVst(*NameVst, SpecifierText);
		return true;
	}
	if (!NameVst->GetAux().IsValid())
	{
		return false;
	}

	Verse::Vst::Clause& Aux = *NameVst->GetAux();
	for (int32 Index = Aux.GetChildCount() - 1; Index >= 0; --Index)
	{
		if (Private::FindIdentifierVst(*Aux.GetChildren()[Index], SpecifierText) != nullptr)
		{
			Aux.TakeChildAt(Index);
			return true;
		}
	}
	return false;
}

static bool HasParameterNamed(const Verse::Vst::Node& DeclarationVst, const FString& ParameterName, int32 IgnoredIndex = INDEX_NONE)
{
	TArray<FVerseCodeModelFunctionParameter> Existing;
	UE::VerseCodeModel::Private::GetFunctionParameters(DeclarationVst, Existing);
	for (int32 Index = 0; Index < Existing.Num(); ++Index)
	{
		if (Index != IgnoredIndex && Existing[Index].Name.Equals(ParameterName, ESearchCase::CaseSensitive))
		{
			return true;
		}
	}

	return false;
}

bool FVerseCodeModelFunction::RenameParameter(int32 Index, const FString& NewName)
{
	return EditDeclarationVst(*this, [this, Index, &NewName](Verse::Vst::Node& DeclarationVst)
	{
		if (HasParameterNamed(DeclarationVst, NewName, Index))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' already has a parameter named '%ls'.", *Name.ToString(), *NewName);
			return false;
		}
		if (!UE::VerseCodeModel::Private::RenameFunctionParameterVst(DeclarationVst, Index, NewName))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no parameter %d to rename.", *Name.ToString(), Index);
			return false;
		}
		return true;
	});
}

bool FVerseCodeModelFunction::AddParameter(const FString& ParameterText)
{
	return EditDeclarationVst(*this, [this, &ParameterText](Verse::Vst::Node& DeclarationVst)
	{
		namespace Private = UE::VerseCodeModel::Private;

		const Verse::Vst::TNodePtr<Verse::Vst::Node> Parameter = Private::ParseParameterVst(ParameterText);
		if (!Parameter.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not one parameter.", *ParameterText);
			return false;
		}

		TArray<FVerseCodeModelFunctionParameter> Added;
		Private::GetParameterDescriptions(*Parameter, Added);
		if (Added.Num() == 1 && HasParameterNamed(DeclarationVst, Added[0].Name))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' already has a parameter named '%ls'.", *Name.ToString(), *Added[0].Name);
			return false;
		}
		return Private::AddFunctionParameterVst(DeclarationVst, Parameter.AsRef());
	});
}

bool FVerseCodeModelFunction::RemoveParameter(int32 Index)
{
	return EditDeclarationVst(*this, [this, Index](Verse::Vst::Node& DeclarationVst)
	{
		const bool bRemoved = UE::VerseCodeModel::Private::RemoveFunctionParameterVst(DeclarationVst, Index);
		UE_CLOGF(!bRemoved, LogVerseCodeModel, Log, "'%ls' has no parameter %d to remove.", *Name.ToString(), Index);
		return bRemoved;
	});
}

bool FVerseCodeModelFunction::SetParameterType(int32 Index, const FString& TypeText)
{
	return EditDeclarationVst(*this, [this, Index, &TypeText](Verse::Vst::Node& DeclarationVst)
	{
		const bool bSet = UE::VerseCodeModel::Private::SetFunctionParameterTypeVst(DeclarationVst, Index, TypeText);
		UE_CLOGF(!bSet, LogVerseCodeModel, Log, "Cannot give parameter %d of '%ls' the type '%ls'.", Index, *Name.ToString(), *TypeText);
		return bSet;
	});
}

bool FVerseCodeModelFunction::SetReturnType(const FString& TypeText)
{
	return EditDeclarationVst(*this, [this, &TypeText](Verse::Vst::Node& DeclarationVst)
	{
		const bool bSet = UE::VerseCodeModel::Private::SetFunctionReturnTypeVst(DeclarationVst, TypeText);
		UE_CLOGF(!bSet, LogVerseCodeModel, Log, "Cannot give '%ls' the return type '%ls'.", *Name.ToString(), *TypeText);
		return bSet;
	});
}

TSharedPtr<const FVerseCodeModelMember> FVerseCodeModelFunction::FindCounterpartIn(FVerseCodeModelClass& Class) const
{
	return Class.GetFunction(Name, Signature).Pin();
}

FVerseCodeModelResult FVerseCodeModelFunction::CanChangeSpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd) const
{
	if (GetOwningScope() == nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelFunction", "SpecifierNotHeld", "'{0}' is not a declaration held here, so its text cannot change."), FText::FromName(Name)));
	}

	const FString SpecifierText = LexToString(Specifier);
	if (!CanEditDeclarationVst(*this, [bAdd, &SpecifierText](Verse::Vst::Node& DeclarationVst)
		{
			return EditNameSpecifierVst(DeclarationVst, SpecifierText, bAdd);
		}))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelFunction", "SpecifierNotWritten", "The declaration of '{0}' could not be written with '{1}' changed."),
			FText::FromName(Name), FText::FromString(SpecifierText)));
	}
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelFunction::ApplySpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd)
{
	const FString SpecifierText = LexToString(Specifier);
	const bool bApplied = EditDeclarationVst(*this, [bAdd, &SpecifierText](Verse::Vst::Node& DeclarationVst)
	{
		return EditNameSpecifierVst(DeclarationVst, SpecifierText, bAdd);
	});

	return bApplied ? FVerseCodeModelResult::Ok() : FVerseCodeModelResult::Refused(FText::Format(
		NSLOCTEXT("VerseCodeModelFunction", "SpecifierNotWritten", "The declaration of '{0}' could not be written with '{1}' changed."),
		FText::FromName(Name), FText::FromString(SpecifierText)));
}

/** A body's statements printed flat and joined, the same whatever column the declaration sat at; a block's clause cannot print on its own. */
static FString FlatBodyText(const Verse::Vst::Node& DeclarationVst)
{
	namespace Private = UE::VerseCodeModel::Private;

	const Verse::Vst::Node* Body = Private::GetFunctionBodyVst(DeclarationVst);
	if (Body == nullptr)
	{
		return FString();
	}
	if (Body->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		return Private::ToFString(Verse::PrettyPrintVst(Body->GetSharedSelf()));
	}

	TArray<FString> Statements;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Statement : Body->GetChildren())
	{
		Statements.Add(Private::ToFString(Verse::PrettyPrintVst(Statement)));
	}
	return FString::Join(Statements, TEXT("\n"));
}

bool FVerseCodeModelFunction::SetBodyText(const FString& NewBodyText)
{
	namespace Private = UE::VerseCodeModel::Private;

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(DeclarationText);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet)) : nullptr;
	const Verse::Vst::TNodePtr<Verse::Vst::Node> Rewritten = Payload != nullptr ? Private::MakeFunctionWithBodyVst(*Payload, NewBodyText) : Verse::Vst::TNodePtr<Verse::Vst::Node>();
	if (Payload == nullptr || !Rewritten.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no body to replace, or the text is not one.", *Name.ToString());
		return false;
	}

	// The same body is not an edit: the declaration keeps its intent and the tree stays the one it has. Compared as
	// syntax printed flat, since the indented print depends on the column the declaration sits at, and as text
	// too, since the flat print leaves comments out.
	if (FlatBodyText(*Payload) == FlatBodyText(*Rewritten) && Private::StripIndentation(Parsed.BodyText) == Private::StripIndentation(NewBodyText))
	{
		return true;
	}

	return SetDeclarationText(Private::ToFString(Verse::PrettyPrintVstWithIndent(Rewritten.AsRef())).TrimStartAndEnd());
}

TOptional<FVerseCodeModelFunctionDeclarationText> FVerseCodeModelFunction::ParseDeclarationText(const FString& Text)
{
	namespace Private = UE::VerseCodeModel::Private;

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet)) : nullptr;
	const Verse::Vst::Node* NameVst = Payload != nullptr ? Private::GetFunctionNameVst(*Payload) : nullptr;
	if (NameVst == nullptr || NameVst->GetElementType() != Verse::Vst::NodeType::Identifier)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The text is not a function declaration.");
		return TOptional<FVerseCodeModelFunctionDeclarationText>();
	}

	const Verse::Vst::Node* ReturnTypeVst = Private::GetFunctionReturnTypeVst(*Payload);

	FVerseCodeModelFunctionDeclarationText Declaration;
	Declaration.Name = Private::ToFString(NameVst->As<Verse::Vst::Identifier>()._OriginalCode);
	Private::GetFunctionNameSpecifiers(*Payload, Declaration.NameSpecifiers);
	Declaration.ParametersText = Private::GetFunctionParametersText(*Payload);
	Private::GetFunctionCallSpecifiers(*Payload, Declaration.CallSpecifiers);
	Declaration.ReturnTypeText = ReturnTypeVst != nullptr
		? Private::ToFString(Verse::PrettyPrintVst(ReturnTypeVst->GetSharedSelf())).TrimStartAndEnd()
		: FString();
	Declaration.BodyText = Private::GetFunctionBodyText(*Payload);
	return Declaration;
}

FString FVerseCodeModelFunction::GetOwnerDisplayName() const
{
	return Name.ToString();
}

UE::Core::FVersePath FVerseCodeModelFunction::GetAccessContextProgramVersePath() const
{
	return UE::VerseCodeModel::Private::GetProgramVersePath(*this);
}

TSharedPtr<FVerseCodeModelBlockExpr> FVerseCodeModelFunction::ReadBodyFromText() const
{
	namespace Private = UE::VerseCodeModel::Private;

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(DeclarationText);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet)) : nullptr;
	return Payload != nullptr && Private::IsFunctionDeclarationVst(*Payload) ? UE::VerseCodeModel::FBodyExtractor::ExtractBodyVst(*Payload) : nullptr;
}

bool FVerseCodeModelFunction::ApplyRenderedBodyText(const FString& RenderedBodyText)
{
	return SetBodyText(RenderedBodyText);
}

void FVerseCodeModelFunction::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	if (const TSharedPtr<const FVerseCodeModelBlockExpr> Current = GetBody().Pin())
	{
		OutChildren.Add(Current.Get());
	}
	AttributeList.GetArgumentNodes(OutChildren);
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelFunction::GetStepTo(const FVerseCodeModelNode& Child) const
{
	// Not through GetBody: a path walk reaches here holding the child raw, and reading the tree again would free a
	// stale one under it. A tree the function withholds is not a child, so a node still held from it has no path.
	if (&Child != GetHeldBody())
	{
		return AttributeList.GetStepToArgument(Child);
	}

	if (!IsBodyCurrent())
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Slot = UE::VerseCodeModel::Slots::Body;
	Step.bImplied = true;
	return Step;
}

void FVerseCodeModelFunction::Reset(FName InName, UE::Core::FVersePath InVersePath)
{
	ResetMember(InName, MoveTemp(InVersePath));

	DeclarationText.Reset();
	Parsed = FVerseCodeModelParsedDeclaration();
	Signature.Reset();
	SetBody(nullptr);
	Implementation = EVerseCodeModelFunctionImplementation::Declared;
}

TOptional<FString> FVerseCodeModelFunction::ExportVerseText() const
{
	FString Text = UE::VerseCodeModel::FWriter::ExportFunctionText(*this);
	return Text.IsEmpty() ? TOptional<FString>() : TOptional<FString>(MoveTemp(Text));
}
