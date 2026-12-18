// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelValidation.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/Map.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelRenames.h"

/**
 * A generated class is declared from an asset into a module of the project, which no program holds before the project's
 * first build, the native packages' program included. Nothing is checked for it or for a member of it, as
 * nothing is for a target no build has seen: the build judges it.
 */
static bool IsGeneratedContext(const TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& ClassInstances, const UE::Core::FVersePath& ContextVersePath, FVerseCodeModelAccessCheck& OutCheck)
{
	// Off the open instances, not FindClass, which would extract a compiled class only to find it is not generated; a
	// generated class is always open, as nothing but the model declares it. A member is checked from the class that
	// declares it, as the reader checks one: left to the reader, a member of a generated class the program lacks would
	// be checked from the module around it, which protected access refuses.
	const TSharedRef<FVerseCodeModelClass>* Context = ClassInstances.Find(ContextVersePath);
	if (Context == nullptr)
	{
		Context = ClassInstances.Find(GetVersePathParent(ContextVersePath));
	}

	if (Context == nullptr || (*Context)->GetAuthorship() != EVerseCodeModelClassAuthorship::Generated)
	{
		return false;
	}

	OutCheck.bAllowed = true;
	OutCheck.bUnverified = true;
	OutCheck.Reason = FString::Printf(TEXT("'%s' is generated from an asset; the next build decides."), *(*Context)->GetVersePath());
	return true;
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanRead(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	if (IsGeneratedContext(CodeModel.ClassInstances, ContextVersePath, Check))
	{
		return Check;
	}

	return CodeModel.Reader->CanRead(CodeModel.Renames->ToProgramVersePath(ContextVersePath), CodeModel.Renames->ToProgramVersePath(TargetVersePath));
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanWrite(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	if (IsGeneratedContext(CodeModel.ClassInstances, ContextVersePath, Check))
	{
		return Check;
	}

	return CodeModel.Reader->CanWrite(CodeModel.Renames->ToProgramVersePath(ContextVersePath), CodeModel.Renames->ToProgramVersePath(TargetVersePath));
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanConstruct(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	if (IsGeneratedContext(CodeModel.ClassInstances, ContextVersePath, Check))
	{
		return Check;
	}

	return CodeModel.Reader->CanConstruct(CodeModel.Renames->ToProgramVersePath(ContextVersePath), CodeModel.Renames->ToProgramVersePath(TargetVersePath));
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanInherit(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	if (IsGeneratedContext(CodeModel.ClassInstances, ContextVersePath, Check))
	{
		return Check;
	}

	return CodeModel.Reader->CanInherit(CodeModel.Renames->ToProgramVersePath(ContextVersePath), CodeModel.Renames->ToProgramVersePath(TargetVersePath));
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanOverride(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	if (IsGeneratedContext(CodeModel.ClassInstances, ContextVersePath, Check))
	{
		return Check;
	}

	return CodeModel.Reader->CanOverride(CodeModel.Renames->ToProgramVersePath(ContextVersePath), CodeModel.Renames->ToProgramVersePath(TargetVersePath));
}

static TOptional<EVerseCodeModelAttributeTarget> GetAttributeTarget(const FVerseCodeModelClass& Class, const UE::Core::FVersePath& AttributeBaseVersePath)
{
	switch (Class.GetClassKind())
	{
	case EVerseCodeModelClassKind::Class:
		return Class.IsSubtypeOf(AttributeBaseVersePath) ? EVerseCodeModelAttributeTarget::AttributeClass : EVerseCodeModelAttributeTarget::Class;

	case EVerseCodeModelClassKind::Interface:
		return EVerseCodeModelAttributeTarget::Interface;

	case EVerseCodeModelClassKind::Struct:
		return EVerseCodeModelAttributeTarget::Struct;
	}

	checkf(false, TEXT("EVerseCodeModelClassKind %d is not handled: pick the attribute scope the compiler checks for it."), static_cast<int32>(Class.GetClassKind()));
	return TOptional<EVerseCodeModelAttributeTarget>();
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanApplyAttribute(const UE::Core::FVersePath& TargetVersePath, const UE::Core::FVersePath& AttributeClassVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	if (IsGeneratedContext(CodeModel.ClassInstances, TargetVersePath, Check))
	{
		return Check;
	}

	const TSharedPtr<const FVerseCodeModelClass> Target = CodeModel.FindClass(TargetVersePath).Pin();
	if (!Target.IsValid())
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a class the model has."), *TargetVersePath);
		return Check;
	}

	const TOptional<EVerseCodeModelAttributeTarget> AttributeTarget = GetAttributeTarget(*Target, CodeModel.Reader->GetAttributeBaseVersePath());
	if (!AttributeTarget.IsSet())
	{
		Check.Reason = FString::Printf(TEXT("'%s' is a kind of class no attribute scope is known for."), *TargetVersePath);
		return Check;
	}

	Check = CodeModel.Reader->CheckAttributeScope(AttributeClassVersePath, *AttributeTarget);
	if (!Check.bAllowed)
	{
		return Check;
	}

	return CodeModel.Reader->CanRead(TargetVersePath, AttributeClassVersePath);
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanApplyMemberAttribute(const UE::Core::FVersePath& ClassVersePath, EVerseCodeModelNodeKind MemberKind, const UE::Core::FVersePath& AttributeClassVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	if (IsGeneratedContext(CodeModel.ClassInstances, ClassVersePath, Check))
	{
		return Check;
	}

	if (MemberKind != EVerseCodeModelNodeKind::Field && MemberKind != EVerseCodeModelNodeKind::Function)
	{
		Check.Reason = FString::Printf(TEXT("A member of '%s' that is neither a field nor a function takes no attribute."), *ClassVersePath);
		return Check;
	}

	Check = CodeModel.Reader->CheckAttributeScope(AttributeClassVersePath, MemberKind == EVerseCodeModelNodeKind::Field ? EVerseCodeModelAttributeTarget::Data : EVerseCodeModelAttributeTarget::Function);
	if (!Check.bAllowed)
	{
		return Check;
	}

	return CanRead(ClassVersePath, AttributeClassVersePath);
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanAddBlockClause(const UE::Core::FVersePath& ClassVersePath) const
{
	FVerseCodeModelAccessCheck Check;

	// Not FindClass, which extracts a class nobody holds and answers the path a renamed class was built under.
	if (const TSharedRef<FVerseCodeModelClass>* Held = CodeModel.ClassInstances.Find(ClassVersePath))
	{
		const FVerseCodeModelResult CanAdd = (*Held)->CanAddBlockClause();
		Check.bAllowed = CanAdd.bOk;
		Check.Reason = CanAdd.Reason.ToString();
		if (CanAdd.bOk && (UE::VerseCodeModel::FModelBuilder::IsClassAdded(Held->Get()) || UE::VerseCodeModel::FModelBuilder::IsClassGenerated(Held->Get())))
		{
			Check.bUnverified = true;
			Check.Reason = FString::Printf(TEXT("'%s' exists only in the model so far; the next build decides."), *ClassVersePath);
		}
		return Check;
	}

	if (!CodeModel.IsProgramAvailable())
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a class the model holds, and there is no sound program to ask."), *ClassVersePath);
		return Check;
	}

	// The program still declares a class at the path a rename moved it away from; the model's view does not.
	if (!CodeModel.Query().HasVersePath(ClassVersePath))
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a class the model has."), *ClassVersePath);
		return Check;
	}

	const TOptional<EVerseCodeModelClassKind> ClassKind = CodeModel.Reader->GetClassKind(CodeModel.Renames->ToProgramVersePath(ClassVersePath));
	if (!ClassKind.IsSet())
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a class the model has."), *ClassVersePath);
		return Check;
	}

	switch (ClassKind.GetValue())
	{
	case EVerseCodeModelClassKind::Class:
		if (CodeModel.Reader->GetClassEffects(CodeModel.Renames->ToProgramVersePath(ClassVersePath)).Has(EVerseCodeModelEffect::Predicts))
		{
			Check.Reason = FString::Printf(TEXT("'%s' is <predicts>, and a <predicts> class takes no block clause."), *ClassVersePath);
			return Check;
		}

		Check.bAllowed = true;
		return Check;

	case EVerseCodeModelClassKind::Interface:
		Check.Reason = FString::Printf(TEXT("'%s' is an interface, and only a class may hold a block clause."), *ClassVersePath);
		return Check;

	case EVerseCodeModelClassKind::Struct:
		Check.Reason = FString::Printf(TEXT("'%s' is a struct, and only a class may hold a block clause."), *ClassVersePath);
		return Check;
	}

	checkf(false, TEXT("EVerseCodeModelClassKind %d is not handled: say whether Verse lets it hold a block clause."), static_cast<int32>(ClassKind.GetValue()));
	return Check;
}

FVerseCodeModelAccessCheck FVerseCodeModelValidation::CanStateClassEffects(const FVerseCodeModelEffectSet& Effects) const
{
	return CodeModel.Reader->CheckClassEffects(Effects);
}

bool FVerseCodeModelValidation::CanInstantiateClass(const UE::Core::FVersePath& VersePath) const
{
	return CodeModel.Reader->CanInstantiateClass(CodeModel.Renames->ToProgramVersePath(VersePath));
}
