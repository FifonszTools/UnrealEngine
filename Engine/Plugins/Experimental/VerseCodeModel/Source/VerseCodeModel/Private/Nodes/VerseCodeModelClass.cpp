// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelClass.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/Set.h"
#include "Containers/VersePath.h"
#include "CoreGlobals.h"
#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "VerseCodeModelRenames.h"
#include "uLang/Syntax/VstPrint.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelClass"

FVerseCodeModelClass::FVerseCodeModelClass(FPrivateToken, FVerseCodeModel& InCodeModel, UE::Core::FVersePath InVersePath)
	: FVerseCodeModelScope(InCodeModel, MoveTemp(InVersePath))
{
	// What uLang gives a class macro that states none (CClass::DerivedConstructorAccessLevel): an added class's until it states one.
	ConstructorAccess.Reset(EVerseCodeModelAccess::Public, /*bInExplicit*/ false);
}

FVerseCodeModelClass::~FVerseCodeModelClass()
{
	for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : BlockClauses)
	{
		UE::VerseCodeModel::FModelBuilder::SetBlockClauseOwner(*BlockClause, nullptr);
	}

	ReleaseAttributeArguments();
}

void FVerseCodeModelClass::HoldAttributeArguments()
{
	AttributeList.ForEachArgument([this](FVerseCodeModelValue& Argument) { SetParentNode(Argument, this); });
}

void FVerseCodeModelClass::ReleaseAttributeArguments()
{
	AttributeList.ForEachArgument([](FVerseCodeModelValue& Argument) { SetParentNode(Argument, nullptr); });
}

const UE::Core::FVersePath& FVerseCodeModelClass::GetSourceVersePath() const
{
	return SourceVersePath;
}

bool FVerseCodeModelClass::IsAtVersePath(const UE::Core::FVersePath& InVersePath) const
{
	return InVersePath == VersePath || (SourceVersePath.IsValid() && InVersePath == SourceVersePath);
}

EVerseCodeModelClassAuthorship FVerseCodeModelClass::GetAuthorship() const
{
	return Authorship;
}

bool FVerseCodeModelClass::CanStateAccessLevel(EVerseCodeModelAccess Level) const
{
	switch (Authorship)
	{
	case EVerseCodeModelClassAuthorship::Authored:
		return FVerseCodeModelScope::CanStateAccessLevel(Level);
	case EVerseCodeModelClassAuthorship::Generated:
		return true;
	}

	checkf(false, TEXT("'%s' has an authorship nobody listed."), *VersePath.ToString());
	return false;
}

/** The name of the class, or of the first member of its own, whose declaration states a level only a generated class states; unset when none does. */
static TOptional<FString> FindDeclarationStatingGeneratorOnlyLevel(const FVerseCodeModelClass& Class)
{
	if (!FVerseCodeModelAccess::CanRewrite(Class.GetAccess().GetLevel())
		|| (Class.GetConstructorAccess().IsExplicit() && !FVerseCodeModelAccess::CanRewrite(Class.GetConstructorAccess().GetLevel())))
	{
		return GetVersePathLeaf(Class.GetVersePath());
	}

	// An override states no level of its own: the one it holds is the overridden member's.
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields(EVerseCodeModelFieldFilter::Own))
	{
		if (Field->GetOrigin() == EVerseCodeModelMemberOrigin::Declared
			&& (!FVerseCodeModelAccess::CanRewrite(Field->GetAccess().GetLevel())
				|| (Field->GetVarAccess().IsExplicit() && !FVerseCodeModelAccess::CanRewrite(Field->GetVarAccess().GetLevel()))))
		{
			return Field->GetName().ToString();
		}
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions(EVerseCodeModelFieldFilter::Own))
	{
		if (Function->GetOrigin() == EVerseCodeModelMemberOrigin::Declared && !FVerseCodeModelAccess::CanRewrite(Function->GetAccess().GetLevel()))
		{
			return Function->GetName().ToString();
		}
	}

	return TOptional<FString>();
}

FVerseCodeModelResult FVerseCodeModelClass::Author()
{
	if (Authorship != EVerseCodeModelClassAuthorship::Generated)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyAuthored", "'{0}' is already the user's class."), VersePath.AsText()));
	}

	if (const TOptional<FString> Stater = FindDeclarationStatingGeneratorOnlyLevel(*this); Stater.IsSet())
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AuthoredStatesGeneratorLevel", "'{0}' cannot be the user's class: '{1}' states an access level only a generated class states."),
			VersePath.AsText(), FText::FromString(Stater.GetValue())));
	}

	FString ResolvedSourceFilePath;
	if (!CodeModel.Reader->ResolveAddedClassSourceFilePath(VersePath, ResolvedSourceFilePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SourceFileNotResolved", "'{0}' has no file to be declared in: LogVerseCodeModel has the reason."), VersePath.AsText()));
	}

	UE::VerseCodeModel::FModelBuilder::AuthorClass(*this);
	return FVerseCodeModelResult::Ok();
}

TArray<TSharedRef<const FVerseCodeModelField>> FVerseCodeModelClass::GetFields(EVerseCodeModelFieldFilter Filter) const
{
	const bool bIncludeOwn = EnumHasAnyFlags(Filter, EVerseCodeModelFieldFilter::Own);

	TArray<TSharedRef<const FVerseCodeModelField>> Result;
	if (!EnumHasAnyFlags(Filter, EVerseCodeModelFieldFilter::Inherited))
	{
		if (bIncludeOwn)
		{
			Result.Append(Fields);
		}

		return Result;
	}

	TArray<TSharedRef<const FVerseCodeModelField>> UnplacedOverrides;
	for (const TSharedRef<FVerseCodeModelField>& Field : Fields)
	{
		if (Field->GetOrigin() == EVerseCodeModelMemberOrigin::Override)
		{
			UnplacedOverrides.Add(Field);
		}
		else if (bIncludeOwn)
		{
			Result.Add(Field);
		}
	}

	TSet<UE::Core::FVersePath> ReachedVersePaths;
	TArray<UE::Core::FVersePath> ShadowedVersePaths;
	for (const TSharedRef<const FVerseCodeModelField>& Member : GetSupertypeFields())
	{
		bool bAlreadyReached = false;
		ReachedVersePaths.Add(Member->GetVersePath(), &bAlreadyReached);

		// An override placed earlier shadows this member, which it names by either of the member's paths. Not a
		// lookup of the member's own source path: two members that traded names in memory share paths without
		// being one member.
		bAlreadyReached = bAlreadyReached || ShadowedVersePaths.ContainsByPredicate(
			[&Member](const UE::Core::FVersePath& ShadowedVersePath)
			{
				return Member->IsAtVersePath(ShadowedVersePath);
			});
		if (Member->GetOverriddenVersePath().IsValid())
		{
			ShadowedVersePaths.Add(Member->GetOverriddenVersePath());
		}

		const int32 OverrideIndex = UnplacedOverrides.IndexOfByPredicate(
			[&Member](const TSharedRef<const FVerseCodeModelField>& Override)
			{
				return Member->IsAtVersePath(Override->GetOverriddenVersePath());
			});

		if (OverrideIndex != INDEX_NONE)
		{
			if (bIncludeOwn)
			{
				Result.Add(UnplacedOverrides[OverrideIndex]);
			}

			UnplacedOverrides.RemoveAt(OverrideIndex);
		}
		else if (!bAlreadyReached)
		{
			Result.Add(Member);
		}
	}

	if (bIncludeOwn)
	{
		for (const TSharedRef<const FVerseCodeModelField>& Override : UnplacedOverrides)
		{
			if (!Override->IsDeclarationRemoved())
			{
				Result.Add(Override);
			}
		}
	}

	return Result;
}

TArray<TSharedRef<const FVerseCodeModelField>> FVerseCodeModelClass::GetSupertypeFields() const
{
	TArray<TSharedRef<const FVerseCodeModelField>> Result;
	for (const FVerseCodeModelSupertype& Supertype : Supertypes)
	{
		const TSharedPtr<FVerseCodeModelClass> SupertypeClass =
			Supertype.IsRemoved() ? nullptr : CodeModel.FindClass(Supertype.GetVersePath()).Pin();
		if (!SupertypeClass.IsValid())
		{
			continue;
		}

		// Private members included: a subclass cannot touch one, but the compiler still treats its name as
		// taken there (script error 3532), so leaving them out had the model offering names that do not
		// compile. Readers show them read-only; CanOverride is what refuses the rest.
		Result.Append(SupertypeClass->GetFields(EVerseCodeModelFieldFilter::All));
	}

	return Result;
}

bool FVerseCodeModelClass::IsFieldInherited(FName FieldName) const
{
	const bool bIsOwnField = Fields.ContainsByPredicate([FieldName](const TSharedRef<FVerseCodeModelField>& Field)
		{
			return Field->GetName().IsEqual(FieldName, ENameCase::CaseSensitive);
		});

	return !bIsOwnField && GetField(FieldName).IsValid();
}

