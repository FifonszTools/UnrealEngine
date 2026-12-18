// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelMember.h"

#include "Api/VerseCodeModelValidation.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelMember"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelMember)

FVerseCodeModelMember::FVerseCodeModelMember(FName InName, UE::Core::FVersePath InVersePath)
	: Name(InName)
	, SourceName(InName)
	, VersePath(MoveTemp(InVersePath))
{
}

FVerseCodeModelMember::~FVerseCodeModelMember()
{
	ReleaseAttributeArguments();
}

void FVerseCodeModelMember::HoldAttributeArguments()
{
	AttributeList.ForEachArgument([this](FVerseCodeModelValue& Argument) { SetParentNode(Argument, this); });
}

void FVerseCodeModelMember::ReleaseAttributeArguments()
{
	AttributeList.ForEachArgument([](FVerseCodeModelValue& Argument) { SetParentNode(Argument, nullptr); });
}

FName FVerseCodeModelMember::GetName() const
{
	return Name;
}

const UE::Core::FVersePath& FVerseCodeModelMember::GetVersePath() const
{
	return VersePath;
}

UE::Core::FVersePath FVerseCodeModelMember::GetSourceVersePath() const
{
	if (WriteIntent == EVerseCodeModelWriteIntent::Insert)
	{
		return UE::Core::FVersePath();
	}

	// A renamed class's members are still compiled under its source path.
	const FVerseCodeModelClass* Owner = GetOwningClass();
	const UE::Core::FVersePath& OwnerSourceVersePath = Owner != nullptr ? Owner->GetSourceVersePath() : UE::Core::FVersePath();
	return MakeChildVersePath(OwnerSourceVersePath.IsValid() ? OwnerSourceVersePath : GetVersePathParent(VersePath), SourceName);
}

bool FVerseCodeModelMember::IsAtVersePath(const UE::Core::FVersePath& InVersePath) const
{
	return InVersePath == VersePath || InVersePath == GetSourceVersePath();
}

EVerseCodeModelMemberOrigin FVerseCodeModelMember::GetOrigin() const
{
	return Origin;
}

const FVerseCodeModelAccess& FVerseCodeModelMember::GetAccess() const
{
	return Access;
}

bool FVerseCodeModelMember::IsAccessEditable() const
{
	if (Origin != EVerseCodeModelMemberOrigin::Declared || IsDeclarationRemoved())
	{
		return false;
	}

	return CanStateAccessLevel(Access.GetLevel());
}

bool FVerseCodeModelMember::CanStateAccessLevel(EVerseCodeModelAccess Level) const
{
	const FVerseCodeModelScope* Scope = GetOwningScope();
	return Scope != nullptr ? Scope->CanStateAccessLevel(Level) : FVerseCodeModelAccess::CanRewrite(Level);
}

FVerseCodeModelResult FVerseCodeModelMember::CanSetAccess(const FVerseCodeModelAccessSpecifier& NewAccess) const
{
	if (!IsAccessEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("MemberAccessNotHere", "'{0}' does not declare its own access level here."), FText::FromName(Name)));
	}

	if (!CanStateAccessLevel(NewAccess.GetLevel()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("MemberAccessLevelNotGiven", "'{0}' cannot be given a '{1}' access level from here."), FText::FromName(Name), FText::FromString(NewAccess.ToText())));
	}

	const FVerseCodeModelClass* OwnerClass = GetOwningClass();
	if (OwnerClass != nullptr && OwnerClass->GetClassKind() == EVerseCodeModelClassKind::Struct && NewAccess.GetLevel() != EVerseCodeModelAccess::Public)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("StructMemberPublic", "'{0}' belongs to a struct, whose members can only be public."), FText::FromName(Name)));
	}

	// The compiler's GetAccessLevelFromAttributes: private and protected are only allowed inside classes and interfaces.
	if (CastNode<FVerseCodeModelVerseModule>(GetOwningScope()) != nullptr
		&& (NewAccess.GetLevel() == EVerseCodeModelAccess::Private || NewAccess.GetLevel() == EVerseCodeModelAccess::Protected))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleMemberAccess", "'{0}' is a definition of a module, which cannot be {1}: that level is only allowed inside classes and interfaces."), FText::FromName(Name), FText::FromString(NewAccess.ToText())));
	}

	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModelMember::SetAccess(const FVerseCodeModelAccessSpecifier& NewAccess)
{
	if (const FVerseCodeModelResult Check = CanSetAccess(NewAccess); !Check)
	{
		UE_LOGF(LogVerseCodeModel, Log, "%ls", *Check.Reason.ToString());
		return false;
	}

	Access.SetSpecifier(NewAccess);
	// The save writes any level other than the source's, and a build reads back a written level as stated.
	Access.SetExplicit(Access.IsExplicitInSource() || !(NewAccess == Access.GetSourceSpecifier()));
	return true;
}

