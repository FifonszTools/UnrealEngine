// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseValueHandle.h"

#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Types/VerseCodeModelPath.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseEditScope.h"

#define LOCTEXT_NAMESPACE "VerseValueHandle"

namespace UE::VerseCodeModel::Transactions::Private
{

/** A field stands for its value: the path to a field's value is the path to the field, the Value slot being implied. */
static const FVerseCodeModelValue* AsValue(const FVerseCodeModelNode* Node)
{
	if (const FVerseCodeModelField* Field = CastNode<FVerseCodeModelField>(Node))
	{
		return Field->GetValue().Pin().Get();
	}
	return CastNode<FVerseCodeModelValue>(Node);
}

static FVerseCodeModelValue* AsMutableValue(FVerseCodeModelNode* Node)
{
	if (FVerseCodeModelField* Field = CastNode<FVerseCodeModelField>(Node))
	{
		return Field->GetMutableValue().Pin().Get();
	}
	return CastNode<FVerseCodeModelValue>(Node);
}

static FName GetFieldName(const FVerseCodeModelNodePath& Path)
{
	return Path.Steps.IsEmpty() || Path.Steps[0].IsIndex() ? NAME_None : Path.Steps[0].Slot;
}

/** The value under Value that Steps names; null where a step names nothing. */
static const FVerseCodeModelValue* Descend(const FVerseCodeModelValue* Value, TConstArrayView<FVerseCodeModelNodeStep> Steps)
{
	for (const FVerseCodeModelNodeStep& Step : Steps)
	{
		const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(Value);
		if (Composite == nullptr)
		{
			return nullptr;
		}
		Value = (Step.IsIndex() ? Composite->GetElementValue(Step.Index) : Composite->GetElementValueByName(Step.Slot)).Pin().Get();
	}
	return Value;
}

static FText DescribeKind(EVerseCodeModelNodeKind Kind)
{
	return FText::FromString(LexToString(Kind));
}

static FText MakeWrongKindReason(const FVerseCodeModelValue& Value, EVerseCodeModelNodeKind Expected)
{
	return FText::Format(LOCTEXT("WrongKind", "The value is {0}, not {1}."), DescribeKind(Value.GetNodeKind()), DescribeKind(Expected));
}

template <typename TValueClass>
static EVerseHandleResult ReadLiteral(const FVerseCodeModelValue* Value, typename TValueClass::FValueType& OutValue)
{
	if (Value == nullptr)
	{
		return EVerseHandleResult::Stale;
	}

	const TValueClass* Literal = CastNode<TValueClass>(Value);
	if (Literal == nullptr)
	{
		return EVerseHandleResult::WrongKind;
	}

	OutValue = Literal->GetValue();
	return EVerseHandleResult::Ok;
}

} // namespace UE::VerseCodeModel::Transactions::Private

const TCHAR* LexToString(EVerseHandleResult Result)
{
	switch (Result)
	{
	case EVerseHandleResult::Ok:
		return TEXT("Ok");
	case EVerseHandleResult::Stale:
		return TEXT("Stale");
	case EVerseHandleResult::WrongKind:
		return TEXT("WrongKind");
	case EVerseHandleResult::ReadOnly:
		return TEXT("ReadOnly");
	case EVerseHandleResult::Refused:
		return TEXT("Refused");
	}
	return TEXT("Unknown");
}

FVerseValueHandle::FVerseValueHandle(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, FVerseCodeModelNodePath InPath)
	: Transactions(InTransactions)
	, Path(MoveTemp(InPath))
{
}

FVerseValueHandle FVerseValueHandle::MakeField(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, const UE::Core::FVersePath& ClassVersePath, FName FieldName)
{
	FVerseCodeModelNodePath FieldPath;
	FieldPath.RootVersePath = ClassVersePath;
	FieldPath.Steps.AddDefaulted_GetRef().Slot = FieldName;
	return FVerseValueHandle(InTransactions, MoveTemp(FieldPath));
}