TArray<TSharedRef<const FVerseCodeModelFunction>> FVerseCodeModelClass::GetFunctions(EVerseCodeModelFieldFilter Filter) const
{
	const bool bIncludeOwn = EnumHasAnyFlags(Filter, EVerseCodeModelFieldFilter::Own);

	TArray<TSharedRef<const FVerseCodeModelFunction>> Result;
	if (!EnumHasAnyFlags(Filter, EVerseCodeModelFieldFilter::Inherited))
	{
		if (bIncludeOwn)
		{
			Result.Append(Functions);
		}

		return Result;
	}

	TArray<TSharedRef<const FVerseCodeModelFunction>> UnplacedOverrides;
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Functions)
	{
		if (Function->GetOrigin() == EVerseCodeModelMemberOrigin::Override)
		{
			UnplacedOverrides.Add(Function);
		}
		else if (bIncludeOwn)
		{
			Result.Add(Function);
		}
	}

	TSet<TPair<UE::Core::FVersePath, FString>> Reached;
	TArray<TPair<UE::Core::FVersePath, FString>> Shadowed;
	for (const TSharedRef<const FVerseCodeModelFunction>& Member : GetSupertypeFunctions())
	{
		bool bAlreadyReached = false;
		Reached.Add(TPair<UE::Core::FVersePath, FString>(Member->GetVersePath(), Member->GetSignature()), &bAlreadyReached);
		bAlreadyReached = bAlreadyReached || Shadowed.ContainsByPredicate(
			[&Member](const TPair<UE::Core::FVersePath, FString>& ShadowedFunction)
			{
				return Member->IsAtVersePath(ShadowedFunction.Key) && Member->GetSignature() == ShadowedFunction.Value;
			});
		if (Member->GetOverriddenVersePath().IsValid())
		{
			Shadowed.Add(TPair<UE::Core::FVersePath, FString>(Member->GetOverriddenVersePath(), Member->GetSignature()));
		}

		const int32 OverrideIndex = UnplacedOverrides.IndexOfByPredicate(
			[&Member](const TSharedRef<const FVerseCodeModelFunction>& Override)
			{
				return Member->IsAtVersePath(Override->GetOverriddenVersePath()) && Override->GetSignature() == Member->GetSignature();
			});

		if (OverrideIndex != INDEX_NONE)
		{
			if (bIncludeOwn)
			{
				Result.Add(UnplacedOverrides[OverrideIndex]);
			}

			UnplacedOverrides.RemoveAt(OverrideIndex);
		}
		else if (!bAlreadyReached)
		{
			Result.Add(Member);
		}
	}

	if (bIncludeOwn)
	{
		for (const TSharedRef<const FVerseCodeModelFunction>& Override : UnplacedOverrides)
		{
			if (!Override->IsDeclarationRemoved())
			{
				Result.Add(Override);
			}
		}
	}

	return Result;
}

TArray<TSharedRef<const FVerseCodeModelFunction>> FVerseCodeModelClass::GetSupertypeFunctions() const
{
	TArray<TSharedRef<const FVerseCodeModelFunction>> Result;
	for (const FVerseCodeModelSupertype& Supertype : Supertypes)
	{
		const TSharedPtr<FVerseCodeModelClass> SupertypeClass =
			Supertype.IsRemoved() ? nullptr : CodeModel.FindClass(Supertype.GetVersePath()).Pin();
		if (!SupertypeClass.IsValid())
		{
			continue;
		}

		// Private members included, as in GetSupertypeFields: the name is taken even where the member is not
		// reachable.
		Result.Append(SupertypeClass->GetFunctions(EVerseCodeModelFieldFilter::All));
	}

	return Result;
}

bool FVerseCodeModelClass::IsFunctionInherited(FName FunctionName) const
{
	const bool bIsOwnFunction = Functions.ContainsByPredicate([FunctionName](const TSharedRef<FVerseCodeModelFunction>& Function)
		{
			return Function->GetName().IsEqual(FunctionName, ENameCase::CaseSensitive);
		});

	return !bIsOwnFunction && GetFunctions(EVerseCodeModelFieldFilter::All).ContainsByPredicate(
		[FunctionName](const TSharedRef<const FVerseCodeModelFunction>& Function)
		{
			return Function->GetName().IsEqual(FunctionName, ENameCase::CaseSensitive);
		});
}

bool FVerseCodeModelClass::IsSubtypeOf(const UE::Core::FVersePath& SupertypeVersePath) const
{
	bool bIsSubtype = SupertypeVersePath == VersePath;
	for (const FVerseCodeModelSupertype& Supertype : Supertypes)
	{
		if (!bIsSubtype && !Supertype.IsRemoved())
		{
			const TSharedPtr<FVerseCodeModelClass> SuperClass = CodeModel.FindClass(Supertype.GetVersePath()).Pin();
			bIsSubtype = SuperClass.IsValid() ? SuperClass->IsSubtypeOf(SupertypeVersePath) : Supertype.GetVersePath() == SupertypeVersePath;
		}
	}

	return bIsSubtype;
}

EVerseCodeModelWriteIntent FVerseCodeModelClass::GetWriteIntent() const
{
	return WriteIntent;
}

bool FVerseCodeModelClass::IsDeclarationAdded() const
{
	return WriteIntent == EVerseCodeModelWriteIntent::Insert;
}

bool FVerseCodeModelClass::IsDeclarationRemoved() const
{
	return WriteIntent == EVerseCodeModelWriteIntent::Remove;
}

bool FVerseCodeModelClass::CanInstantiate() const
{
	bool bCanInstantiate = GetClassKind() != EVerseCodeModelClassKind::Interface && !HasSpecifier(EVerseCodeModelClassSpecifier::Abstract);
	for (const TSharedRef<FVerseCodeModelField>& Field : Fields)
	{
		if (Field->GetInitializer() == EVerseCodeModelFieldInitializer::Missing && Field->GetValue().Pin()->IsA<FVerseCodeModelUnsupportedValue>())
		{
			bCanInstantiate = false;
		}
	}

	for (const TSharedRef<const FVerseCodeModelField>& Member : GetFields(EVerseCodeModelFieldFilter::Inherited))
	{
		if (Member->GetInitializer() == EVerseCodeModelFieldInitializer::Missing)
		{
			bCanInstantiate = false;
		}
	}

	return bCanInstantiate;
}

FVerseCodeModelResult FVerseCodeModelClass::CheckHeldForImport() const
{
	const TSharedRef<FVerseCodeModelClass>* Held = CodeModel.FindClassInstance(VersePath);
	if (Held == nullptr || &Held->Get() != this || IsDeclarationRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotHeldForImport", "'{0}' is not a class the code model holds, so no text is imported into it."), VersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::ImportMembersVerseText(const FString& Text)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult Held = CheckHeldForImport(); !Held)
	{
		return Held;
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	if (!CodeModel.Reader->ImportMembersVerseText(Text, *this, Reasons))
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("MembersTextNotImported", "The text declares no class whose members '{0}' can take."), GetVersePath().AsText())));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::CanImportMembersVerseText(const FString& Text) const
{
	if (const FVerseCodeModelResult Held = CheckHeldForImport(); !Held)
	{
		return Held;
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	if (!CodeModel.Reader->CanImportMembersVerseText(Text, *this, Reasons))
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("MembersTextDoesNotFit", "The text declares no class whose members '{0}' can take."), GetVersePath().AsText())));
	}

	return FVerseCodeModelResult::Ok();
}

TArray<TSharedRef<FVerseCodeModelMember>> FVerseCodeModelClass::RenameOverridesOf(const FVerseCodeModelMember& Overridden, FName OldName, FName NewName)
{
	// A rename re-points an override at the new path, so after a second rename neither current path is the one it holds.
	const UE::Core::FVersePath OldVersePath = UE::VerseCodeModel::Private::MakeChildVersePath(GetVersePathParent(Overridden.GetVersePath()), OldName);
	const FVerseCodeModelFunction* OverriddenFunction = CastNode<FVerseCodeModelFunction>(&Overridden);
	const auto Overrides = [&Overridden, &OldVersePath, OverriddenFunction](const FVerseCodeModelMember& Candidate)
	{
		if (Candidate.IsOverrideOf(Overridden))
		{
			return true;
		}

		if (Candidate.GetOrigin() != EVerseCodeModelMemberOrigin::Override || Candidate.GetOverriddenVersePath() != OldVersePath)
		{
			return false;
		}

		const FVerseCodeModelFunction* CandidateFunction = CastNode<FVerseCodeModelFunction>(&Candidate);
		return (OverriddenFunction == nullptr) == (CandidateFunction == nullptr)
			&& (OverriddenFunction == nullptr || OverriddenFunction->GetSignature() == CandidateFunction->GetSignature());
	};

	TArray<TSharedRef<FVerseCodeModelMember>> Renamed;
	for (const TSharedRef<FVerseCodeModelField>& Field : Fields)
	{
		if (Overrides(*Field))
		{
			UE::VerseCodeModel::FModelBuilder::RenameMember(*Field, NewName);
			UE::VerseCodeModel::FModelBuilder::SetMemberOverridden(*Field, Overridden.GetVersePath());
			Renamed.Add(Field);
		}
	}

	for (const TSharedRef<FVerseCodeModelFunction>& Function : Functions)
	{
		if (Overrides(*Function))
		{
			UE::VerseCodeModel::FModelBuilder::RenameFunction(*Function, NewName);
			UE::VerseCodeModel::FModelBuilder::SetMemberOverridden(*Function, Overridden.GetVersePath());
			Renamed.Add(Function);
		}
	}

	return Renamed;
}

/**
 * How a call forwards each parameter of DeclarationVst: `X` for `X:t` and for `X:t = d`, `?X := X` for a named
 * `?X:t`. Read off each parameter's printed spelling, where the name is whatever precedes the first colon in all
 * three shapes. Refused for a shape that is not a plain name.
 */
static FVerseCodeModelResult CollectForwardedArguments(const Verse::Vst::Node& DeclarationVst, TArray<FString>& OutArguments)
{
	const Verse::Vst::Node* Call = UE::VerseCodeModel::Private::GetFunctionCallVst(DeclarationVst);
	if (Call == nullptr)
	{
		return FVerseCodeModelResult::Refused(LOCTEXT("NoParametersToForward", "The inherited declaration is not spelled as a call, so a call forwarding its parameters cannot be spelled."));
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Parameter : Call->GetChildren()[1]->GetChildren())
	{
		const FString Spelling = UE::VerseCodeModel::Private::ToFString(Verse::PrettyPrintVst(Parameter)).TrimStartAndEnd();

		int32 ColonIndex = INDEX_NONE;
		FString Name = Spelling.FindChar(TEXT(':'), ColonIndex) ? Spelling.Left(ColonIndex).TrimStartAndEnd() : FString();
		const bool bIsNamed = Name.RemoveFromStart(TEXT("?"));
		if (!UE::Core::FVersePath::IsValidIdent(*Name))
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ParameterNotPlainName", "Parameter '{0}' is not a plain name, so a call forwarding it cannot be spelled."), FText::FromString(Spelling)));
		}

		OutArguments.Add(bIsNamed ? FString::Printf(TEXT("?%s := %s"), *Name, *Name) : Name);
	}

	return FVerseCodeModelResult::Ok();
}

