// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UnionQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - every effect attribute of the macro's name is read
// 3 - a variant of a parametric union: its value domain sees the function's type variables, and it makes the function's union
// 4 - a function in type position as the value domain is reported
static constexpr uint32 GUnionVariantTypeQueryVersion = 4;

// 1 - initial version
// 2 - reports what GetAccessLevelFromAttributes of the legacy compiler reports of the attributes of the macro's name
// 3 - a parametric union, the body of a function with no return type
static constexpr uint32 GUnionSpecifiersQueryVersion = 3;

// 1 - initial version
// 2 - every effect attribute of the macro's name is read
// 3 - a parametric union: its name is that of its function with its parameters, it has none of its function's attributes,
//     and it is not `persistable`
static constexpr uint32 GUnionValidationQueryVersion = 3;

static void RegisterUnionQueries(IQuerySession& Session)
{
	FQueryRegistration& VariantType = Session.RegisterQuery(&UnionVariantTypeQuery, "UnionVariantTypeQuery")
		.AddVersion(GUnionVariantTypeQueryVersion);
	AddTypeExpressionAnalysis(VariantType);

	FQueryRegistration& Specifiers = Session.RegisterQuery(&UnionSpecifiersQuery, "UnionSpecifiersQuery")
		.AddVersion(GUnionSpecifiersQueryVersion);
	AddTypeDeclarationWords(Specifiers);
	AddAccessLevelAnalysis(Specifiers);

	FQueryRegistration& Validation = Session.RegisterQuery(&UnionValidationQuery, "UnionValidationQuery")
		.AddVersion(GUnionValidationQueryVersion);
	AddTypeExpressionAnalysis(Validation);
}
static const FQueryRegistrar GUnionQueriesRegistrar(&RegisterUnionQueries);

void AddUnionVariants(IQueryContext& Context, const TQueryHandle<FDefinition>& Type, const VerseInc::CExprMacroCall& UnionMacro, TOffsetArray<FTypeMember>& OutMembers)
{
	const TLazyQueryHandle<FScope> Scope(Context.Execute(ScopeQuery, MakeUnionScopeKey(Type)));

	// As AnalyzeMacroCall_Union (LSA:7140-7176): a variant of each member that is a definition with an element and a value
	// domain whose element is an identifier. One that repeats a name is a variant too.
	for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : UnionMacro.Clauses()[0].Exprs())
	{
		if (MemberAst->GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			continue;
		}
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*MemberAst);
		if (!Definition.Element() || !Definition.ValueDomain() || Definition.Element()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			continue;
		}
		const uLang::CUTF8String Name(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Definition.Element())._Symbol.GetText());
		OutMembers.Add(FTypeMember{Name, Context.Execute(DefinitionQuery, MakeAstNodeRef(Type.Get()->Node, *MemberAst), Scope, EDefinitionSite::UnionVariant), false});
	}
}

bool GetUnionTypes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Union, TQueryHandle<FType>& OutNegativeType, TQueryHandle<FType>& OutPositiveType)
{
	if (Union.Get()->Kind != EDeclarationKind::Function)
	{
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, Union).Get();
		check(Declared.Kind == ETypeExpressionKind::IsType);
		OutNegativeType = Declared.NegativeType;
		OutPositiveType = Declared.PositiveType;
		return true;
	}

	// What the function returns: the type type of the two (CExprUnionDefinition)
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Union).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		// TODO: a parametric union whose signature is not handled (FunctionSignatureQuery)
		return false;
	}
	const FTypeType* TypeType = GetNormalType(Signature.PositiveType.Get()->ReturnType).Get()->As<FTypeType>();
	check(TypeType != nullptr);
	OutNegativeType = TypeType->NegativeType;
	OutPositiveType = TypeType->PositiveType;
	return true;
}