FVerseValueHandle::FResolved FVerseValueHandle::Resolve() const
{
	FResolved Resolved;
	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	if (!PinnedTransactions.IsValid() || Path.Steps.IsEmpty())
	{
		return Resolved;
	}

	Resolved.Class = PinnedTransactions->GetCodeModel().FindClass(Path.RootVersePath).Pin();
	Resolved.Value = Resolved.Class.IsValid() ? UE::VerseCodeModel::Transactions::Private::AsValue(Resolved.Class->FindDescendant(Path)) : nullptr;
	return Resolved;
}

FVerseCodeModelValue* FVerseValueHandle::ResolveMutable(FVerseEditScope& Scope) const
{
	using namespace UE::VerseCodeModel::Transactions::Private;

	if (FVerseCodeModelValue* Value = AsMutableValue(Scope.FindMutable(Path)))
	{
		return Value;
	}

	// The path reaches the supertype's node: overriding the field gives the class one of its own to write.
	FVerseCodeModelClass* Class = Scope.GetMutableClass(Path.RootVersePath);
	const FName FieldName = GetFieldName(Path);
	if (Class == nullptr || FieldName.IsNone() || !Class->IsFieldInherited(FieldName))
	{
		return nullptr;
	}

	if (!Scope.Check(Class->RequestFieldOverride(FieldName)))
	{
		return nullptr;
	}
	return AsMutableValue(Scope.FindMutable(Path));
}

EVerseHandleResult FVerseValueHandle::Report(EVerseHandleResult Result, const FText& Reason, FText* OutRefusal)
{
	if (OutRefusal != nullptr)
	{
		*OutRefusal = Result == EVerseHandleResult::Ok ? FText::GetEmpty() : Reason;
	}
	return Result;
}

EVerseHandleResult FVerseValueHandle::Edit(const FText& Description, EVerseCodeModelNodeKind ExpectedKind, TFunctionRef<bool(FVerseCodeModelValue&, FVerseEditScope&)> Write, FText* OutRefusal) const
{
	using namespace UE::VerseCodeModel::Transactions::Private;

	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	const FResolved Resolved = Resolve();
	if (!PinnedTransactions.IsValid() || Resolved.Value == nullptr)
	{
		return Report(EVerseHandleResult::Stale, FText::Format(LOCTEXT("Stale", "'{0}' names no value now."), FText::FromString(Path.ToString())), OutRefusal);
	}
	if (ExpectedKind != EVerseCodeModelNodeKind::Count && Resolved.Value->GetNodeKind() != ExpectedKind)
	{
		return Report(EVerseHandleResult::WrongKind, MakeWrongKindReason(*Resolved.Value, ExpectedKind), OutRefusal);
	}
	if (!IsEditable())
	{
		return Report(EVerseHandleResult::ReadOnly, FText::Format(LOCTEXT("ReadOnly", "'{0}' takes no write now."), FText::FromString(Path.ToString())), OutRefusal);
	}

	FVerseEditScope Scope(PinnedTransactions.ToSharedRef(), Path.RootVersePath, Description);
	FVerseCodeModelValue* Value = ResolveMutable(Scope);
	// Fail keeps the first reason given, so these only stand in for a refusal that gave none.
	if (Value == nullptr)
	{
		Scope.Fail(FText::Format(LOCTEXT("NotWritable", "'{0}' cannot be written in this class."), FText::FromString(Path.ToString())));
		return Report(EVerseHandleResult::Refused, Scope.GetRefusal(), OutRefusal);
	}

	if (!Write(*Value, Scope))
	{
		Scope.Fail(LOCTEXT("WriteRefused", "The model refused the edit."));
		return Report(EVerseHandleResult::Refused, Scope.GetRefusal(), OutRefusal);
	}
	return Report(EVerseHandleResult::Ok, FText::GetEmpty(), OutRefusal);
}