TVerseCodeModelNodeResult<FVerseCodeModelFunction> FVerseCodeModelClass::RequestFunctionOverride(FName FunctionName)
{
	if (IsNameAmbiguous(FunctionName))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AmbiguousOverride", "'{0}' has more than one member named '{1}', so there is no one declaration to override."),
			VersePath.AsText(), FText::FromName(FunctionName)));
	}

	if (const TSharedPtr<FVerseCodeModelFunction> OwnFunction = GetMutableFunction(FunctionName).Pin())
	{
		return RequestFunctionOverride(*OwnFunction);
	}

	const TSharedPtr<const FVerseCodeModelFunction> Member = GetFunction(FunctionName).Pin();
	if (!Member.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoFunction", "'{0}' has no function '{1}'."), VersePath.AsText(), FText::FromName(FunctionName)));
	}

	return RequestFunctionOverride(*Member);
}

TVerseCodeModelNodeResult<FVerseCodeModelFunction> FVerseCodeModelClass::RequestFunctionOverride(const FVerseCodeModelFunction& Function)
{
	namespace Private = UE::VerseCodeModel::Private;
	using UE::VerseCodeModel::FModelBuilder;

	const FName FunctionName = Function.GetName();

	if (const TSharedRef<FVerseCodeModelFunction>* Own = Functions.FindByPredicate(
			[&Function](const TSharedRef<FVerseCodeModelFunction>& Candidate)
			{
				return &*Candidate == &Function;
			}))
	{
		// The declaration is still in source and only flagged to go, so overriding again is simply keeping
		// it rather than inserting a second one.
		if ((*Own)->IsDeclarationRemoved())
		{
			const bool bStillInherited = GetSupertypeFunctions().ContainsByPredicate(
				[&Function](const TSharedRef<const FVerseCodeModelFunction>& Inherited)
				{
					return Inherited->IsAtVersePath(Function.GetOverriddenVersePath())
						&& Inherited->GetSignature() == Function.GetSignature();
				});
			if (!bStillInherited)
			{
				return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoLongerInherited", "'{0}' no longer inherits '{1}'; there is nothing to override."),
					VersePath.AsText(), FText::FromName(FunctionName)));
			}

			FModelBuilder::SetMemberWriteIntent(**Own, EVerseCodeModelWriteIntent::Keep);
			return *Own;
		}

		if ((*Own)->IsOverridePending())
		{
			return *Own;
		}

		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NothingToOverride", "'{0}' already declares '{1}'; there is nothing to override."),
			VersePath.AsText(), FText::FromName(FunctionName)));
	}

	const bool bIsInherited = GetSupertypeFunctions().ContainsByPredicate(
		[&Function](const TSharedRef<const FVerseCodeModelFunction>& Inherited)
		{
			return &*Inherited == &Function;
		});
	if (!bIsInherited)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoFunction", "'{0}' has no function '{1}'."), VersePath.AsText(), FText::FromName(FunctionName)));
	}

	if (Function.IsFinal())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("FinalNotOverridden", "'{0}' is final, so it cannot be overridden."), Function.GetVersePath().AsText()));
	}

	const FVerseCodeModelAccessCheck AccessCheck = CodeModel.Validation().CanOverride(VersePath, Private::GetProgramVersePath(Function));
	if (!AccessCheck.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("CannotOverride", "'{0}' cannot override '{1}': {2}"), VersePath.AsText(), Function.GetVersePath().AsText(), FText::FromString(AccessCheck.Reason)));
	}

	// The inherited declaration is held as text, so what its parameters are called comes off a parse of it.
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Inherited = Private::ParseVerseText(Function.GetDeclarationText());
	const Verse::Vst::Node* InheritedVst = Inherited.IsSet() ? Private::GetPayloadVst(*(*Inherited)) : nullptr;
	if (InheritedVst == nullptr || !Private::IsFunctionDeclarationVst(*InheritedVst))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoDeclarationToRead", "'{0}' has no declaration to read a signature from."), Function.GetVersePath().AsText()));
	}

	TArray<FString> Arguments;
	if (const FVerseCodeModelResult Forwarded = CollectForwardedArguments(*InheritedVst, Arguments); !Forwarded)
	{
		return Forwarded;
	}

	// Spelled afresh rather than copied: the inherited spelling carries the supertype's access and attributes,
	// and `<native>` names a body this class does not have.
	const FString Name = FunctionName.ToString();
	FString Text = FString::Printf(TEXT("%s<%s>%s"), *Name, Private::OverrideAttributeName, *Function.GetParametersText());

	const FString NativeText = Private::GetReservedSymbolText(uLang::EReservedSymbol::Native);
	const FString DecidesText = Private::GetReservedSymbolText(uLang::EReservedSymbol::Decides);
	bool bDecides = false;
	for (const FString& Specifier : Function.GetCallSpecifiers())
	{
		if (Specifier == NativeText)
		{
			continue;
		}

		bDecides |= Specifier == DecidesText;
		Text += FString::Printf(TEXT("<%s>"), *Specifier);
	}

	Text += FString::Printf(TEXT(":%s"), *Function.GetReturnTypeText());

	if (Function.GetImplementation() != EVerseCodeModelFunctionImplementation::Missing)
	{
		// A call that can fail is spelled with brackets.
		Text += FString::Printf(TEXT(" = (%s:)%s%s%s%s"),
			*Private::GetReservedSymbolText(uLang::EReservedSymbol::Super),
			*Name,
			bDecides ? TEXT("[") : TEXT("("),
			*FString::Join(Arguments, TEXT(", ")),
			bDecides ? TEXT("]") : TEXT(")"));
	}
	else if (Function.GetReturnTypeText() == Private::GetReservedSymbolText(uLang::EReservedSymbol::Void))
	{
		Text += TEXT(" = {}");
	}
	else
	{
		// A signature alone has nothing to defer to and no value to stand in for the result.
		UE_LOGF(LogVerseCodeModel, Log,
			"'%ls' has no body to defer to, so the override is declared without one; the class will not compile until it is written.",
			*Function.GetVersePath());
	}

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Stub = Private::ParseVerseText(Text);
	const Verse::Vst::Node* StubVst = Stub.IsSet() ? Private::GetPayloadVst(*(*Stub)) : nullptr;
	if (StubVst == nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("OverrideNotSpelled", "The override of '{0}' could not be spelled."), Function.GetVersePath().AsText()));
	}

	const TSharedRef<FVerseCodeModelFunction> OverrideFunction = FModelBuilder::MakeAddedFunction(FunctionName, UE::VerseCodeModel::Private::MakeChildVersePath(VersePath, FunctionName.ToString()));
	FModelBuilder::SetMemberOrigin(*OverrideFunction, EVerseCodeModelMemberOrigin::Override);
	FModelBuilder::SetMemberOverridden(*OverrideFunction, Function.GetVersePath());
	CodeModel.Renames->RecordRenameDependent(Function, *this);
	// The overridden level, never stated: an override that restates one is error 3650.
	FModelBuilder::GetMutableAccess(*OverrideFunction).Reset(Function.GetAccess().GetSpecifier(), /*bInExplicit*/ false);
	FModelBuilder::SetFunctionDeclaration(*OverrideFunction, *StubVst, false);
	FModelBuilder::SetFunctionSignature(*OverrideFunction, Function.GetSignature());
	FModelBuilder::SetMemberOwner(*OverrideFunction, this);
	const UE::Core::FVersePath OwnerVersePath = VersePath;
	FModelBuilder::ResolveFunctionParameterTypes(*OverrideFunction, [this, &OwnerVersePath](const FString& TypeText)
	{
		return CodeModel.Text().ParseType(TypeText, OwnerVersePath);
	});
	Functions.Add(OverrideFunction);
	return OverrideFunction;
}

TVerseCodeModelNodeResult<const FVerseCodeModelFunction> FVerseCodeModelClass::ClearFunctionOverride(FName FunctionName)
{
	if (IsNameAmbiguous(FunctionName))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AmbiguousOverrideToDrop", "'{0}' has more than one member named '{1}', so the name does not say which override to drop."),
			VersePath.AsText(), FText::FromName(FunctionName)));
	}

	const TSharedPtr<FVerseCodeModelFunction> Function = GetMutableFunction(FunctionName).Pin();
	if (!Function.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoOverrideToDrop", "'{0}' has no override of '{1}' to drop."), VersePath.AsText(), FText::FromName(FunctionName)));
	}

	return ClearFunctionOverride(*Function);
}

TVerseCodeModelNodeResult<const FVerseCodeModelFunction> FVerseCodeModelClass::ClearFunctionOverride(const FVerseCodeModelFunction& Function)
{
	const TSharedRef<FVerseCodeModelFunction>* Own = Functions.FindByPredicate(
		[&Function](const TSharedRef<FVerseCodeModelFunction>& Candidate)
		{
			return &*Candidate == &Function;
		});
	if (Own == nullptr
		|| Function.GetOrigin() != EVerseCodeModelMemberOrigin::Override
		|| Function.IsDeclarationRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoOverrideToDrop", "'{0}' has no override of '{1}' to drop."), VersePath.AsText(), FText::FromName(Function.GetName())));
	}

	// Nothing written yet, so there is no declaration to take out - forgetting the request is enough.
	if (Function.IsOverridePending())
	{
		const TSharedRef<FVerseCodeModelFunction> Dropped = *Own;
		UE::VerseCodeModel::FModelBuilder::SetMemberOwner(*Dropped, nullptr);
		Functions.Remove(Dropped);

		for (const TSharedRef<const FVerseCodeModelFunction>& Inherited : GetSupertypeFunctions())
		{
			if (Inherited->IsAtVersePath(Dropped->GetOverriddenVersePath()) && Inherited->GetSignature() == Dropped->GetSignature())
			{
				return Inherited;
			}
		}

		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("DroppedOverrideNotInherited", "'{0}' dropped its override of '{1}', which it no longer inherits."), VersePath.AsText(), FText::FromName(Dropped->GetName())));
	}

	// Written and seen by a build, so the declaration has to come out of the source. The function stays
	// listed in the inherited one's place until then, so the row that showed it has something to show.
	UE::VerseCodeModel::FModelBuilder::SetMemberWriteIntent(**Own, EVerseCodeModelWriteIntent::Remove);
	return *Own;
}

