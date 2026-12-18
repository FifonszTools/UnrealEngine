// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelField.h"

#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "Write/VerseCodeModelWrite.h"

/** Whether Field is a `var` of a module: one the model reads, renames and removes, and never declares or retypes. */
static bool IsModuleVar(const FVerseCodeModelField& Field)
{
	return Field.GetStorage() == EVerseCodeModelFieldStorage::Var && CastNode<FVerseCodeModelVerseModule>(Field.GetOwningScope()) != nullptr;
}

static void LogModuleVarNotRetyped(FName Name)
{
	UE_LOGF(LogVerseCodeModel, Log, "'%ls' is a var of a module, whose weak_map type the model does not write: it is renamed or removed only.", *Name.ToString());
}

FVerseCodeModelField::FVerseCodeModelField(FPrivateToken, FName InName, UE::Core::FVersePath InVersePath, TSharedRef<FVerseCodeModelValue> InValue)
	: FVerseCodeModelMember(InName, MoveTemp(InVersePath))
	, Value(MoveTemp(InValue))
{
	SetParentNode(*Value, this);
	VarAccess.Reset(EVerseCodeModelAccess::Public, false);
}

FVerseCodeModelField::~FVerseCodeModelField()
{
	SetParentNode(*Value, nullptr);
}

void FVerseCodeModelField::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	OutChildren.Add(&Value.Get());
	AttributeList.GetArgumentNodes(OutChildren);
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelField::GetStepTo(const FVerseCodeModelNode& Child) const
{
	if (&Child != &Value.Get())
	{
		return AttributeList.GetStepToArgument(Child);
	}

	FVerseCodeModelNodeStep Step;
	Step.Slot = UE::VerseCodeModel::Slots::Value;
	Step.bImplied = true;
	return Step;
}

void FVerseCodeModelField::AttachValue(TSharedRef<FVerseCodeModelValue> InValue)
{
	SetParentNode(*Value, nullptr);
	Value = MoveTemp(InValue);
	SetParentNode(*Value, this);
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelField::GetValue() const
{
	return Value;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelField::GetMutableValue()
{
	return Value;
}

const FVerseCodeModelType& FVerseCodeModelField::GetType() const
{
	return Value->GetDeclaredType();
}

bool FVerseCodeModelField::ChangeType(TSharedRef<FVerseCodeModelValue> NewValue)
{
	if (IsModuleVar(*this))
	{
		LogModuleVarNotRetyped(Name);
		return false;
	}

	if (!UE::VerseCodeModel::Private::CanDeclareValue(NewValue.Get(), Name.ToString()))
	{
		return false;
	}

	// A value of the same type but another kind, an asset reference over an archetype the digest's `external {}` was
	// read as, is a change too.
	if (NewValue->GetDeclaredType() == GetType() && NewValue->GetNodeKind() == Value->GetNodeKind())
	{
		return true;
	}

	// Trap: a message is declared `Name<localizes>:message`, and a save of a declaration the source has rewrites its
	// type and initializer, not the specifiers of its name: the retyped declaration would not compile.
	const bool bIsMessage = GetType() == FVerseCodeModelType::Message();
	const bool bBecomesMessage = NewValue->GetDeclaredType() == FVerseCodeModelType::Message();
	if (!IsDeclarationAdded() && bIsMessage != bBecomesMessage)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot change type %ls message: the declaration is in the source, and its <localizes> is not rewritten. Remove the field and add it again.",
			*Name.ToString(), bBecomesMessage ? TEXT("to") : TEXT("from"));
		return false;
	}

	if (const FVerseCodeModelScope* Scope = GetOwningScope())
	{
		const FVerseCodeModelAccessCheck HoldCheck = UE::VerseCodeModel::Private::CheckHoldAccess(*Scope->GetCodeModel(), Scope->GetVersePath(), NewValue.Get());
		if (!HoldCheck.bAllowed)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot change type: %ls", *Name.ToString(), *HoldCheck.Reason);
			return false;
		}
	}

	ReplaceValue(MoveTemp(NewValue));
	Initializer = EVerseCodeModelFieldInitializer::Declared;
	return true;
}