bool FVerseValueHandle::IsValid() const
{
	return Resolve().Value != nullptr;
}

TOptional<EVerseCodeModelNodeKind> FVerseValueHandle::GetKind() const
{
	const FResolved Resolved = Resolve();
	return Resolved.Value != nullptr ? Resolved.Value->GetNodeKind() : TOptional<EVerseCodeModelNodeKind>();
}

FString FVerseValueHandle::GetDisplayString() const
{
	const FResolved Resolved = Resolve();
	return Resolved.Value != nullptr ? Resolved.Value->ToDisplayString() : FString();
}

bool FVerseValueHandle::IsEditable() const
{
	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	const FResolved Resolved = Resolve();
	if (!PinnedTransactions.IsValid() || Resolved.Value == nullptr || Resolved.Value->IsA<FVerseCodeModelUnsupportedValue>()
		|| PinnedTransactions->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		return false;
	}

	// What the model refuses whatever the value: a declaration on its way out, one with accessors, and a name two
	// members answer to, which no write can tell apart. Whether the file may be written is the save's question.
	const FName FieldName = UE::VerseCodeModel::Transactions::Private::GetFieldName(Path);
	const TSharedPtr<const FVerseCodeModelField> Field = Resolved.Class->GetField(FieldName).Pin();
	return Field.IsValid() && !Field->IsDeclarationRemoved() && !Field->HasAccessors() && !Resolved.Class->IsNameAmbiguous(FieldName);
}

EVerseHandleResult FVerseValueHandle::GetValue(bool& OutValue) const
{
	return UE::VerseCodeModel::Transactions::Private::ReadLiteral<FVerseCodeModelLogicValue>(Resolve().Value, OutValue);
}

EVerseHandleResult FVerseValueHandle::GetValue(int64& OutValue) const
{
	return UE::VerseCodeModel::Transactions::Private::ReadLiteral<FVerseCodeModelIntValue>(Resolve().Value, OutValue);
}

EVerseHandleResult FVerseValueHandle::GetValue(double& OutValue) const
{
	return UE::VerseCodeModel::Transactions::Private::ReadLiteral<FVerseCodeModelFloatValue>(Resolve().Value, OutValue);
}

EVerseHandleResult FVerseValueHandle::GetValue(FString& OutValue) const
{
	return UE::VerseCodeModel::Transactions::Private::ReadLiteral<FVerseCodeModelStringValue>(Resolve().Value, OutValue);
}

EVerseHandleResult FVerseValueHandle::GetValue(UE::Core::FVersePath& OutValue) const
{
	const FResolved Resolved = Resolve();
	if (Resolved.Value == nullptr)
	{
		return EVerseHandleResult::Stale;
	}

	const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(Resolved.Value);
	if (Reference == nullptr)
	{
		return EVerseHandleResult::WrongKind;
	}

	OutValue = Reference->GetReferencedVersePath();
	return EVerseHandleResult::Ok;
}

EVerseHandleResult FVerseValueHandle::SetValue(bool NewValue, FText* OutRefusal) const
{
	return Edit(LOCTEXT("SetValueTransaction", "Set Verse Value"), FVerseCodeModelLogicValue::StaticKind, [NewValue](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelLogicValue&>(Value).SetValue(NewValue));
	}, OutRefusal);
}

EVerseHandleResult FVerseValueHandle::SetValue(int64 NewValue, FText* OutRefusal) const
{
	return Edit(LOCTEXT("SetValueTransaction", "Set Verse Value"), FVerseCodeModelIntValue::StaticKind, [NewValue](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelIntValue&>(Value).SetValue(NewValue));
	}, OutRefusal);
}

EVerseHandleResult FVerseValueHandle::SetValue(double NewValue, FText* OutRefusal) const
{
	return Edit(LOCTEXT("SetValueTransaction", "Set Verse Value"), FVerseCodeModelFloatValue::StaticKind, [NewValue](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelFloatValue&>(Value).SetValue(NewValue));
	}, OutRefusal);
}