TArray<TSharedRef<const FVerseCodeModelBlockClause>> FVerseCodeModelClass::GetBlockClauses() const
{
	return TArray<TSharedRef<const FVerseCodeModelBlockClause>>(BlockClauses);
}

const TArray<TSharedRef<FVerseCodeModelBlockClause>>& FVerseCodeModelClass::GetMutableBlockClauses()
{
	return BlockClauses;
}

FVerseCodeModelResult FVerseCodeModelClass::CanAddBlockClause() const
{
	if (WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoBlockClause", "'{0}' is being removed, so it takes no block clause."), VersePath.AsText()));
	}

	switch (ClassKind)
	{
	case EVerseCodeModelClassKind::Class:
		if (Effects.Has(EVerseCodeModelEffect::Predicts))
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("PredictsTakesNoBlockClause", "'{0}' is <predicts>, and a <predicts> class takes no block clause."), VersePath.AsText()));
		}

		return FVerseCodeModelResult::Ok();

	case EVerseCodeModelClassKind::Interface:
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InterfaceTakesNoBlockClause", "'{0}' is an interface, and only a class may hold a block clause."), VersePath.AsText()));

	case EVerseCodeModelClassKind::Struct:
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("StructTakesNoBlockClause", "'{0}' is a struct, and only a class may hold a block clause."), VersePath.AsText()));
	}

	checkf(false, TEXT("EVerseCodeModelClassKind %d is not handled: say whether Verse lets it hold a block clause."), static_cast<int32>(ClassKind));
	return FVerseCodeModelResult::Refused(FText());
}

static FVerseCodeModelResult RefuseNoBlockClauseAt(const UE::Core::FVersePath& ClassVersePath, int32 Index, int32 Num)
{
	return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoBlockClauseAt", "'{0}' has no block clause at {1}: it has {2}."), ClassVersePath.AsText(), FText::AsNumber(Index), FText::AsNumber(Num)));
}

TVerseCodeModelNodeResult<FVerseCodeModelBlockClause> FVerseCodeModelClass::AddBlockClause(const FString& BodyText, int32 Index)
{
	if (const FVerseCodeModelResult CanAdd = CanAddBlockClause(); !CanAdd)
	{
		return CanAdd;
	}

	if (Index != INDEX_NONE && (Index < 0 || Index > BlockClauses.Num()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoBlockClausePosition", "{1} is not a position among the block clauses of '{0}': it has {2}."), VersePath.AsText(), FText::AsNumber(Index), FText::AsNumber(BlockClauses.Num())));
	}

	const TSharedPtr<FVerseCodeModelBlockClause> Added = UE::VerseCodeModel::FModelBuilder::MakeAddedBlockClauseFromText(BodyText);
	if (!Added.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("BlockClauseBodyNotParsed", "The text is not the body of a block clause, so none was added to '{0}': LogVerseCodeModel has the reason."), VersePath.AsText()));
	}

	BlockClauses.Insert(Added.ToSharedRef(), Index == INDEX_NONE ? BlockClauses.Num() : Index);
	UE::VerseCodeModel::FModelBuilder::SetBlockClauseOwner(*Added, this);
	return Added.ToSharedRef();
}

FVerseCodeModelResult FVerseCodeModelClass::RemoveBlockClause(int32 Index)
{
	if (!BlockClauses.IsValidIndex(Index))
	{
		return RefuseNoBlockClauseAt(VersePath, Index, BlockClauses.Num());
	}

	UE::VerseCodeModel::FModelBuilder::SetBlockClauseOwner(*BlockClauses[Index], nullptr);
	BlockClauses.RemoveAt(Index);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::MoveBlockClause(int32 FromIndex, int32 ToIndex)
{
	if (!BlockClauses.IsValidIndex(FromIndex))
	{
		return RefuseNoBlockClauseAt(VersePath, FromIndex, BlockClauses.Num());
	}
	if (!BlockClauses.IsValidIndex(ToIndex))
	{
		return RefuseNoBlockClauseAt(VersePath, ToIndex, BlockClauses.Num());
	}

	const TSharedRef<FVerseCodeModelBlockClause> Moved = BlockClauses[FromIndex];
	BlockClauses.RemoveAt(FromIndex);
	BlockClauses.Insert(Moved, ToIndex);
	return FVerseCodeModelResult::Ok();
}

EVerseCodeModelClassKind FVerseCodeModelClass::GetClassKind() const
{
	return ClassKind;
}

TVerseCodeModelNodeResult<FVerseCodeModelField> FVerseCodeModelClass::RequestFieldOverride(FName FieldName)
{
	return MakeFieldOverride(FieldName, nullptr);
}

TVerseCodeModelNodeResult<FVerseCodeModelField> FVerseCodeModelClass::RequestFieldOverride(FName FieldName, TSharedRef<FVerseCodeModelValue> Value)
{
	// The declaration is written from scratch, so a value the writer could not spell must not get in.
	if (const FVerseCodeModelResult CanDeclare = UE::VerseCodeModel::Private::CanDeclareValue(Value.Get(), FieldName.ToString()); !CanDeclare)
	{
		return CanDeclare;
	}

	const FVerseCodeModelAccessCheck AccessCheck = UE::VerseCodeModel::Private::CheckHoldAccess(CodeModel, VersePath, Value.Get());
	if (!AccessCheck.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("OverrideValueNotAccessible", "'{0}' cannot be overridden in '{1}': {2}"), FText::FromName(FieldName), VersePath.AsText(), FText::FromString(AccessCheck.Reason)));
	}

	return MakeFieldOverride(FieldName, Value);
}

TVerseCodeModelNodeResult<FVerseCodeModelField> FVerseCodeModelClass::MakeFieldOverride(FName FieldName, const TSharedPtr<FVerseCodeModelValue>& ReplacementValue)
{
	// Verse rejects <override> on a data member of an interface, so there is no declaration this could
	// write. An interface's members are the contract; an implementor is where a value belongs.
	if (ClassKind == EVerseCodeModelClassKind::Interface)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InterfaceOverridesNoData", "'{0}' is an interface, which cannot override a data member."), VersePath.AsText()));
	}

	if (const TSharedPtr<FVerseCodeModelField> OwnField = GetMutableField(FieldName).Pin())
	{
		// The declaration is still in source and only flagged to go, so overriding again is simply keeping
		// it rather than inserting a second one.
		if (OwnField->IsDeclarationRemoved())
		{
			if (!GetField(FieldName).IsValid())
			{
				return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoLongerInherited", "'{0}' no longer inherits '{1}'; there is nothing to override."),
					VersePath.AsText(), FText::FromName(FieldName)));
			}

			// An intermediate override also flagged to go leaves the declaration it overrides as the one this overrides.
			TSharedPtr<const FVerseCodeModelField> Overridden = CodeModel.FindField(OwnField->GetOverriddenVersePath()).Pin();
			while (Overridden.IsValid() && Overridden->IsDeclarationRemoved() && Overridden->GetOverriddenVersePath().IsValid())
			{
				Overridden = CodeModel.FindField(Overridden->GetOverriddenVersePath()).Pin();
			}
			if (Overridden.IsValid() && Overridden->IsFinal())
			{
				return FVerseCodeModelResult::Refused(FText::Format(
					LOCTEXT("FinalFieldNotOverridden", "'{0}' is final, so it cannot be overridden."), Overridden->GetVersePath().AsText()));
			}

			UE::VerseCodeModel::FModelBuilder::SetMemberWriteIntent(*OwnField, EVerseCodeModelWriteIntent::Keep);
			if (ReplacementValue.IsValid())
			{
				UE::VerseCodeModel::FModelBuilder::ReplaceFieldValue(*OwnField, ReplacementValue.ToSharedRef());
			}
			return OwnField.ToSharedRef();
		}

		if (OwnField->IsOverridePending())
		{
			if (ReplacementValue.IsValid())
			{
				UE::VerseCodeModel::FModelBuilder::ReplaceFieldValue(*OwnField, ReplacementValue.ToSharedRef());
			}
			return OwnField.ToSharedRef();
		}

		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NothingToOverride", "'{0}' already declares '{1}'; there is nothing to override."),
			VersePath.AsText(), FText::FromName(FieldName)));
	}

	const TSharedPtr<const FVerseCodeModelField> Member = GetField(FieldName).Pin();
	if (!Member.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoField", "'{0}' has no field '{1}'."), VersePath.AsText(), FText::FromName(FieldName)));
	}

	if (IsNameAmbiguous(FieldName))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AmbiguousOverride", "'{0}' has more than one member named '{1}', so there is no one declaration to override."),
			VersePath.AsText(), FText::FromName(FieldName)));
	}

	const FVerseCodeModelField& Field = *Member;

	if (Field.IsFinal())
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("FinalFieldNotOverridden", "'{0}' is final, so it cannot be overridden."), Field.GetVersePath().AsText()));
	}

	const FVerseCodeModelAccessCheck AccessCheck = CodeModel.Validation().CanOverride(VersePath, UE::VerseCodeModel::Private::GetProgramVersePath(Field));
	if (!AccessCheck.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("CannotOverride", "'{0}' cannot override '{1}': {2}"), VersePath.AsText(), Field.GetVersePath().AsText(), FText::FromString(AccessCheck.Reason)));
	}

	if (Field.HasAccessors())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AccessorsNotOverridden", "'{0}' is read and written through accessors, which cannot be overridden."), FText::FromName(FieldName)));
	}

	// The override's declaration is written from scratch, and an archetype's members are only the ones
	// its own class declares - so an ancestor's argument for an inherited member is not in the value and
	// would be dropped. Refused rather than written without it. A declaration with no initializer writes
	// no value, so nothing is dropped from it.
	const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin();
	if (!Value.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoValueToOverride", "'{0}' holds no value to override."), FText::FromName(FieldName)));
	}

	const FVerseCodeModelArchetypeValue* Archetype = ReplacementValue.IsValid() ? nullptr : CastNode<FVerseCodeModelArchetypeValue>(Value.Get());
	if (Archetype != nullptr)
	{
		if (Field.GetInitializer() == EVerseCodeModelFieldInitializer::Declared && !Archetype->CanInstantiate())
		{
			return FVerseCodeModelResult::Refused(FText::Format(
				LOCTEXT("OverrideValueNotInstantiable", "'{0}' holds a '{1}', which cannot be instantiated, so an override of it cannot be written."),
				FText::FromName(FieldName), Archetype->GetTypeVersePath().AsText()));
		}
	}

	using UE::VerseCodeModel::FModelBuilder;

	const TSharedRef<FVerseCodeModelValue> InheritedValueCopy = FVerseCodeModelDefaultValue(Value.ToSharedRef()).MakeInstance();
	const TSharedRef<FVerseCodeModelValue> OverrideValue = ReplacementValue.IsValid() ? ReplacementValue.ToSharedRef() : InheritedValueCopy;
	const TSharedRef<FVerseCodeModelField> OverrideField = FModelBuilder::MakeField(FieldName, UE::VerseCodeModel::Private::MakeChildVersePath(VersePath, FieldName.ToString()), OverrideValue);
	FModelBuilder::SetMemberOrigin(*OverrideField, EVerseCodeModelMemberOrigin::Override);
	FModelBuilder::SetMemberWriteIntent(*OverrideField, EVerseCodeModelWriteIntent::Insert);
	FModelBuilder::SetFieldInitializer(*OverrideField, ReplacementValue.IsValid() ? EVerseCodeModelFieldInitializer::Declared : Field.GetInitializer());
	FModelBuilder::SetFieldStorage(*OverrideField, Field.GetStorage());
	FModelBuilder::SetFieldHasAccessors(*OverrideField, Field.HasAccessors());
	// The overridden level, never stated: an override that restates one is error 3650.
	FModelBuilder::GetMutableAccess(*OverrideField).Reset(Field.GetAccess().GetSpecifier(), /*bInExplicit*/ false);
	FModelBuilder::SetFieldOverridden(*OverrideField, Field.GetVersePath(), FVerseCodeModelDefaultValue(InheritedValueCopy).MakeInstance());
	CodeModel.Renames->RecordRenameDependent(Field, *this);
	FModelBuilder::SetMemberOwner(*OverrideField, this);
	Fields.Add(OverrideField);
	return OverrideField;
}