bool FVerseCodeModelField::SetType(const FVerseCodeModelType& NewType)
{
	if (IsModuleVar(*this))
	{
		LogModuleVarNotRetyped(Name);
		return false;
	}

	if (Initializer != EVerseCodeModelFieldInitializer::Missing)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has an initializer, which is what spells its type: change the value instead.", *Name.ToString());
		return false;
	}

	if (!NewType.IsSupported())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be declared as '%ls', which the model cannot write.", *Name.ToString(), *NewType.ToDisplayText());
		return false;
	}

	if (NewType == GetType())
	{
		return true;
	}

	// A member taken out of its scope has no model left to make a value with.
	const FVerseCodeModelScope* Scope = GetOwningScope();
	if (Scope == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot change type: there is no code model to make a value with.", *Name.ToString());
		return false;
	}

	const FVerseCodeModel& CodeModel = *Scope->GetCodeModel();

	// The type is only named, so what it names has to be readable; nothing is constructed.
	const FVerseCodeModelAccessCheck HoldCheck = UE::VerseCodeModel::Private::CheckHoldAccess(CodeModel, Scope->GetVersePath(), NewType);
	if (!HoldCheck.bAllowed)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot change type: %ls", *Name.ToString(), *HoldCheck.Reason);
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> NewValue = CodeModel.MakeUnauthoredValue(NewType);
	if (!NewValue.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be declared as '%ls': the model has no value for it.", *Name.ToString(), *NewType.ToDisplayText());
		return false;
	}

	ReplaceValue(NewValue.ToSharedRef());
	return true;
}

void FVerseCodeModelField::ReplaceValue(TSharedRef<FVerseCodeModelValue> NewValue)
{
	// The runtime member keeps its source type until a build, so the new value is never written there: the outgoing
	// value's edits are taken back while it is still attached and has an address.
	UE::VerseCodeModel::Private::RevertRuntimeWrites(*Value);
	AttachValue(MoveTemp(NewValue));

	// Only from Keep: a declaration waiting to be inserted or taken out already writes everything the
	// model holds, and stepping it down to Rewrite would have the writer patch a declaration that is not
	// in the source yet.
	if (WriteIntent == EVerseCodeModelWriteIntent::Keep)
	{
		WriteIntent = EVerseCodeModelWriteIntent::Rewrite;
	}
}

bool FVerseCodeModelField::IsModified() const
{
	return WriteIntent != EVerseCodeModelWriteIntent::Keep
		|| !Name.IsEqual(SourceName, ENameCase::CaseSensitive)
		|| Access.IsChanged()
		|| Storage != SourceStorage
		|| VarAccess.IsChanged()
		|| Specifiers != SourceSpecifiers
		|| Initializer != SourceInitializer
		|| AreAttributesChanged()
		|| Value->IsModified();
}

FVerseCodeModelResult FVerseCodeModelField::CanSetStorage(EVerseCodeModelFieldStorage NewStorage) const
{
	if (Origin != EVerseCodeModelMemberOrigin::Declared || WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelField", "StorageNotHere", "'{0}' does not declare its own storage here."), FText::FromName(Name)));
	}

	const FVerseCodeModelClass* OwnerClass = GetOwningClass();
	if (NewStorage == EVerseCodeModelFieldStorage::Var
		&& OwnerClass != nullptr && OwnerClass->GetClassKind() == EVerseCodeModelClassKind::Struct)
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelField", "StructMemberNotVar", "'{0}' belongs to a struct, whose members cannot be var."), FText::FromName(Name)));
	}

	// The compiler's ValidateModuleScopedVarDef: a module-scoped var must have a weak_map type keyed by session or
	// player, which no declared type the model writes is.
	if (NewStorage != Storage && CastNode<FVerseCodeModelVerseModule>(GetOwningScope()) != nullptr)
	{
		return NewStorage == EVerseCodeModelFieldStorage::Var
			? FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelField", "ModuleMemberNotVar", "'{0}' belongs to a module, whose vars must have a weak_map type keyed by session or player, which the model does not declare."), FText::FromName(Name)))
			: FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelField", "ModuleVarStaysVar", "'{0}' is a var of a module, which the model renames or removes only."), FText::FromName(Name)));
	}

	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModelField::SetStorage(EVerseCodeModelFieldStorage NewStorage)
{
	if (const FVerseCodeModelResult Check = CanSetStorage(NewStorage); !Check)
	{
		UE_LOGF(LogVerseCodeModel, Log, "%ls", *Check.Reason.ToString());
		return false;
	}

	Storage = NewStorage;
	if (Storage == EVerseCodeModelFieldStorage::Value)
	{
		ClearVarAccess();
	}
	return true;
}