const UE::Core::FVersePath& FVerseCodeModelMember::GetOverriddenVersePath() const
{
	return OverriddenVersePath;
}

bool FVerseCodeModelMember::IsOverrideOf(const FVerseCodeModelMember& Overridden) const
{
	// Either path: an implementor extracted after the overridden member was renamed points at its compiled path.
	return Origin == EVerseCodeModelMemberOrigin::Override && Overridden.IsAtVersePath(OverriddenVersePath);
}

FVerseCodeModelResult FVerseCodeModelMember::CanAddAttribute(const UE::Core::FVersePath& AttributeClassVersePath) const
{
	const FText NameText = FText::FromName(Name);
	if (!AreAttributesEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("TakesNoAttributeHere", "'{0}' does not take attributes here."), NameText));
	}

	if (!AttributeClassVersePath.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeNamesNoPath", "An attribute of '{0}' names no Verse path."), NameText));
	}

	if (AttributeList.HasNamed(AttributeClassVersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyHasAttribute", "'{0}' already has '{1}'."), NameText, AttributeClassVersePath.AsText()));
	}

	const FVerseCodeModel* CodeModel = GetCodeModel();
	const FVerseCodeModelScope* OwningScope = GetOwningScope();
	if (CodeModel == nullptr || OwningScope == nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeOnDetachedMember", "'{0}' is in no class, so nothing says which attributes it may take."), NameText));
	}

	const FVerseCodeModelAccessCheck Check = CodeModel->Validation().CanApplyMemberAttribute(OwningScope->GetVersePath(), GetNodeKind(), AttributeClassVersePath);
	if (!Check.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("CannotTakeAttribute", "'{0}' cannot take '{1}': {2}"), NameText, AttributeClassVersePath.AsText(), FText::FromString(Check.Reason)));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelMember::AddAttribute(UE::Core::FVersePath AttributeVersePath, TOptional<FString> Argument)
{
	const FText NameText = FText::FromName(Name);
	if (!AreAttributesEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("TakesNoAttributeHere", "'{0}' does not take attributes here."), NameText));
	}

	if (!AttributeVersePath.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeNamesNoPath", "An attribute of '{0}' names no Verse path."), NameText));
	}

	ReleaseAttributeArguments();
	AttributeList.AddNamed(MoveTemp(AttributeVersePath), MoveTemp(Argument));
	HoldAttributeArguments();
	return FVerseCodeModelResult::Ok();
}

TVerseCodeModelNodeResult<FVerseCodeModelValue> FVerseCodeModelMember::AddAttribute(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments)
{
	FVerseCodeModelResult Result = CanAddAttribute(AttributeClassVersePath);
	if (!Result)
	{
		return Result;
	}

	ReleaseAttributeArguments();
	const FVerseCodeModelAttribute* Added = AttributeList.Add(AttributeClassVersePath, Arguments, FText::FromName(Name), Result);
	HoldAttributeArguments();
	if (Added == nullptr)
	{
		return Result;
	}

	return Added->Value.ToSharedRef();
}

FVerseCodeModelResult FVerseCodeModelMember::CanChangeAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, bool bAdd) const
{
	const FText NameText = FText::FromName(Name);
	if (!AreAttributesEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("TakesNoAttributeHere", "'{0}' does not take attributes here."), NameText));
	}

	const FVerseCodeModelAttribute* Held = AttributeList.FindOfClass(AttributeClassVersePath);
	if (Held == nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeNotThere", "'{0}' does not have '{1}'."), NameText, AttributeClassVersePath.AsText()));
	}

	if (Held->Argument.IsSet())
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AttributeArgumentsTextForm", "'{0}' writes '{1}' with a text argument, which has no `{...}` to give or take off."), NameText, AttributeClassVersePath.AsText()));
	}

	if (bAdd == Held->Value.IsValid())
	{
		return FVerseCodeModelResult::Refused(bAdd
			? FText::Format(LOCTEXT("AttributeArgumentsHeld", "'{0}' already gives '{1}' arguments: edit those instead."), NameText, AttributeClassVersePath.AsText())
			: FText::Format(LOCTEXT("AttributeArgumentsNone", "'{0}' gives '{1}' no arguments to take off."), NameText, AttributeClassVersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelMember::RewriteAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedPtr<const FVerseCodeModelValue>& Arguments)
{
	// Copied: the path may be the held attribute's, which the removal frees.
	const UE::Core::FVersePath ClassVersePath = AttributeClassVersePath;
	const FText NameText = FText::FromName(Name);
	ReleaseAttributeArguments();
	const TArray<FVerseCodeModelAttribute> Held = AttributeList.Attributes;
	FVerseCodeModelResult Result = AttributeList.RemoveOfClass(ClassVersePath, NameText);
	if (Result && AttributeList.Add(ClassVersePath, Arguments, NameText, Result, /*bReplaceSource*/ true) == nullptr)
	{
		AttributeList.Attributes = Held;
	}
	HoldAttributeArguments();
	return Result;
}

FVerseCodeModelResult FVerseCodeModelMember::CanAddAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments) const
{
	if (const FVerseCodeModelResult Check = CanChangeAttributeArguments(AttributeClassVersePath, true); !Check)
	{
		return Check;
	}

	const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Arguments.Get());
	if (Archetype == nullptr || Archetype->GetTypeVersePath() != AttributeClassVersePath)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeArgumentsNotArchetype", "The arguments of '{0}' on '{1}' have to be an archetype of it, as `@name`{...`}` writes them."),
			AttributeClassVersePath.AsText(), FText::FromName(Name)));
	}

	return FVerseCodeModelResult::Ok();
}