/** A concrete class that would be left with no value for the field once Override, at Class, stops shadowing what it overrides. */
static const FVerseCodeModelClass* FindClassLeftWithoutValue(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class, const FVerseCodeModelField& Override)
{
	if (Override.GetOrigin() != EVerseCodeModelMemberOrigin::Override || Override.IsDeclarationRemoved())
	{
		return nullptr;
	}

	TSharedPtr<const FVerseCodeModelField> Inherited = CodeModel.FindField(Override.GetOverriddenVersePath()).Pin();
	while (Inherited.IsValid() && Inherited->IsDeclarationRemoved() && Inherited->GetOverriddenVersePath().IsValid())
	{
		Inherited = CodeModel.FindField(Inherited->GetOverriddenVersePath()).Pin();
	}

	const TSharedPtr<const FVerseCodeModelValue> InheritedValue = Inherited.IsValid() ? Inherited->GetValue().Pin() : TSharedPtr<const FVerseCodeModelValue>();
	if (!InheritedValue.IsValid()
		|| Inherited->GetOrigin() != EVerseCodeModelMemberOrigin::Declared
		|| Inherited->HasAccessors()
		|| Inherited->GetInitializer() == EVerseCodeModelFieldInitializer::Declared
		|| (UE::VerseCodeModel::FModelBuilder::GetFieldSourceInitializer(*Inherited) == EVerseCodeModelFieldInitializer::Missing && InheritedValue->IsEdited()))
	{
		return nullptr;
	}

	if (Class.HasSpecifier(EVerseCodeModelClassSpecifier::Concrete))
	{
		return &Class;
	}
	return UE::VerseCodeModel::FModelBuilder::FindConcreteImplementorWithoutValue(*Inherited, &Override);
}

TVerseCodeModelNodeResult<const FVerseCodeModelField> FVerseCodeModelClass::ClearFieldOverride(FName FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = GetMutableField(FieldName).Pin();
	if (!Field.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoField", "'{0}' has no field '{1}'."), VersePath.AsText(), FText::FromName(FieldName)));
	}

	if (const FVerseCodeModelClass* LeftWithoutValue = FindClassLeftWithoutValue(CodeModel, *this, *Field))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("DroppedOverrideLeavesNoValue", "'{0}' cannot drop its override of '{1}': the field it inherits has no value, which concrete '{2}' needs."),
			VersePath.AsText(), FText::FromName(FieldName), LeftWithoutValue->GetVersePath().AsText()));
	}

	// Nothing written yet, so there is no declaration to take out - forgetting the request is enough.
	if (Field->IsOverridePending())
	{
		// Its edits already reached the runtime, and only while this class holds the field does its value have
		// an address to take them back through.
		if (const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin())
		{
			UE::VerseCodeModel::Private::RevertRuntimeWrites(*Value);
		}

		UE::VerseCodeModel::FModelBuilder::SetMemberOwner(*Field, nullptr);
		Fields.Remove(Field.ToSharedRef());

		const TSharedPtr<const FVerseCodeModelField> Inherited = GetField(FieldName).Pin();
		if (!Inherited.IsValid())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("DroppedOverrideNotInherited", "'{0}' dropped its override of '{1}', which it no longer inherits."), VersePath.AsText(), FText::FromName(FieldName)));
		}

		return Inherited.ToSharedRef();
	}

	// Written and seen by a build, so the declaration has to come out of the source. The field stays,
	// showing the value it will inherit once it does, rather than vanishing from a class that still has
	// the member.
	if (Field->GetOrigin() == EVerseCodeModelMemberOrigin::Override
		&& !Field->IsDeclarationRemoved())
	{
		// The value recorded at extraction is the overridden declaration's as it was then; an unsaved edit to it since
		// is what the field now inherits, so the live declaration is taken when the model holds it.
		const TSharedPtr<FVerseCodeModelValue> Recorded = UE::VerseCodeModel::FModelBuilder::GetFieldOverriddenValue(*Field);
		if (const TSharedPtr<const FVerseCodeModelField> Overridden = CodeModel.FindField(Field->GetOverriddenVersePath()).Pin();
			Recorded.IsValid() && Overridden.IsValid() && Overridden.Get() != Field.Get())
		{
			if (const TSharedPtr<const FVerseCodeModelValue> Current = Overridden->GetValue().Pin())
			{
				UE::VerseCodeModel::FModelBuilder::SetFieldOverriddenValue(*Field, FVerseCodeModelDefaultValue(Current.ToSharedRef()).MakeInstance());
			}
		}

		if (!UE::VerseCodeModel::FModelBuilder::RestoreOverriddenValue(*Field))
		{
			return FVerseCodeModelResult::Refused(FText::Format(
				LOCTEXT("OverriddenValueNotRecorded", "'{0}' overrides '{1}' but the inherited declaration was not recorded, so its value cannot be restored."),
				VersePath.AsText(), FText::FromName(FieldName)));
		}

		UE::VerseCodeModel::FModelBuilder::SetMemberWriteIntent(*Field, EVerseCodeModelWriteIntent::Remove);
		return Field.ToSharedRef();
	}

	return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoOverrideToDrop", "'{0}' has no override of '{1}' to drop."), VersePath.AsText(), FText::FromName(FieldName)));
}

const FVerseCodeModelAccess& FVerseCodeModelClass::GetAccess() const
{
	return Access;
}

bool FVerseCodeModelClass::IsAccessEditable() const
{
	return CanStateAccessLevel(Access.GetLevel());
}

const TCHAR* LexToString(EVerseCodeModelClassSpecifier Specifier)
{
	static_assert(static_cast<uint8>(EVerseCodeModelClassSpecifier::Count) == 8, "A class specifier was added or removed: give LexToString its spelling, then update this count.");

	switch (Specifier)
	{
	case EVerseCodeModelClassSpecifier::Abstract:
		return TEXT("abstract");
	case EVerseCodeModelClassSpecifier::Unique:
		return TEXT("unique");
	case EVerseCodeModelClassSpecifier::Final:
		return TEXT("final");
	case EVerseCodeModelClassSpecifier::FinalSuper:
		return TEXT("final_super");
	case EVerseCodeModelClassSpecifier::FinalSuperBase:
		return TEXT("final_super_base");
	case EVerseCodeModelClassSpecifier::Concrete:
		return TEXT("concrete");
	case EVerseCodeModelClassSpecifier::Castable:
		return TEXT("castable");
	case EVerseCodeModelClassSpecifier::Persistable:
		return TEXT("persistable");
	default:
		return TEXT("");
	}
}

const TArray<EVerseCodeModelClassSpecifier>& FVerseCodeModelClass::GetSpecifiers() const
{
	return Specifiers;
}

bool FVerseCodeModelClass::HasSpecifier(EVerseCodeModelClassSpecifier Specifier) const
{
	return Specifiers.Contains(Specifier);
}