EVerseHandleResult FVerseValueHandle::SetValue(const FString& NewValue, FText* OutRefusal) const
{
	return Edit(LOCTEXT("SetValueTransaction", "Set Verse Value"), FVerseCodeModelStringValue::StaticKind, [&NewValue](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelStringValue&>(Value).SetValue(NewValue));
	}, OutRefusal);
}

EVerseHandleResult FVerseValueHandle::SetValue(const UE::Core::FVersePath& NewValue, FText* OutRefusal) const
{
	return Edit(LOCTEXT("SetValueTransaction", "Set Verse Value"), FVerseCodeModelReferenceValue::StaticKind, [&NewValue](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelReferenceValue&>(Value).SetReferencedVersePath(NewValue));
	}, OutRefusal);
}

const FVerseCodeModelValue* FVerseValueHandle::FindInheritedCounterpart(const FResolved& Resolved) const
{
	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	const FName FieldName = UE::VerseCodeModel::Transactions::Private::GetFieldName(Path);
	const TSharedPtr<const FVerseCodeModelField> Field = Resolved.Class.IsValid() && !FieldName.IsNone() ? Resolved.Class->GetField(FieldName).Pin() : nullptr;
	if (!PinnedTransactions.IsValid() || !Field.IsValid() || Field->GetOrigin() != EVerseCodeModelMemberOrigin::Override || Field->GetOwningClass() != Resolved.Class.Get())
	{
		return nullptr;
	}

	const TSharedPtr<const FVerseCodeModelField> Overridden = PinnedTransactions->GetCodeModel().FindField(Field->GetOverriddenVersePath()).Pin();
	return Overridden.IsValid()
		? UE::VerseCodeModel::Transactions::Private::Descend(Overridden->GetValue().Pin().Get(), TConstArrayView<FVerseCodeModelNodeStep>(Path.Steps).RightChop(1))
		: nullptr;
}

bool FVerseValueHandle::DiffersFromDefault() const
{
	const FResolved Resolved = Resolve();
	if (Resolved.Value == nullptr)
	{
		return false;
	}

	const FName FieldName = UE::VerseCodeModel::Transactions::Private::GetFieldName(Path);
	const TSharedPtr<const FVerseCodeModelField> Field = Resolved.Class.IsValid() && !FieldName.IsNone() ? Resolved.Class->GetField(FieldName).Pin() : nullptr;
	const bool bIsOwnOverride = Field.IsValid() && Field->GetOrigin() == EVerseCodeModelMemberOrigin::Override && Field->GetOwningClass() == Resolved.Class.Get();
	if (!bIsOwnOverride)
	{
		return false;
	}

	const FVerseCodeModelValue* Inherited = FindInheritedCounterpart(Resolved);
	return Inherited == nullptr || !Inherited->Equals(*Resolved.Value);
}