bool FVerseCodeModelField::SetVarAccess(const FVerseCodeModelAccessSpecifier& NewAccess)
{
	if (Origin != EVerseCodeModelMemberOrigin::Declared || WriteIntent == EVerseCodeModelWriteIntent::Remove || Storage != EVerseCodeModelFieldStorage::Var)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' does not declare a var of its own here.", *Name.ToString());
		return false;
	}

	if (IsModuleVar(*this))
	{
		LogModuleVarNotRetyped(Name);
		return false;
	}

	if (!CanStateAccessLevel(NewAccess.GetLevel()))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The var of '%ls' cannot be given a '%ls' access level from here.", *Name.ToString(), *NewAccess.ToText());
		return false;
	}

	VarAccess.SetSpecifier(NewAccess);
	VarAccess.SetExplicit(true);
	return true;
}

bool FVerseCodeModelField::ClearVarAccess()
{
	if (Origin != EVerseCodeModelMemberOrigin::Declared || WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' does not declare a var of its own here.", *Name.ToString());
		return false;
	}

	VarAccess.SetExplicit(false);
	// What uLang gives a var that states none (CDataDefinition::DerivedVarAccessLevel).
	VarAccess.SetSpecifier(EVerseCodeModelAccess::Public);
	return true;
}

TSharedPtr<const FVerseCodeModelMember> FVerseCodeModelField::FindCounterpartIn(FVerseCodeModelClass& Class) const
{
	return Class.GetMutableField(Name).Pin();
}

const FVerseCodeModelClass* FVerseCodeModelField::FindConcreteImplementorWithoutValue(const FVerseCodeModelField* Ignored) const
{
	const FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return nullptr;
	}

	TArray<TSharedPtr<FVerseCodeModelClass>> Implementors;
	TArray<FImplementorOverride> Overrides;
	GatherImplementorOverrides(Implementors, Overrides);
	Overrides.RemoveAll([Ignored](const FImplementorOverride& Override) { return Override.Member == Ignored; });
	for (const TSharedPtr<FVerseCodeModelClass>& Implementor : Implementors)
	{
		if (!Implementor->HasSpecifier(EVerseCodeModelClassSpecifier::Concrete))
		{
			continue;
		}

		TArray<UE::Core::FVersePath> SupertypeVersePaths;
		CodeModel->Query().GatherSupertypes(Implementor->GetVersePath(), SupertypeVersePaths);
		const bool bOverridden = Overrides.ContainsByPredicate([&Implementor, &SupertypeVersePaths](const FImplementorOverride& Override)
			{
				return Override.Class == Implementor.Get() || SupertypeVersePaths.Contains(Override.Class->GetVersePath());
			});
		if (!bOverridden)
		{
			return Implementor.Get();
		}
	}
	return nullptr;
}