TVerseCodeModelNodeResult<FVerseCodeModelValue> FVerseCodeModelMember::AddAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments)
{
	if (const FVerseCodeModelResult Check = CanAddAttributeArguments(AttributeClassVersePath, Arguments); !Check)
	{
		return Check;
	}

	if (const FVerseCodeModelResult Result = RewriteAttributeArguments(AttributeClassVersePath, Arguments); !Result)
	{
		return Result;
	}

	const TSharedPtr<FVerseCodeModelValue> Given = AttributeList.GetMutableValue(AttributeClassVersePath).Pin();
	if (!Given.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeArgumentsNotHeld", "'{0}' did not keep the arguments given to '{1}'."),
			FText::FromName(Name), AttributeClassVersePath.AsText()));
	}
	return Given.ToSharedRef();
}

FVerseCodeModelResult FVerseCodeModelMember::CanRemoveAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath) const
{
	return CanChangeAttributeArguments(AttributeClassVersePath, false);
}

FVerseCodeModelResult FVerseCodeModelMember::RemoveAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath)
{
	if (const FVerseCodeModelResult Check = CanRemoveAttributeArguments(AttributeClassVersePath); !Check)
	{
		return Check;
	}

	return RewriteAttributeArguments(AttributeClassVersePath, nullptr);
}

FVerseCodeModelResult FVerseCodeModelMember::RemoveAttribute(const UE::Core::FVersePath& AttributeVersePath)
{
	const FText NameText = FText::FromName(Name);
	if (!AreAttributesEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("GivesUpNoAttributeHere", "'{0}' does not give up attributes here."), NameText));
	}

	ReleaseAttributeArguments();
	const FVerseCodeModelResult Result = AttributeList.RemoveNamed(AttributeVersePath, NameText);
	HoldAttributeArguments();
	return Result;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelMember::GetMutableAttributeValue(const UE::Core::FVersePath& AttributeClassVersePath)
{
	// Choice: where the attributes are not written back, an existing function's say, their arguments are not handed out
	// to edit: an edit would be taken and then lost at the save.
	if (!AreAttributesEditable())
	{
		return nullptr;
	}

	return AttributeList.GetMutableValue(AttributeClassVersePath);
}

const TCHAR* LexToString(EVerseCodeModelMemberSpecifier Specifier)
{
	static_assert(static_cast<uint8>(EVerseCodeModelMemberSpecifier::Count) == 1, "A member specifier was added or removed: give LexToString its spelling, then update this count.");

	switch (Specifier)
	{
	case EVerseCodeModelMemberSpecifier::Final:
		return TEXT("final");
	case EVerseCodeModelMemberSpecifier::Count:
		break;
	}

	checkf(false, TEXT("%d is not a member specifier."), static_cast<int32>(Specifier));
	return TEXT("");
}

FVerseCodeModelResult FVerseCodeModelMember::CanAddSpecifier(EVerseCodeModelMemberSpecifier Specifier) const
{
	if (IsDeclarationRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoSpecifier", "'{0}' is being removed, so its declaration takes no specifier."), FText::FromName(Name)));
	}

	if (HasSpecifier(Specifier))
	{
		return FVerseCodeModelResult::Ok();
	}

	if (Specifier == EVerseCodeModelMemberSpecifier::Final)
	{
		// The compiler's AnalyzeFinalAttribute: final is only meaningful on instance members.
		if (GetOwningClass() == nullptr)
		{
			return FVerseCodeModelResult::Refused(FText::Format(
				LOCTEXT("FinalOnlyInClass", "'{0}' belongs to a module, and only the members of classes and structs can be final."), FText::FromName(Name)));
		}

		TArray<TSharedPtr<FVerseCodeModelClass>> Implementors;
		TArray<FImplementorOverride> Overrides;
		GatherImplementorOverrides(Implementors, Overrides);
		if (!Overrides.IsEmpty())
		{
			return FVerseCodeModelResult::Refused(FText::Format(
				LOCTEXT("FinalOverridden", "'{0}' is overridden in '{1}', so it cannot be final."),
				FText::FromName(Name), Overrides[0].Class->GetVersePath().AsText()));
		}
	}

	return CanChangeSpecifier(Specifier, true);
}