EVerseHandleResult FVerseValueHandle::ResetToDefault(FText* OutRefusal) const
{
	const FResolved Resolved = Resolve();
	const FVerseCodeModelValue* Inherited = Resolved.Value != nullptr ? FindInheritedCounterpart(Resolved) : nullptr;
	const FName FieldName = UE::VerseCodeModel::Transactions::Private::GetFieldName(Path);
	if (Resolved.Value != nullptr && Inherited == nullptr)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Resolved.Class->GetField(FieldName).Pin();
		if (Field.IsValid() && Field->GetOwningClass() != Resolved.Class.Get())
		{
			return Report(EVerseHandleResult::Refused, LOCTEXT("NotOverridden", "The class inherits this value as it is, so there is nothing to reset."), OutRefusal);
		}
		return Report(EVerseHandleResult::Refused, LOCTEXT("NoDefault", "The class declares this value itself, so it has no inherited default to go back to."), OutRefusal);
	}

	if (Path.Steps.Num() == 1)
	{
		return Edit(LOCTEXT("ResetTransaction", "Reset Verse Value"), EVerseCodeModelNodeKind::Count, [this, FieldName](FVerseCodeModelValue&, FVerseEditScope& Scope)
		{
			FVerseCodeModelClass* Class = Scope.GetMutableClass(Path.RootVersePath);
			return Class != nullptr && Scope.Check(Class->ClearFieldOverride(FieldName));
		}, OutRefusal);
	}

	if (const FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(Inherited))
	{
		return SetValue(Int->GetValue(), OutRefusal);
	}
	if (const FVerseCodeModelFloatValue* Float = CastNode<FVerseCodeModelFloatValue>(Inherited))
	{
		return SetValue(Float->GetValue(), OutRefusal);
	}
	if (const FVerseCodeModelStringValue* String = CastNode<FVerseCodeModelStringValue>(Inherited))
	{
		return SetValue(String->GetValue(), OutRefusal);
	}
	if (const FVerseCodeModelLogicValue* Logic = CastNode<FVerseCodeModelLogicValue>(Inherited))
	{
		return SetValue(Logic->GetValue(), OutRefusal);
	}
	if (const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(Inherited))
	{
		return SetValue(Reference->GetReferencedVersePath(), OutRefusal);
	}

	return Report(Resolved.Value == nullptr ? EVerseHandleResult::Stale : EVerseHandleResult::Refused,
		LOCTEXT("ResetComposite", "Only a whole field or a single literal under it can be reset."), OutRefusal);
}

FVerseValueHandle FVerseValueHandle::GetChild(FName MemberName) const
{
	FVerseValueHandle Child = *this;
	Child.Path.Steps.AddDefaulted_GetRef().Slot = MemberName;
	return Child;
}

FVerseValueHandle FVerseValueHandle::GetElement(int32 Index) const
{
	FVerseValueHandle Element = *this;
	Element.Path.Steps.AddDefaulted_GetRef().Index = Index;
	return Element;
}

int32 FVerseValueHandle::GetNumElements() const
{
	const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(Resolve().Value);
	return Composite != nullptr ? Composite->GetElementNum() : INDEX_NONE;
}

FName FVerseValueHandle::GetChildName(int32 Index) const
{
	const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Resolve().Value);
	return Archetype != nullptr && Index >= 0 && Index < Archetype->GetElementNum() ? Archetype->GetElementName(Index) : NAME_None;
}

EVerseHandleResult FVerseValueHandle::InsertElement(int32 Index, FText* OutRefusal) const
{
	return Edit(LOCTEXT("InsertElementTransaction", "Add Verse Array Element"), FVerseCodeModelArrayValue::StaticKind, [Index](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelArrayValue&>(Value).InsertElement(Index));
	}, OutRefusal);
}

EVerseHandleResult FVerseValueHandle::AddElement(FText* OutRefusal) const
{
	return InsertElement(FMath::Max(GetNumElements(), 0), OutRefusal);
}

EVerseHandleResult FVerseValueHandle::RemoveElement(int32 Index, FText* OutRefusal) const
{
	return Edit(LOCTEXT("RemoveElementTransaction", "Remove Verse Array Element"), FVerseCodeModelArrayValue::StaticKind, [Index](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelArrayValue&>(Value).RemoveElementAt(Index));
	}, OutRefusal);
}

EVerseHandleResult FVerseValueHandle::MoveElement(int32 FromIndex, int32 ToIndex, FText* OutRefusal) const
{
	return Edit(LOCTEXT("MoveElementTransaction", "Move Verse Array Element"), FVerseCodeModelArrayValue::StaticKind, [FromIndex, ToIndex](FVerseCodeModelValue& Value, FVerseEditScope& Scope)
	{
		return Scope.Check(static_cast<FVerseCodeModelArrayValue&>(Value).MoveElement(FromIndex, ToIndex));
	}, OutRefusal);
}

#undef LOCTEXT_NAMESPACE