// As the Deferred_Type task of a variant in AnalyzeMacroCall_Union (LSA:7228-7252)
void UnionVariantTypeQuery(IQueryContext& Context, TOutputHandle<FUnionVariantType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Variant)
{
	const FDefinition& Declaration = *Variant.Get();
	check(Declaration.Kind == EDeclarationKind::UnionVariant);
	const VerseInc::CExpressionBase& ValueDomain = *static_cast<const VerseInc::CExprDefinition&>(*Declaration.Node.Get()).ValueDomain();

	FUnionVariantType Result;
	FGlitchList Glitches;

	// The value domain, with the union as the scope (LSA:7214)
	Result.ValueDomain = Context.Execute(TypeExpressionQuery, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, ValueDomain));
	const FTypeExpression& TypeExpression = *Result.ValueDomain.Get();
	TQueryHandle<FType> NegativeType = TypeExpression.NegativeType;
	TQueryHandle<FType> PositiveType = TypeExpression.PositiveType;
	if (TypeExpression.Kind == ETypeExpressionKind::NotType)
	{
		// As GetTypeTypes: what is no type is reported, and the types are the unknown type
		ReportExpectedType(Glitches, ValueDomain, TypeExpression);
		NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		PositiveType = NegativeType;
	}
	else if (TypeExpression.Kind == ETypeExpressionKind::IsFunction)
	{
		// As GetTypeTypes of a function: reported, and the types are that of its parameters and what it returns
		ReportExpectedType(Glitches, ValueDomain, TypeExpression);
	}

	// The effects a use of the variant has: those of the attributes of the macro's name, by their plain names (LSA:7136).
	// What they report is of the union.
	const TQueryHandle<FDefinition>& Union = Declaration.Scope.Get()->Type;
	const VerseInc::CExprMacroCall* UnionMacro = GetUnionMacroCall(Context, *Union.Get());
	check(UnionMacro != nullptr);
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	TQueryHandle<FType> NegativeUnion;
	TQueryHandle<FType> PositiveUnion;
	if (TypeExpression.Kind != ETypeExpressionKind::NotHandled && GetUnionTypes(Context, Project, Union, NegativeUnion, PositiveUnion))
	{
		const FEffectSet UnionEffects = GetEffectsFromAttributes(*Union.Get()->Scope.Get(), *UnionMacro->Name(), Table, Table.EffectSets.Converges, nullptr);
		Result.Kind = EUnionVariantTypeKind::HasType;
		Result.NegativePayloadType = NegativeType;
		Result.PositivePayloadType = PositiveType;

		FTypeList PayloadElements;
		PayloadElements.Types.Add(PositiveType);
		Result.ConstructorType = Context.Execute(FunctionTypeQuery, GetOrCreateParamType(Context, MoveTemp(PayloadElements)), PositiveUnion, UnionEffects, FTypeVariableList(), false, true);
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

void UnionSpecifiersQuery(IQueryContext& Context, TOutputHandle<FUnionSpecifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Union)
{
	FUnionSpecifiers Result;

	const FDefinition& Declaration = *Union.Get();
	if (!IsSourceMember(Declaration) || GetUnionMacroCall(Context, Declaration) == nullptr)
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}
	Result.bUnion = true;

	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const TConstArrayView<FDefinitionAttribute> EffectAttributes = Context.Execute(DefinitionAttributesQuery, Project, Union).Get()->MacroAttributes;

	// As the GetAccessLevelFromAttributes of the attributes of the macro's name once analyzed (LSA:7337-7343), in the scope
	// the union is in, reported on the macro. The level is of nothing.
	FGlitchList Glitches;
	GetAttributesAccessLevel(Context, Project, EffectAttributes, *Declaration.Scope.Get(), false, &Glitches, GetUnionMacroCall(Context, Declaration));

	// As CUnion::GetOpenness
	const ESpecifier Open = HasAttributeClass(EffectAttributes, Table.OpenClass);
	const ESpecifier Closed = HasAttributeClass(EffectAttributes, Table.ClosedClass);
	if (Open == ESpecifier::NotHandled || (Open == ESpecifier::Yes && Closed == ESpecifier::NotHandled))
	{
		Result.Openness = EUnionOpenness::NotHandled;
	}
	else if (Open == ESpecifier::Yes)
	{
		Result.Openness = Closed == ESpecifier::Yes ? EUnionOpenness::Invalid : EUnionOpenness::Open;
	}

	// As CUnion::IsPersistable
	Result.Persistable = HasAttributeClassHack(EffectAttributes, Table.PersistableClass);

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

namespace
{
// The checks of one union, part by part
struct FUnionCheck
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FBuiltInTable& Table;
	const TQueryHandle<FDefinition>& Union;
	const FDefinition& Declaration;
	const VerseInc::CExprMacroCall& UnionMacro;

	// As CUnion::AsCode: of a parametric union "u(t)". Empty if not handled, of a function whose signature is not.
	uLang::CUTF8String UnionName;

	// Of the parts that were made
	FGlitchList Glitches;

	// A part was not made
	bool bNotHandled = false;

	void Report(const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
	{
		ReportGlitch(Glitches, Node, Id, MoveTemp(Message));
	}

	// As MaybeAppendAttributesNotAllowedError (LSA:24251-24258)
	void MaybeAppendAttributesNotAllowedError(const VerseInc::CExpressionBase& Node)
	{
		if (Node.HasAttributes())
		{
			Report(Node, VerseLegacy::EDiagnostic::ErrSemantic_AttributeNotAllowed, uLang::CUTF8String("Attributes are not allowed on %s expressions.", Node.GetErrorDesc().AsCString()));
		}
	}

	// As the members of AnalyzeMacroCall_Union (LSA:7128-7216). What it reports of a reserved name is DefinitionNameQuery's.
	void ValidateMembers()
	{
		const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Members = UnionMacro.Clauses()[0].Exprs();
		if (Members.Num() == 0 && UnionName.IsEmpty())
		{
			// TODO: the name of a parametric union whose signature is not handled (FunctionSignatureQuery)
			bNotHandled = true;
		}
		else if (Members.Num() == 0)
		{
			Report(UnionMacro, VerseLegacy::EDiagnostic::ErrSemantic_EmptyValueClause,
				uLang::CUTF8String("Union %s requires a minimum of 1 variant (e.g. Number : int)", UnionName.AsCString()));
		}

		TArray<uLang::CUTF8String> KnownVariantNames;
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Member : Members)
		{
			if (Member->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				Report(*Member, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier,
					"Expected a variant declaration of the form `Name : Type` (e.g. `Number : int`, `Empty : void`).");
				continue;
			}

			const VerseInc::CExprDefinition& DefAst = static_cast<const VerseInc::CExprDefinition&>(*Member);
			if (DefAst.Value())
			{
				Report(*DefAst.Value(), VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Union variants with default values are not supported.");
			}
			if (!DefAst.Element() || !DefAst.ValueDomain())
			{
				Report(DefAst, VerseLegacy::EDiagnostic::ErrSemantic_MalformedParameter, "Variant declaration must be of the form `Name : Type`.");
				continue;
			}
			if (DefAst.Element()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				Report(*DefAst.Element(), VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier,
					"Variant declaration must be of the form `Name : Type` (e.g. `Number : int`, not `Number(...) : int`).");
				continue;
			}

			MaybeAppendAttributesNotAllowedError(*DefAst.Element());
			MaybeAppendAttributesNotAllowedError(DefAst);

			const uLang::CUTF8String VariantName(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*DefAst.Element())._Symbol.GetText());
			if (KnownVariantNames.Contains(VariantName))
			{
				Report(*DefAst.Element(), VerseLegacy::EDiagnostic::ErrSemantic_DuplicateNamedValueName, uLang::CUTF8String("Duplicate union variant name %s", VariantName.AsCString()));
			}
			else
			{
				KnownVariantNames.Add(VariantName);
			}
		}
	}

	// What GetEffectsFromAttributes reports of the attributes of the macro's name (LSA:7136)
	void ValidateEffects()
	{
		GetEffectsFromAttributes(*Declaration.Scope.Get(), *UnionMacro.Name(), Table, Table.EffectSets.Converges, &Glitches);
	}

	// As the Deferred_ValidateAttributes task of AnalyzeMacroCall_Union (LSA:7265-7285), but its persistable payloads
	void ValidateAttributes()
	{
		// The attributes of a function are not those of its union, which has none (LSA:7316-7320)
		const bool bParametric = Declaration.Kind == EDeclarationKind::Function;
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Union).Get();
		switch (bParametric ? ESpecifier::No : IsNative(Table, Attributes))
		{
		case ESpecifier::Yes:
			Report(UnionMacro, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Native unions are not yet supported.");
			break;
		case ESpecifier::No:
			break;
		case ESpecifier::NotHandled:
		default:
			// TODO: an attribute of the definition that is not handled (DefinitionAttributesQuery) may be `native`
			bNotHandled = true;
			break;
		}

		if (bParametric)
		{
			switch (Context.Execute(UnionSpecifiersQuery, Project, Union).Get()->Persistable)
			{
			case ESpecifier::Yes:
				Report(UnionMacro, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`persistable` parametric unions are not supported.");
				break;
			case ESpecifier::No:
				break;
			case ESpecifier::NotHandled:
			default:
				// TODO: an attribute of the macro that is not handled (DefinitionAttributesQuery) may be `persistable`
				bNotHandled = true;
				break;
			}
		}

		// As GetAttributeClassCount (LegacyAttributable.cpp:100-114)
		int32 NumOpen = 0;
		int32 NumClosed = 0;
		for (const FDefinitionAttribute& Attribute : Attributes.MacroAttributes)
		{
			if (Attribute.bNotHandled)
			{
				// TODO: an attribute of the macro that is not handled (DefinitionAttributesQuery) may be `open` or `closed`
				bNotHandled = true;
				return;
			}
			NumOpen += IsAttributeClass(Attribute, Table.OpenClass) ? 1 : 0;
			NumClosed += IsAttributeClass(Attribute, Table.ClosedClass) ? 1 : 0;
		}

		if (UnionName.IsEmpty() && (NumOpen > 1 || NumClosed > 1 || (NumOpen > 0 && NumClosed > 0)))
		{
			// TODO: the name of a parametric union whose signature is not handled (FunctionSignatureQuery)
			bNotHandled = true;
			return;
		}

		// As RequireNonDuplicateAttributes (LSA:6869-6880). The union's code is its name.
		const auto RequireNonDuplicateAttributes = [this](int32 Count, const TQueryHandle<FBuiltInDefinition>& AttributeClass)
		{
			if (Count > 1)
			{
				Report(UnionMacro, VerseLegacy::EDiagnostic::ErrSemantic_DuplicateAttributeNotAllowed,
					uLang::CUTF8String("Union `%s` can only have one `%s` attribute.", UnionName.AsCString(), AttributeClass.Get()->Name.AsCString()));
			}
		};
		RequireNonDuplicateAttributes(NumOpen, Table.OpenClass);
		RequireNonDuplicateAttributes(NumClosed, Table.ClosedClass);

		// As CUnion::GetOpenness of EUnionOpenness::Invalid
		if (NumOpen > 0 && NumClosed > 0)
		{
			Report(UnionMacro, VerseLegacy::EDiagnostic::ErrSemantic_AttributeNotAllowed,
				uLang::CUTF8String("Using both <open> and <closed> on union `%s` is not allowed.", UnionName.AsCString()));
		}
	}

	// As ValidatePersistableUnionVariantTypes (LSA:5870-5890), of a union that is persistable
	// TODO: MarkPersistenceCompatConstraint of its module: compat constraints
	void ValidatePersistableVariantTypes()
	{
		switch (Context.Execute(UnionSpecifiersQuery, Project, Union).Get()->Persistable)
		{
		case ESpecifier::Yes:
			break;
		case ESpecifier::No:
			return;
		case ESpecifier::NotHandled:
		default:
			// TODO: an attribute of the macro that is not handled (DefinitionAttributesQuery) may be `persistable`
			bNotHandled = true;
			return;
		}

		const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*Declaration.Scope.Get());
		const TConstArrayView<FTypeMember> Members = Context.Execute(TypeMembersQuery, Union).Get()->Members;
		TArray<TQueryHandle<FUnionVariantType>> Variants;
		Variants.Reserve(Members.Num());
		for (const FTypeMember& Member : Members)
		{
			Variants.Add(Context.ExecuteAndDemand(UnionVariantTypeQuery, Project, Member.Definition));
		}
		for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
		{
			const FTypeMember& Member = Members[MemberIndex];
			const FUnionVariantType& Variant = *Variants[MemberIndex].Get();
			if (Variant.Kind != EUnionVariantTypeKind::HasType)
			{
				// TODO: a variant whose payload type is not handled (UnionVariantTypeQuery)
				bNotHandled = true;
				continue;
			}
			if (GetNormalType(Variant.PositivePayloadType).Get()->Kind == ETypeKind::Void)
			{
				continue;
			}

			FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion};
			switch (Constrain(Relation, Variant.PositivePayloadType, Context.Execute(GlobalTypeQuery, ETypeKind::Persistable)))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
				Report(*Member.Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_PersistableClassDataMemberNotPersistable,
					uLang::CUTF8String(
						"Payload of variant `%s` of `persistable` union `%s` must be `persistable`.  "
						"`persistable` types include primitive types; array, map, and option types "
						"made up of `persistable` types; `class`es defined as `class<persistable>`; "
						"`struct`s defined as `struct<persistable>`; and `union`s defined as `union<persistable>`.",
						Member.Name.AsCString(), UnionName.AsCString()));
				break;
			case ESubtype::NotHandled:
			default:
				// TODO: a relation to the persistable type that is not handled (TypeRelations.h)
				bNotHandled = true;
				break;
			}
		}
	}
};
} // namespace

void UnionValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Union)
{
	const FDefinition& Declaration = *Union.Get();
	const VerseInc::CExprMacroCall* UnionMacro = GetUnionMacroCall(Context, Declaration);
	check(UnionMacro != nullptr);

	FUnionCheck Check{Context, Project, *Context.Execute(BuiltInTableQuery).Get(), Union, Declaration, *UnionMacro};
	if (!GetClassName(Context, Project, Union, Check.UnionName))
	{
		Check.UnionName = uLang::CUTF8String();
	}
	Check.ValidateMembers();
	Check.ValidateEffects();
	Check.ValidateAttributes();
	Check.ValidatePersistableVariantTypes();

	// The glitches are of the parts that were made, also where another part is not handled
	FDefinitionValidation Result;
	Result.bNotHandled = Check.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Check.Glitches));
}