/** Whether the compiler takes Specifier on a macro of that kind, as the KindRule tests compile each pair. */
static bool KindTakesSpecifier(EVerseCodeModelClassKind Kind, EVerseCodeModelClassSpecifier Specifier)
{
	static_assert(static_cast<uint8>(EVerseCodeModelClassSpecifier::Count) == 8, "A class specifier was added or removed: say which kinds take it, then update this count.");

	switch (Specifier)
	{
	case EVerseCodeModelClassSpecifier::Abstract:
	case EVerseCodeModelClassSpecifier::Final:
		return Kind == EVerseCodeModelClassKind::Class;
	// final_super is not compiled on an interface by any test: it needs a final_super_base supertype to compile at all.
	case EVerseCodeModelClassSpecifier::Unique:
	case EVerseCodeModelClassSpecifier::Castable:
	case EVerseCodeModelClassSpecifier::FinalSuper:
	case EVerseCodeModelClassSpecifier::FinalSuperBase:
		return Kind != EVerseCodeModelClassKind::Struct;
	case EVerseCodeModelClassSpecifier::Concrete:
	case EVerseCodeModelClassSpecifier::Persistable:
		return Kind != EVerseCodeModelClassKind::Interface;
	case EVerseCodeModelClassSpecifier::Count:
		break;
	}

	checkf(false, TEXT("Unhandled EVerseCodeModelClassSpecifier %d"), static_cast<int32>(Specifier));
	return false;
}

static const TCHAR* GetClassKindName(EVerseCodeModelClassKind Kind)
{
	switch (Kind)
	{
	case EVerseCodeModelClassKind::Class:
		return TEXT("a class");
	case EVerseCodeModelClassKind::Interface:
		return TEXT("an interface");
	case EVerseCodeModelClassKind::Struct:
		return TEXT("a struct");
	}

	checkf(false, TEXT("Unhandled EVerseCodeModelClassKind %d"), static_cast<int32>(Kind));
	return TEXT("");
}

FVerseCodeModelResult FVerseCodeModelClass::CanAddSpecifier(EVerseCodeModelClassSpecifier Specifier) const
{
	if (WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoSpecifier", "'{0}' is being removed, so its declaration takes no specifier."), VersePath.AsText()));
	}

	if (Specifier >= EVerseCodeModelClassSpecifier::Count)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotASpecifier", "'{0}' was given something that is not a class specifier."), VersePath.AsText()));
	}

	if (!KindTakesSpecifier(ClassKind, Specifier))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("KindTakesNoSpecifier", "'{0}' is {1}, which cannot be <{2}>."), VersePath.AsText(), FText::FromString(GetClassKindName(ClassKind)), FText::FromString(LexToString(Specifier))));
	}

	// Stricter than the compiler for a class in a package below Verse version 1, where this is still a warning.
	if (Specifier == EVerseCodeModelClassSpecifier::Unique && !CodeModel.Reader->DoClassEffectsAllocate(Effects))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("UniqueNeedsAllocates", "'{0}' cannot be <unique>: a <unique> class allocates when it is constructed, which {1} does not allow."), VersePath.AsText(), FText::FromString(Effects.ToText())));
	}

	if (ClassKind == EVerseCodeModelClassKind::Class)
	{
		const bool bUniqueWithPersistable =
			(Specifier == EVerseCodeModelClassSpecifier::Unique && HasSpecifier(EVerseCodeModelClassSpecifier::Persistable))
			|| (Specifier == EVerseCodeModelClassSpecifier::Persistable && HasSpecifier(EVerseCodeModelClassSpecifier::Unique));
		if (bUniqueWithPersistable)
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("PersistableNotUnique", "'{0}' cannot be <{1}>: a <persistable> class cannot be <unique>."), VersePath.AsText(), FText::FromString(LexToString(Specifier))));
		}

		if (Specifier == EVerseCodeModelClassSpecifier::Persistable)
		{
			for (const FVerseCodeModelSupertype& Supertype : Supertypes)
			{
				const TSharedPtr<const FVerseCodeModelClass> SuperClass = Supertype.IsRemoved() ? nullptr : CodeModel.FindClass(Supertype.GetVersePath()).Pin();
				if (SuperClass.IsValid() && SuperClass->GetClassKind() == EVerseCodeModelClassKind::Class && !SuperClass->HasSpecifier(EVerseCodeModelClassSpecifier::Persistable))
				{
					return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("PersistableNeedsPersistableSuperclass", "'{0}' cannot be <persistable>: its superclass '{1}' is not <persistable>."), VersePath.AsText(), Supertype.GetVersePath().AsText()));
				}
			}
		}
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::AddSpecifier(EVerseCodeModelClassSpecifier Specifier)
{
	if (const FVerseCodeModelResult Check = CanAddSpecifier(Specifier); !Check)
	{
		return Check;
	}

	Specifiers.AddUnique(Specifier);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::RemoveSpecifier(EVerseCodeModelClassSpecifier Specifier)
{
	if (WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoSpecifier", "'{0}' is being removed, so its declaration takes no specifier."), VersePath.AsText()));
	}

	if (Specifiers.Remove(Specifier) == 0)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SpecifierNotThere", "'{0}' has no '{1}' specifier to take off."), VersePath.AsText(), FText::FromString(LexToString(Specifier))));
	}

	return FVerseCodeModelResult::Ok();
}

const FVerseCodeModelEffectSet& FVerseCodeModelClass::GetEffects() const
{
	return Effects;
}

FVerseCodeModelResult FVerseCodeModelClass::CanSetEffects(const FVerseCodeModelEffectSet& InEffects) const
{
	if (WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoEffect", "'{0}' is being removed, so its declaration takes no effect."), VersePath.AsText()));
	}

	const FVerseCodeModelAccessCheck Check = CodeModel.Reader->CheckClassEffects(InEffects);
	if (!Check.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("EffectsNotAllowed", "'{0}' cannot state {1}: {2}"), VersePath.AsText(), FText::FromString(InEffects.ToText()), FText::FromString(Check.Reason)));
	}

	const auto Refuse = [this, &InEffects](const FText& Why)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("EffectsDoNotFit", "'{0}' cannot state {1}: {2}"), VersePath.AsText(), FText::FromString(InEffects.ToText()), Why));
	};

	if (InEffects.Has(EVerseCodeModelEffect::Predicts))
	{
		if (ClassKind != EVerseCodeModelClassKind::Struct && !CodeModel.Reader->CanClassOrInterfaceStatePredicts(UE::VerseCodeModel::Private::GetProgramVersePath(*this)))
		{
			return Refuse(LOCTEXT("PredictsOnStructOnly", "<predicts> is only allowed on a struct."));
		}

		if (!BlockClauses.IsEmpty())
		{
			return Refuse(LOCTEXT("PredictsWithBlockClause", "a <predicts> class takes no block clause."));
		}
	}

	if (!CodeModel.Reader->DoClassEffectsAllocate(InEffects))
	{
		if (Specifiers.Contains(EVerseCodeModelClassSpecifier::Unique))
		{
			return Refuse(LOCTEXT("UniqueAllocates", "a <unique> class allocates when it is constructed."));
		}

		const bool bDeclaresVar = Fields.ContainsByPredicate([](const TSharedRef<FVerseCodeModelField>& Field)
			{
				return !Field->IsDeclarationRemoved() && Field->GetStorage() == EVerseCodeModelFieldStorage::Var;
			});
		if (bDeclaresVar)
		{
			return Refuse(LOCTEXT("VarAllocates", "a var field allocates when the class is constructed."));
		}
	}

	for (const FVerseCodeModelSupertype& Supertype : Supertypes)
	{
		const TSharedPtr<const FVerseCodeModelClass> SuperClass = Supertype.IsRemoved() ? nullptr : CodeModel.FindClass(Supertype.GetVersePath()).Pin();
		if (SuperClass.IsValid() && !CodeModel.Reader->DoClassEffectsCover(InEffects, SuperClass->GetEffects()))
		{
			return Refuse(FText::Format(LOCTEXT("SupertypeEffectsNotCovered", "constructing it could no longer do all that constructing '{0}' may do."), Supertype.GetVersePath().AsText()));
		}
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::SetEffects(const FVerseCodeModelEffectSet& InEffects)
{
	if (const FVerseCodeModelResult CanSet = CanSetEffects(InEffects); !CanSet)
	{
		return CanSet;
	}

	Effects = InEffects;
	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModelClass::HasEffect(EVerseCodeModelEffect Effect) const
{
	return Effects.Has(Effect);
}

FVerseCodeModelResult FVerseCodeModelClass::CanAddEffect(EVerseCodeModelEffect Effect) const
{
	if (Effect >= EVerseCodeModelEffect::Count)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotAnEffect", "'{0}' was given something that is not an effect."), VersePath.AsText()));
	}

	FVerseCodeModelEffectSet NewEffects = Effects;
	NewEffects.Add(Effect);
	return CanSetEffects(NewEffects);
}

FVerseCodeModelResult FVerseCodeModelClass::AddEffect(EVerseCodeModelEffect Effect)
{
	if (const FVerseCodeModelResult CanAdd = CanAddEffect(Effect); !CanAdd)
	{
		return CanAdd;
	}

	Effects.Add(Effect);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::CanRemoveEffect(EVerseCodeModelEffect Effect) const
{
	if (!Effects.Has(Effect))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("EffectNotThere", "'{0}' has no '{1}' effect to take off."), VersePath.AsText(), FText::FromString(Effect < EVerseCodeModelEffect::Count ? LexToString(Effect) : TEXT("?"))));
	}

	FVerseCodeModelEffectSet NewEffects = Effects;
	NewEffects.Remove(Effect);
	return CanSetEffects(NewEffects);
}