FVerseCodeModelResult FVerseCodeModelField::CanChangeSpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd) const
{
	if (bAdd && Specifier == EVerseCodeModelMemberSpecifier::Final)
	{
		const bool bWritesValue = Initializer == EVerseCodeModelFieldInitializer::Declared
			|| (SourceInitializer == EVerseCodeModelFieldInitializer::Missing && Value->IsEdited());
		if (!bHasAccessors && !bWritesValue)
		{
			return FVerseCodeModelResult::Refused(FText::Format(
				NSLOCTEXT("VerseCodeModelField", "FinalNeedsValue", "'{0}' has no value, and a final field must have one."), FText::FromName(Name)));
		}
	}

	const FVerseCodeModelProgramReader* Reader = nullptr;
	if (UE::VerseCodeModel::FWriter::FindHeldOwningScope(*this, Reader) == nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "FinalNotHeld", "'{0}' is held by no open class, so its declaration cannot be written."), FText::FromName(Name)));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelField::CanChangeInitializer(EVerseCodeModelFieldInitializer NewInitializer) const
{
	if (Origin != EVerseCodeModelMemberOrigin::Declared || WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "InitializerNotHere", "'{0}' does not declare its own member here."), FText::FromName(Name)));
	}
	if (bHasAccessors)
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "InitializerAccessors", "'{0}' is read and written through accessors, so it has no value to give."), FText::FromName(Name)));
	}
	if (NewInitializer == Initializer)
	{
		return FVerseCodeModelResult::Refused(NewInitializer == EVerseCodeModelFieldInitializer::Declared
			? FText::Format(NSLOCTEXT("VerseCodeModelField", "AlreadyInitialized", "'{0}' already has a value."), FText::FromName(Name))
			: FText::Format(NSLOCTEXT("VerseCodeModelField", "NotInitialized", "'{0}' has no value."), FText::FromName(Name)));
	}
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelField::CanRemoveInitializer() const
{
	if (const FVerseCodeModelResult Check = CanChangeInitializer(EVerseCodeModelFieldInitializer::Missing); !Check)
	{
		return Check;
	}
	if (GetOwningClass() == nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "ModuleNeedsInitializer", "'{0}' belongs to a module, whose members must have a value."), FText::FromName(Name)));
	}
	if (IsFinal())
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "InitializerFinal", "'{0}' is final, so it must have a value."), FText::FromName(Name)));
	}
	if (GetOwningClass()->HasSpecifier(EVerseCodeModelClassSpecifier::Concrete))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "InitializerConcrete", "'{0}' belongs to a concrete class, whose fields must have a value."), FText::FromName(Name)));
	}
	if (const FVerseCodeModelClass* Implementor = FindConcreteImplementorWithoutValue(nullptr))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "InitializerConcreteImplementor", "'{0}' is inherited by concrete '{1}', whose fields must have a value."),
			FText::FromName(Name), Implementor->GetVersePath().AsText()));
	}
	// Save removes only a source `= value`; an edited value on a declaration without one would still be written.
	if (SourceInitializer == EVerseCodeModelFieldInitializer::Missing && Value->IsEdited())
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "InitializerEdited", "'{0}' was given a value since it was read: undo that instead."), FText::FromName(Name)));
	}
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelField::RemoveInitializer()
{
	FVerseCodeModelResult Check = CanRemoveInitializer();
	if (Check)
	{
		Initializer = EVerseCodeModelFieldInitializer::Missing;
	}
	return Check;
}

FVerseCodeModelResult FVerseCodeModelField::CanAddInitializer() const
{
	if (const FVerseCodeModelResult Check = CanChangeInitializer(EVerseCodeModelFieldInitializer::Declared); !Check)
	{
		return Check;
	}
	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value.Get());
		Value->IsA<FVerseCodeModelUnsupportedValue>() || Value->IsA<FVerseCodeModelUnknownDefaultValue>()
		|| (Archetype != nullptr && !Archetype->CanInstantiate()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			NSLOCTEXT("VerseCodeModelField", "InitializerNoDefault", "'{0}' is of a type the model has no default value for."), FText::FromName(Name)));
	}
	if (const FVerseCodeModelResult CanDeclare = UE::VerseCodeModel::Private::CanDeclareValue(Value.Get(), Name.ToString()); !CanDeclare)
	{
		return CanDeclare;
	}
	if (const FVerseCodeModelScope* Scope = GetOwningScope())
	{
		const FVerseCodeModelAccessCheck HoldCheck = UE::VerseCodeModel::Private::CheckHoldAccess(*Scope->GetCodeModel(), Scope->GetVersePath(), Value.Get());
		if (!HoldCheck.bAllowed)
		{
			return FVerseCodeModelResult::Refused(FText::Format(
				NSLOCTEXT("VerseCodeModelField", "InitializerNotAccessible", "'{0}' cannot be given its value: {1}"), FText::FromName(Name), FText::FromString(HoldCheck.Reason)));
		}
	}
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelField::AddInitializer()
{
	FVerseCodeModelResult Check = CanAddInitializer();
	if (Check)
	{
		Initializer = EVerseCodeModelFieldInitializer::Declared;
	}
	return Check;
}

void FVerseCodeModelField::Reset(FName InName, UE::Core::FVersePath InVersePath, TSharedRef<FVerseCodeModelValue> InValue)
{
	ResetMember(InName, MoveTemp(InVersePath));
	AttachValue(MoveTemp(InValue));

	Storage = EVerseCodeModelFieldStorage::Value;
	SourceStorage = EVerseCodeModelFieldStorage::Value;
	VarAccess.Reset(EVerseCodeModelAccess::Public, false);
	Initializer = EVerseCodeModelFieldInitializer::Declared;
	SourceInitializer = EVerseCodeModelFieldInitializer::Declared;
	bHasAccessors = false;
	OverriddenValue.Reset();
}

TOptional<FString> FVerseCodeModelField::ExportVerseText() const
{
	FString Text = UE::VerseCodeModel::FWriter::ExportFieldText(*this);
	return Text.IsEmpty() ? TOptional<FString>() : TOptional<FString>(MoveTemp(Text));
}