void FVerseCodeModelMember::GatherImplementorOverrides(TArray<TSharedPtr<FVerseCodeModelClass>>& OutImplementors, TArray<FImplementorOverride>& OutOverrides) const
{
	const FVerseCodeModel* CodeModel = GetCodeModel();
	const FVerseCodeModelClass* OwningClass = GetOwningClass();
	if (CodeModel == nullptr || OwningClass == nullptr)
	{
		return;
	}

	TArray<UE::Core::FVersePath> ImplementorVersePaths;
	CodeModel->Query().GatherImplementors(OwningClass->GetVersePath(), ImplementorVersePaths);
	for (const UE::Core::FVersePath& ImplementorVersePath : ImplementorVersePaths)
	{
		if (const TSharedPtr<FVerseCodeModelClass> Implementor = CodeModel->FindClass(ImplementorVersePath).Pin())
		{
			OutImplementors.Add(Implementor);
		}
	}

	// A worklist: an override points at the nearest declaration it overrides, which may be an override flagged to go.
	TArray<const FVerseCodeModelMember*> Reached;
	Reached.Add(this);
	for (int32 Index = 0; Index < Reached.Num(); ++Index)
	{
		for (const TSharedPtr<FVerseCodeModelClass>& Implementor : OutImplementors)
		{
			const TSharedPtr<const FVerseCodeModelMember> Own = FindCounterpartIn(*Implementor);
			if (Own.IsValid() && !Reached.Contains(Own.Get()) && Own->IsOverrideOf(*Reached[Index]))
			{
				Reached.Add(Own.Get());
				if (!Own->IsDeclarationRemoved())
				{
					OutOverrides.Add({ Implementor.Get(), Own.Get() });
				}
			}
		}
	}
}

FVerseCodeModelResult FVerseCodeModelMember::AddSpecifier(EVerseCodeModelMemberSpecifier Specifier)
{
	if (const FVerseCodeModelResult Check = CanAddSpecifier(Specifier); !Check)
	{
		return Check;
	}

	return HasSpecifier(Specifier) ? FVerseCodeModelResult::Ok() : ApplySpecifier(Specifier, true);
}

FVerseCodeModelResult FVerseCodeModelMember::CanRemoveSpecifier(EVerseCodeModelMemberSpecifier Specifier) const
{
	if (IsDeclarationRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoSpecifier", "'{0}' is being removed, so its declaration takes no specifier."), FText::FromName(Name)));
	}

	if (!HasSpecifier(Specifier))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SpecifierNotThere", "'{0}' has no '{1}' specifier to take off."),
			FText::FromName(Name), FText::FromString(LexToString(Specifier))));
	}

	return CanChangeSpecifier(Specifier, false);
}

FVerseCodeModelResult FVerseCodeModelMember::RemoveSpecifier(EVerseCodeModelMemberSpecifier Specifier)
{
	if (const FVerseCodeModelResult Check = CanRemoveSpecifier(Specifier); !Check)
	{
		return Check;
	}

	return ApplySpecifier(Specifier, false);
}

FVerseCodeModelResult FVerseCodeModelMember::ApplySpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd)
{
	if (bAdd)
	{
		Specifiers.AddUnique(Specifier);
	}
	else
	{
		Specifiers.Remove(Specifier);
	}
	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModelMember::AreAttributesEditable() const
{
	if (Origin != EVerseCodeModelMemberOrigin::Declared || IsDeclarationRemoved())
	{
		return false;
	}

	return IsDeclarationAdded() || GetNodeKind() == EVerseCodeModelNodeKind::Field;
}

bool FVerseCodeModelMember::AreAttributesChanged() const
{
	// An added declaration writes every attribute it holds, so it has no source to differ from.
	if (IsDeclarationAdded())
	{
		return false;
	}

	return AttributeList.IsChanged();
}

void FVerseCodeModelMember::ResetMember(FName InName, UE::Core::FVersePath InVersePath)
{
	Name = InName;
	SourceName = InName;
	VersePath = MoveTemp(InVersePath);
	WriteIntent = EVerseCodeModelWriteIntent::Keep;
	Origin = EVerseCodeModelMemberOrigin::Declared;
	ReleaseAttributeArguments();
	AttributeList.Reset();
	Specifiers.Reset();
	SourceSpecifiers.Reset();

	// Re-read from the definition right after this, as the origin is. Cleared rather than left alone so a
	// member that survives a build cannot keep an access level the new declaration no longer states.
	Access = FVerseCodeModelAccess();

	OverriddenVersePath = {};
}

#undef LOCTEXT_NAMESPACE