FVerseCodeModelResult FVerseCodeModelClass::RemoveEffect(EVerseCodeModelEffect Effect)
{
	if (const FVerseCodeModelResult CanRemove = CanRemoveEffect(Effect); !CanRemove)
	{
		return CanRemove;
	}

	Effects.Remove(Effect);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::CanSetAccess(const FVerseCodeModelAccessSpecifier& NewAccess) const
{
	if (!IsAccessEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AccessNotRewritten", "'{0}' states an access level this model does not rewrite."), VersePath.AsText()));
	}

	if (!CanStateAccessLevel(NewAccess.GetLevel()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AccessLevelNotGiven", "'{0}' cannot be given a '{1}' access level from here."), VersePath.AsText(), FText::FromString(NewAccess.ToText())));
	}

	if (NewAccess.GetLevel() == EVerseCodeModelAccess::Private || NewAccess.GetLevel() == EVerseCodeModelAccess::Protected)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleDefinitionAccess", "'{0}' is a definition of a module, which cannot be {1}."), VersePath.AsText(), FText::FromString(NewAccess.ToText())));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::SetAccess(const FVerseCodeModelAccessSpecifier& NewAccess)
{
	if (const FVerseCodeModelResult Check = CanSetAccess(NewAccess); !Check)
	{
		return Check;
	}

	Access.SetSpecifier(NewAccess);
	// The save writes any level other than the source's, and a build reads back a written level as stated.
	Access.SetExplicit(Access.IsExplicitInSource() || !(NewAccess == Access.GetSourceSpecifier()));
	return FVerseCodeModelResult::Ok();
}

const FVerseCodeModelAccess& FVerseCodeModelClass::GetConstructorAccess() const
{
	return ConstructorAccess;
}

bool FVerseCodeModelClass::IsConstructorAccessEditable() const
{
	return ClassKind != EVerseCodeModelClassKind::Interface
		&& (!ConstructorAccess.IsExplicit() || CanStateAccessLevel(ConstructorAccess.GetLevel()));
}

FVerseCodeModelResult FVerseCodeModelClass::CanSetConstructorAccess(const FVerseCodeModelAccessSpecifier& NewAccess) const
{
	if (!IsConstructorAccessEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ConstructorAccessNotRewritten", "'{0}' has no constructor access level this model rewrites."), VersePath.AsText()));
	}

	if (!CanStateAccessLevel(NewAccess.GetLevel()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ConstructorAccessLevelNotGiven", "'{0}' cannot be given a '{1}' constructor access level from here."), VersePath.AsText(), FText::FromString(NewAccess.ToText())));
	}

	if (NewAccess.GetLevel() == EVerseCodeModelAccess::Private
		|| (NewAccess.GetLevel() == EVerseCodeModelAccess::Protected && ClassKind != EVerseCodeModelClassKind::Class))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ConstructorAccessForKind", "'{0}' is {1}, whose constructor cannot be {2}."), VersePath.AsText(), FText::FromString(GetClassKindName(ClassKind)), FText::FromString(NewAccess.ToText())));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::SetConstructorAccess(const FVerseCodeModelAccessSpecifier& NewAccess)
{
	if (const FVerseCodeModelResult Check = CanSetConstructorAccess(NewAccess); !Check)
	{
		return Check;
	}

	ConstructorAccess.SetSpecifier(NewAccess);
	ConstructorAccess.SetExplicit(true);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::ClearConstructorAccess()
{
	if (!IsConstructorAccessEditable())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ConstructorAccessNotRewritten", "'{0}' has no constructor access level this model rewrites."), VersePath.AsText()));
	}

	ConstructorAccess.SetExplicit(false);
	// What uLang gives a macro that states none (CClass::DerivedConstructorAccessLevel), whatever the class's own level.
	ConstructorAccess.SetSpecifier(EVerseCodeModelAccess::Public);
	return FVerseCodeModelResult::Ok();
}

const TArray<FVerseCodeModelSupertype>& FVerseCodeModelClass::GetSupertypes() const
{
	return Supertypes;
}

/** What a super named by path alone stands for: the one on its way out as the source spells it, type arguments included, or the path with none. */
static FVerseCodeModelType GetSupertypeNamedByPath(const TArray<FVerseCodeModelSupertype>& Supertypes, const UE::Core::FVersePath& SupertypeVersePath)
{
	const FVerseCodeModelSupertype* Existing = Supertypes.FindByPredicate(
		[&SupertypeVersePath](const FVerseCodeModelSupertype& Supertype)
		{
			return Supertype.GetVersePath() == SupertypeVersePath;
		});
	return Existing != nullptr && Existing->IsRemoved() ? Existing->Type : FVerseCodeModelType::Named(SupertypeVersePath);
}

FVerseCodeModelResult FVerseCodeModelClass::CanAddSupertype(const UE::Core::FVersePath& SupertypeVersePath) const
{
	return CanAddSupertype(GetSupertypeNamedByPath(Supertypes, SupertypeVersePath));
}

FVerseCodeModelResult FVerseCodeModelClass::CanAddSupertype(const FVerseCodeModelType& SupertypeType) const
{
	const UE::Core::FVersePath& SupertypeVersePath = SupertypeType.GetVersePath();
	if (!SupertypeVersePath.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SupertypeNamesNoPath", "A supertype of '{0}' names no Verse path."), VersePath.AsText()));
	}

	if (SupertypeType.GetKind() != EVerseCodeModelTypeKind::Named)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SupertypeNotNamed", "'{0}' cannot inherit '{1}': only a class or an interface can be inherited."), VersePath.AsText(), FText::FromString(SupertypeType.ToDisplayText())));
	}

	if (!SupertypeType.IsSupported())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SupertypeArgumentNotWritable", "'{0}' cannot inherit '{1}': the model cannot write one of its type arguments."), VersePath.AsText(), FText::FromString(SupertypeType.ToDisplayText())));
	}

	// Inheriting itself is a compile error uLang reports by clearing the class's super edges outright,
	// which would leave the model describing a class the program no longer agrees with.
	if (SupertypeVersePath == VersePath)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InheritsItself", "'{0}' cannot inherit itself."), VersePath.AsText()));
	}

	if (ClassKind == EVerseCodeModelClassKind::Struct)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("StructHasNoSupertypes", "'{0}' is a struct, which cannot have supertypes."), VersePath.AsText()));
	}

	const FVerseCodeModelSupertype* Existing = Supertypes.FindByPredicate(
		[&SupertypeVersePath](const FVerseCodeModelSupertype& Supertype)
		{
			return Supertype.GetVersePath() == SupertypeVersePath;
		});
	if (Existing != nullptr)
	{
		// Putting a super back takes nothing out of the declaration, which still spells the arguments it had.
		if (Existing->IsRemoved())
		{
			if (Existing->Type != SupertypeType)
			{
				return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SupertypeRemovedWithOtherArguments", "'{0}' is dropping '{1}' as a supertype, so it cannot inherit '{2}' before it is saved."), VersePath.AsText(), FText::FromString(Existing->Type.ToDisplayText()), FText::FromString(SupertypeType.ToDisplayText())));
			}

			return FVerseCodeModelResult::Ok();
		}

		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyInherits", "'{0}' already inherits '{1}'."), VersePath.AsText(), SupertypeVersePath.AsText()));
	}

	const TSharedPtr<FVerseCodeModelClass> SuperClass = CodeModel.FindClass(SupertypeVersePath).Pin();
	if (SuperClass.IsValid() && SuperClass->IsSubtypeOf(VersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InheritanceCycle", "'{0}' already inherits '{1}', so it cannot be its supertype."), SupertypeVersePath.AsText(), VersePath.AsText()));
	}

	if (SuperClass.IsValid() && SuperClass->GetClassKind() == EVerseCodeModelClassKind::Struct)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("StructNotInherited", "'{0}' is a struct, which cannot be inherited."), SupertypeVersePath.AsText()));
	}

	if (SuperClass.IsValid() && SuperClass->HasSpecifier(EVerseCodeModelClassSpecifier::Final))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("FinalNotInherited", "'{0}' is final, which cannot be inherited."), SupertypeVersePath.AsText()));
	}

	if (SuperClass.IsValid() && !CodeModel.Reader->DoClassEffectsCover(Effects, SuperClass->GetEffects()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SupertypeNeedsMoreEffects", "'{0}' cannot inherit '{1}': constructing '{1}' may do more than the effects of '{0}' allow."), VersePath.AsText(), SupertypeVersePath.AsText()));
	}

	if (SuperClass.IsValid() && SuperClass->GetClassKind() == EVerseCodeModelClassKind::Class)
	{
		if (ClassKind == EVerseCodeModelClassKind::Interface)
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InterfaceInheritsInterfaces", "'{0}' is an interface, which can only inherit interfaces."), VersePath.AsText()));
		}

		for (const FVerseCodeModelSupertype& Supertype : Supertypes)
		{
			const TSharedPtr<FVerseCodeModelClass> Named =
				Supertype.IsRemoved() ? nullptr : CodeModel.FindClass(Supertype.GetVersePath()).Pin();
			if (Named.IsValid() && Named->GetClassKind() == EVerseCodeModelClassKind::Class)
			{
				return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyHasSuperclass", "'{0}' already has '{1}' as its superclass."), VersePath.AsText(), Supertype.GetVersePath().AsText()));
			}
		}
	}

	const FVerseCodeModelAccessCheck AccessCheck = CodeModel.Validation().CanInherit(VersePath, SupertypeVersePath);
	if (!AccessCheck.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("CannotInherit", "'{0}' cannot inherit '{1}': {2}"), VersePath.AsText(), SupertypeVersePath.AsText(), FText::FromString(AccessCheck.Reason)));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::AddSupertype(const UE::Core::FVersePath& SupertypeVersePath)
{
	return AddSupertype(GetSupertypeNamedByPath(Supertypes, SupertypeVersePath));
}

FVerseCodeModelResult FVerseCodeModelClass::AddSupertype(const FVerseCodeModelType& SupertypeType)
{
	if (const FVerseCodeModelResult CanAdd = CanAddSupertype(SupertypeType); !CanAdd)
	{
		return CanAdd;
	}

	// Put back rather than named a second time: the declaration still has it, so all that was
	// pending was taking it out.
	if (FVerseCodeModelSupertype* Existing = FindSupertype(SupertypeType.GetVersePath()))
	{
		Existing->WriteIntent = EVerseCodeModelWriteIntent::Keep;
		return FVerseCodeModelResult::Ok();
	}

	// A superclass is listed first, as a build lists it, wherever the declaration comes to name it.
	const bool bIsSuperclass = CodeModel.Query().GetVersePathKind(SupertypeType.GetVersePath()) == EVersePathKind::Class;
	Supertypes.Insert(FVerseCodeModelSupertype{ SupertypeType, EVerseCodeModelWriteIntent::Insert }, bIsSuperclass ? 0 : Supertypes.Num());
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::RemoveSupertype(const UE::Core::FVersePath& SupertypeVersePath)
{
	const int32 Index = Supertypes.IndexOfByPredicate(
		[&SupertypeVersePath](const FVerseCodeModelSupertype& Supertype)
		{
			return Supertype.GetVersePath() == SupertypeVersePath;
		});

	if (Index == INDEX_NONE)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotASupertype", "'{0}' does not declare '{1}' as a supertype."), VersePath.AsText(), SupertypeVersePath.AsText()));
	}

	FVerseCodeModelSupertype& Supertype = Supertypes[Index];
	if (Supertype.IsRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("SupertypeAlreadyRemoved", "'{0}' is already dropping '{1}' as a supertype."), VersePath.AsText(), SupertypeVersePath.AsText()));
	}

	const auto GetSupertypeVersePaths = [this]()
	{
		const TArray<TSharedRef<const FVerseCodeModelField>> SupertypeFields = GetSupertypeFields();

		TSet<UE::Core::FVersePath> VersePaths;
		VersePaths.Reserve(SupertypeFields.Num());
		for (const TSharedRef<const FVerseCodeModelField>& Field : SupertypeFields)
		{
			VersePaths.Add(Field->GetVersePath());
			if (const UE::Core::FVersePath FieldSourceVersePath = Field->GetSourceVersePath(); FieldSourceVersePath.IsValid())
			{
				VersePaths.Add(FieldSourceVersePath);
			}
		}

		return VersePaths;
	};

	const TSet<UE::Core::FVersePath> ReachedVersePaths = GetSupertypeVersePaths();

	// Nothing in the file names it, so there is nothing for a save to take out and no reason to keep the
	// entry around - unlike a declared one, which stays visible until a build has seen it go.
	if (Supertype.WriteIntent == EVerseCodeModelWriteIntent::Insert)
	{
		Supertypes.RemoveAt(Index);
	}
	else
	{
		Supertype.WriteIntent = EVerseCodeModelWriteIntent::Remove;
	}

	const TSet<UE::Core::FVersePath> StillReachedVersePaths = GetSupertypeVersePaths();

	for (int32 FieldIndex = Fields.Num() - 1; FieldIndex >= 0; --FieldIndex)
	{
		FVerseCodeModelField& Field = *Fields[FieldIndex];
		if (Field.GetOrigin() != EVerseCodeModelMemberOrigin::Override
			|| !ReachedVersePaths.Contains(Field.GetOverriddenVersePath())
			|| StillReachedVersePaths.Contains(Field.GetOverriddenVersePath()))
		{
			continue;
		}

		if (Field.IsOverridePending())
		{
			UE::VerseCodeModel::FModelBuilder::SetMemberOwner(Field, nullptr);
			Fields.RemoveAt(FieldIndex);
		}
		else
		{
			UE::VerseCodeModel::FModelBuilder::SetMemberWriteIntent(Field, EVerseCodeModelWriteIntent::Remove);
		}
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelSupertype* FVerseCodeModelClass::FindSupertype(const UE::Core::FVersePath& SupertypeVersePath)
{
	return Supertypes.FindByPredicate(
		[&SupertypeVersePath](const FVerseCodeModelSupertype& Supertype)
		{
			return Supertype.GetVersePath() == SupertypeVersePath;
		});
}

const TArray<FVerseCodeModelAttribute>& FVerseCodeModelClass::GetAttributes() const
{
	return AttributeList.Attributes;
}

FVerseCodeModelResult FVerseCodeModelClass::CanAddAttribute(const UE::Core::FVersePath& AttributeClassVersePath) const
{
	if (WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoAttribute", "'{0}' is being removed, so its declaration takes no attribute."), VersePath.AsText()));
	}

	if (!AttributeClassVersePath.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeNamesNoPath", "An attribute of '{0}' names no Verse path."), VersePath.AsText()));
	}

	if (AttributeList.FindOfClass(AttributeClassVersePath) != nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyHasAttribute", "'{0}' already has '{1}'."), VersePath.AsText(), AttributeClassVersePath.AsText()));
	}

	const FVerseCodeModelAccessCheck Check = CodeModel.Validation().CanApplyAttribute(VersePath, AttributeClassVersePath);
	if (!Check.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("CannotTakeAttribute", "'{0}' cannot take '{1}': {2}"), VersePath.AsText(), AttributeClassVersePath.AsText(), FText::FromString(Check.Reason)));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelClass::AddAttribute(const UE::Core::FVersePath& AttributeClassVersePath)
{
	FVerseCodeModelResult Result = CanAddAttribute(AttributeClassVersePath);
	if (Result)
	{
		ReleaseAttributeArguments();
		AttributeList.Add(AttributeClassVersePath, nullptr, VersePath.AsText(), Result);
		HoldAttributeArguments();
	}
	return Result;
}

TVerseCodeModelNodeResult<FVerseCodeModelValue> FVerseCodeModelClass::AddAttribute(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments)
{
	FVerseCodeModelResult Result = CanAddAttribute(AttributeClassVersePath);
	if (!Result)
	{
		return Result;
	}

	ReleaseAttributeArguments();
	const FVerseCodeModelAttribute* Added = AttributeList.Add(AttributeClassVersePath, Arguments, VersePath.AsText(), Result);
	HoldAttributeArguments();
	if (Added == nullptr)
	{
		return Result;
	}

	return Added->Value.ToSharedRef();
}

FVerseCodeModelResult FVerseCodeModelClass::RemoveAttribute(const UE::Core::FVersePath& AttributeClassVersePath)
{
	if (WriteIntent == EVerseCodeModelWriteIntent::Remove)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("RemovedTakesNoAttribute", "'{0}' is being removed, so its declaration takes no attribute."), VersePath.AsText()));
	}

	ReleaseAttributeArguments();
	const FVerseCodeModelResult Result = AttributeList.RemoveOfClass(AttributeClassVersePath, VersePath.AsText());
	HoldAttributeArguments();
	return Result;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelClass::GetMutableAttributeValue(const UE::Core::FVersePath& AttributeClassVersePath)
{
	return AttributeList.GetMutableValue(AttributeClassVersePath);
}

bool FVerseCodeModelClass::IsModified() const
{
	// Nothing of a generated class is pending for a save: no file takes it, and its generator declares it whole each time.
	if (Authorship == EVerseCodeModelClassAuthorship::Generated)
	{
		return false;
	}

	if (WriteIntent != EVerseCodeModelWriteIntent::Keep)
	{
		return true;
	}

	if (Access.IsChanged() || ConstructorAccess.IsChanged() || Specifiers != SourceSpecifiers || !(Effects == SourceEffects))
	{
		return true;
	}

	if ((SourceVersePath.IsValid() && SourceVersePath != VersePath) || !RenamedReferences.IsEmpty())
	{
		return true;
	}

	// A super list entry waiting to be written or taken out is a change with no field behind it, so it is
	// answered before the fields are walked at all.
	for (const FVerseCodeModelSupertype& Supertype : Supertypes)
	{
		if (Supertype.WriteIntent != EVerseCodeModelWriteIntent::Keep)
		{
			return true;
		}
	}

	if (AttributeList.IsChanged())
	{
		return true;
	}

	if (AreMembersModified())
	{
		return true;
	}

	// A moved block clause counts itself modified, so the count only has to catch the ones taken off the end.
	if (BlockClauses.Num() != SourceBlockClauseNum)
	{
		return true;
	}

	for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : BlockClauses)
	{
		if (BlockClause->IsModified())
		{
			return true;
		}
	}

	return false;
}

void FVerseCodeModelClass::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	FVerseCodeModelScope::GetChildNodes(OutChildren);
	OutChildren.Reserve(OutChildren.Num() + BlockClauses.Num());
	for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : BlockClauses)
	{
		OutChildren.Add(&BlockClause.Get());
	}
	AttributeList.GetArgumentNodes(OutChildren);
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelClass::GetStepTo(const FVerseCodeModelNode& Child) const
{
	if (const FVerseCodeModelBlockClause* BlockClause = CastNode<FVerseCodeModelBlockClause>(&Child))
	{
		const int32 Index = UE::VerseCodeModel::FModelBuilder::FindBlockClauseIndex(*this, *BlockClause);
		if (Index == INDEX_NONE)
		{
			return TOptional<FVerseCodeModelNodeStep>();
		}

		FVerseCodeModelNodeStep Step;
		Step.Slot = UE::VerseCodeModel::Slots::BlockClause;
		Step.BlockClauseIndex = Index;
		return Step;
	}

	if (TOptional<FVerseCodeModelNodeStep> ArgumentStep = AttributeList.GetStepToArgument(Child); ArgumentStep.IsSet())
	{
		return ArgumentStep;
	}

	return FVerseCodeModelScope::GetStepTo(Child);
}

const FVerseCodeModelNode* FVerseCodeModelClass::FindChild(const FVerseCodeModelNodeStep& Step) const
{
	if (Step.IsIndex())
	{
		return nullptr;
	}

	if (Step.BlockClauseIndex != INDEX_NONE)
	{
		return Step.Slot == UE::VerseCodeModel::Slots::BlockClause && BlockClauses.IsValidIndex(Step.BlockClauseIndex)
			? &BlockClauses[Step.BlockClauseIndex].Get()
			: nullptr;
	}

	if (const FVerseCodeModelNode* Argument = AttributeList.FindArgument(Step))
	{
		return Argument;
	}

	return FVerseCodeModelScope::FindChild(Step);
}

#undef LOCTEXT_NAMESPACE
