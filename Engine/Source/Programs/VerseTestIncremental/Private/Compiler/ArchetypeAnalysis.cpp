// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ArchetypeAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/AttributeArgumentQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/EffectSet.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
static constexpr uint32 GArchetypeInstantiationMemberIndexQueryVersion = 1;

static void RegisterArchetypeQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&ArchetypeInstantiationMemberIndexQuery, "ArchetypeInstantiationMemberIndexQuery")
		.AddVersion(GArchetypeInstantiationMemberIndexQueryVersion);
}
static const FQueryRegistrar GArchetypeQueriesRegistrar(&RegisterArchetypeQueries);

namespace
{
// The walk of PopulateArchetypeInstantiationMemberIndex
struct FDataMemberIndexWalk
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	FDataMemberIndex& Index;

	// As the CVisitSet: the members found, and what each overrides
	TArray<TQueryHandle<FDefinition>> Visited;

	// The data members of Class that are not found yet, with IndexingClass
	void AddDataMembers(const TQueryHandle<FDefinition>& IndexingClass, const TQueryHandle<FDefinition>& Class)
	{
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Class).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				// TODO: a member TypeMembersQuery does not handle
				Index.bNotHandled = true;
				continue;
			}
			const FDefinition& Definition = *Member.Definition.Get();
			if (Definition.Kind != EDeclarationKind::Data || !TryMarkOverriddenDefinitionsVisited(Context, Project, Member.Definition, Visited, Index.bNotHandled))
			{
				// A member that is found already, or that a member found before it overrides
				continue;
			}

			FDataMemberInfo& Info = Index.DataMemberInfos.AddDefaulted_GetRef();
			Info.Member = Member.Definition;
			Info.MemberClass = IndexingClass;
			Info.bNeedsToBeInitialized = !HasValue(Definition);
		}
	}

	// As PopulateArchetypeInstantiationMemberIndex of an interface (LSA:19129-19149)
	void AddInterface(const TQueryHandle<FDefinition>& IndexingClass, const TQueryHandle<FDefinition>& Interface)
	{
		for (const FSuperType& SuperInterface : GetSuperTypes(Interface).SuperInterfaces)
		{
			AddInterface(IndexingClass, SuperInterface.Definition);
		}
		AddDataMembers(IndexingClass, Interface);
	}

	// As PopulateArchetypeInstantiationMemberIndex of a class (LSA:19151-19179)
	void AddClass(const TQueryHandle<FDefinition>& Class)
	{
		for (TQueryHandle<FDefinition> IndexingClass = Class; !IndexingClass.Identity.IsZero();)
		{
			AddDataMembers(IndexingClass, IndexingClass);

			const FSuperTypes& SuperTypes = GetSuperTypes(IndexingClass);
			for (const FSuperType& Interface : SuperTypes.SuperInterfaces)
			{
				AddInterface(IndexingClass, Interface.Definition);
			}
			IndexingClass = SuperTypes.SuperClass.Definition;
		}
	}

	const FSuperTypes& GetSuperTypes(const TQueryHandle<FDefinition>& Class)
	{
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: the members a class inherits through a super type list that is not handled (SuperTypesQuery)
			Index.bNotHandled = true;
		}
		return SuperTypes;
	}
};
}

void ArchetypeInstantiationMemberIndexQuery(IQueryContext& Context, TOutputHandle<FDataMemberIndex> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	FDataMemberIndex Result;

	const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
	if (Closure.bCyclic || Closure.bNotHandled)
	{
		// TODO: the members a class inherits through a class that inherits from itself, whose super types the legacy
		// compiler drops of the class of a ring that it validates first, in the order of its work (LSA:6351-6363)
		Result.bNotHandled = true;
	}
	else
	{
		FDataMemberIndexWalk Walk{Context, Project, Result};
		Walk.AddClass(Class);
	}
	OutHandle.Finalize(MoveTemp(Result));
}

// The name of a member of the source or of a built-in class
static const FOffsetString& GetMemberName(const FDefinition& Member)
{
	return IsBuiltIn(Member) ? Member.BuiltIn.Get()->Name : Member.Name;
}

// As SDataMemberIndex::FindByName (LSA:19112-19124): the first member of the name, -1 if the index has none
static int32 FindByName(const FDataMemberIndex& DataMemberIndex, const uLang::CUTF8StringView& Name)
{
	return DataMemberIndex.DataMemberInfos.IndexOfByPredicate([&Name](const FDataMemberInfo& Info) { return GetMemberName(*Info.Member.Get()).ToStringView() == Name; });
}

// As PopulateArchetypeInstantiationMemberIndex of a built-in class (LSA:19151-19179): its data members and those of the
// classes up its super class chain, each with a default
static FDataMemberIndex MakeBuiltInDataMemberIndex(const FBuiltInTable& Table, const TQueryHandle<FBuiltInDefinition>& Class)
{
	FDataMemberIndex Index;
	for (TQueryHandle<FBuiltInDefinition> IndexingClass = Class; !IndexingClass.Identity.IsZero(); IndexingClass = IndexingClass.Get()->Super)
	{
		const FBuiltInDefinition& ClassDefinition = *IndexingClass.Get();
		const TQueryHandle<FDefinition> IndexingDefinition = FindLookupDefinition(Table, IndexingClass);
		for (int32 MemberIndex = 0; MemberIndex < ClassDefinition.MemberDefinitions.Num(); ++MemberIndex)
		{
			FDataMemberInfo& Info = Index.DataMemberInfos.AddDefaulted_GetRef();
			Info.Member = ClassDefinition.MemberDefinitions[MemberIndex];
			Info.MemberClass = IndexingDefinition;
			Info.bNeedsToBeInitialized = !ClassDefinition.Members[MemberIndex].Get()->bHasDefault;
		}
	}
	return Index;
}

// Reports on Node, which has a mapping. False if not handled: it has none.
static bool Report(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Diagnostic, uLang::CUTF8String Message = uLang::CUTF8String())
{
	if (!IsMapped(Node))
	{
		// TODO: the glitch is on _Context._VstNode where the expression has no mapping
		return false;
	}
	ReportGlitch(Analysis.Glitches, Node, Diagnostic, MoveTemp(Message));
	return true;
}

// As AsNameCString of the class Class is: of the class of a parametric type, the name of its function with its parameters
static const FOffsetString& GetClassName(const FClassType& Class)
{
	if (Class.Definition.Declaration.Identity.IsZero())
	{
		return Class.Definition.BuiltIn.Get()->Name;
	}
	const FDefinition& Declaration = *Class.Definition.Declaration.Get();
	return Declaration.Kind == EDeclarationKind::Function ? Class.Definition.ClassName : Declaration.Name;
}

// What the arguments of an archetype are held against: the class and what it may give
struct FArchetypeClass
{
	TQueryHandle<FDefinition> Definition;
	const FDataMemberIndex& DataMemberIndex;

	// The class, a normal type: of an instance of a parametric class, with its arguments
	TQueryHandle<FType> Type;

	// As SDataMemberInfo::bHasInitializer, one per member of the index: an argument gives it
	TArray<bool> HasInitializer;

	// As ConstructorPositiveReturnType of AnalyzeArchetypeInstantiation: what the constructor function an argument
	// invokes returns. Null where none does.
	TQueryHandle<FType> ConstructorPositiveReturnType;
};

// As AnalyzeArchetypeDefinitionArgument (LSA:19181-19289): OutNode is the node of Definition, an argument `Member := Value`
// of Instantiation. False if not handled.
static bool AnalyzeArchetypeDefinitionArgument(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& Instantiation, FArchetypeClass& Class,
	const VerseInc::CExprDefinition& Definition, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Definition);

	// The definition stays as it is where it names no member: it is not analyzed, and has no type
	const auto LeaveDefinition = [&Tree, &Source, &Definition, &OutNode]()
	{
		OutNode = Tree.AddDefinition(Source, IsMapped(Definition), TQueryHandle<FType>(), FAnalyzedDefinition());
		return true;
	};

	if (!Definition.Element())
	{
		// A definition without a name, e.g. `:()`
		return Report(Analysis, Definition, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier) && LeaveDefinition();
	}
	if (Definition.Element()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return Report(Analysis, *Definition.Element(), VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier) && LeaveDefinition();
	}
	if (Definition.ValueDomain() && !Report(Analysis, *Definition.ValueDomain(), VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedExpression))
	{
		return false;
	}

	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Definition.Element());
	if (Identifier.Context() && !Report(Analysis, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable))
	{
		return false;
	}

	// As RequireUnqualifiedIdentifier (LSA:12719-12727)
	if (Identifier.Qualifier() && !Report(Analysis, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Qualified identifiers are not yet supported"))
	{
		return false;
	}

	// Find the data member named by the LHS of the definition
	const FOffsetString& ClassName = GetClassName(*Class.Type.Get()->As<FClassType>());
	const int32 MemberIndex = FindByName(Class.DataMemberIndex, Identifier._Symbol.GetText());
	if (MemberIndex == -1)
	{
		return Report(Analysis, Definition, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
				uLang::CUTF8String("`%s` is not an instance data-member of `%s`.", uLang::CUTF8String(Identifier._Symbol.GetText()).AsCString(), ClassName.AsCString()))
			&& LeaveDefinition();
	}
	const TQueryHandle<FDefinition>& MemberHandle = Class.DataMemberIndex.DataMemberInfos[MemberIndex].Member;
	const FDefinition& Member = *MemberHandle.Get();

	// Don't allow the archetype to define the same member multiple times
	const FOffsetString& MemberName = GetMemberName(Member);
	if (Class.HasInitializer[MemberIndex]
		&& !Report(Analysis, Definition, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition, uLang::CUTF8String("`%s.%s` already defined.", ClassName.AsCString(), MemberName.AsCString())))
	{
		return false;
	}
	Class.HasInitializer[MemberIndex] = true;

	// Check access level of the member we are initializing (DeferredRequireAccessible, LSA:19243)
	if (!RequireAccessible(MakeDefinitionUse(Analysis), Instantiation, MemberHandle))
	{
		return false;
	}

	// Check that the member isn't final (DeferredRequireOverridableByArchetype, LSA:2095-2107). A member of the source is
	// its own prototype, so of every upload version (CDefinition::IsFinal). A member of a built-in class has no attribute.
	if (!IsBuiltIn(Member) && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFinalSpecifierFixes(Analysis.UploadedAtFNVersion))
	{
		switch (IsFinal(*Context.Execute(BuiltInTableQuery).Get(), *Context.Execute(DefinitionAttributesQuery, Analysis.Project, MemberHandle).Get()))
		{
		case ESpecifier::No:
			break;
		case ESpecifier::Yes:
			if (!Report(Analysis, Instantiation, VerseLegacy::EDiagnostic::ErrSemantic_CannotOverrideFinalMember, uLang::CUTF8String("Cannot override final field '%s'.", Member.Name.AsCString())))
			{
				return false;
			}
			break;
		case ESpecifier::NotHandled:
		default:
			return false;
		}
	}

	// Check that the member isn't experimental or deprecated (LSA:19249)
	if (!ValidateDefinitionUseOrOverride(MakeDefinitionUse(Analysis), Instantiation, MemberHandle))
	{
		return false;
	}

	TQueryHandle<FType> NegativeMemberType;
	TQueryHandle<FType> PositiveMemberType;
	if (IsBuiltIn(Member))
	{
		NegativeMemberType = Member.BuiltIn.Get()->NegativeType;
		PositiveMemberType = Member.BuiltIn.Get()->Type;
	}
	else if (Member.Scope.Get()->Type.Get()->Kind == EDeclarationKind::Function)
	{
		// A member of the class of a parametric type, which the class is an instance of or inherits through one: the
		// definition is the instance's, whose types have the instance's arguments for the type variables
		// (InstantiateDefinition)
		const FClassType& ClassType = *Class.Type.Get()->As<FClassType>();
		const TQueryHandle<FType> NegativeClassType = Context.Execute(ClassTypeQuery, ClassType.Definition, true, FTypeVariableSubstitutionList{ClassType.TypeVariableSubstitutions});
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		if (!GetInstanceMemberType(Relation, NegativeClassType, MemberHandle, NegativeMemberType) || !GetInstanceMemberType(Relation, Class.Type, MemberHandle, PositiveMemberType))
		{
			return false;
		}
	}
	else
	{
		const FDataDefinitionType& MemberType = *Context.Execute(DataDefinitionTypeQuery, Analysis.Project, MemberHandle).Get();
		if (MemberType.Kind != EDataDefinitionTypeKind::HasType)
		{
			// TODO: a member whose type is not handled
			return false;
		}
		NegativeMemberType = MemberType.NegativeType;
		PositiveMemberType = MemberType.PositiveType;
	}

	// If the data member is a unique pointer, the initializer should be of the pointer's value type
	TQueryHandle<FType> NegativeMemberValueType = NegativeMemberType;
	TQueryHandle<FType> PositiveMemberValueType = PositiveMemberType;
	if (Member.bVar || Member.bLive || (!IsBuiltIn(Member) && Context.Execute(DataDefinitionTypeQuery, Analysis.Project, MemberHandle).Get()->ValueDomainEffects[EVerseEffect::Reads]))
	{
		const FPointerType* PositiveMemberPointerType = GetNormalType(Analysis, PositiveMemberValueType).Get()->As<FPointerType>();
		check(PositiveMemberPointerType != nullptr);
		NegativeMemberValueType = PositiveMemberPointerType->NegativeValueType;
		PositiveMemberValueType = PositiveMemberPointerType->PositiveValueType;
	}

	// As SetElement(TSRef<CExprIdentifierData>::New(*_Program, *MemberInfo->Member)): the member, with no mapping
	FAnalyzedDefinition Argument;
	FAnalyzedIdentifier Element;
	Element.Definition = MemberHandle;
	Argument.Element = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, GetSourceId(Analysis, Identifier), false, PositiveMemberType, Element);

	// Analyze the definition value
	if (!Definition.Value())
	{
		// As AppendExpectedDefinitionError of a definition (LSA:24206-24213)
		if (!Report(Analysis, Definition, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedDefinition, "Expected definition but found ':' operator."))
		{
			return false;
		}
	}
	else
	{
		const FExprCtx ValueCtx = ExprCtx.WithResultIsUsed(NegativeMemberValueType).With(ExprCtx.AllowedEffects.Without(EVerseEffect::Suspends));
		if (!AnalyzeExpression(Analysis, *Definition.Value(), ValueCtx, Argument.Value))
		{
			return false;
		}

		// Check the type of the value against the data member's type
		if (!ApplyTypeToExpression(Analysis, NegativeMemberValueType, PositiveMemberValueType, Argument.Value, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				"This variable expects to be initialized with", "this initializer", Argument.Value))
		{
			return false;
		}
	}

	// Set the analyzed type for the definition expression
	OutNode = Tree.AddDefinition(Source, IsMapped(Definition), PositiveMemberValueType, Argument);
	return true;
}

// As IsConstructorInvocation (GetConstructorInvocationCallee) of Node: a call whose callee is the identifier of a function
// that has `<constructor>`
static bool IsConstructorInvocation(const FAnalyzedExpression& Tree, int32 Node)
{
	if (Tree.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return false;
	}
	const int32 Callee = Tree.GetInvocation(Node).Callee;
	return Callee != -1 && Tree.Nodes[Callee].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function && !Tree.GetIdentifier(Callee).ConstructorNegativeReturnType.IsNullOrEmpty();
}

// As MemberClass->_Negative of MemberClass, the class of Class or one up its super class chain: the negative class as the
// super type expression of the class below it denotes it, of an instance of a parametric class with the instance's
// arguments (InstantiatePositiveClass). False if not handled.
static bool GetNegativeChainClass(FExpressionAnalysis& Analysis, const FArchetypeClass& Class, const TQueryHandle<FDefinition>& MemberClass, TQueryHandle<FType>& OutType)
{
	IQueryContext& Context = Analysis.Context;
	const FClassType& ClassType = *Class.Type.Get()->As<FClassType>();
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	TArray<FTypeVariableSubstitution> Arguments = ClassType.TypeVariableSubstitutions.ToArray();
	OutType = Context.Execute(ClassTypeQuery, ClassType.Definition, true, FTypeVariableSubstitutionList{Arguments});
	for (TQueryHandle<FDefinition> ChainClass = Class.Definition; ChainClass != MemberClass;)
	{
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Analysis.Project, ChainClass).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled || SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			return false;
		}
		OutType = SuperTypes.SuperClass.NegativeType;
		if (Arguments.Num() > 0)
		{
			OutType = Substitute(Relation, OutType, ETypePolarity::Negative, Arguments);
			if (OutType.Identity.IsZero())
			{
				// TODO: as Substitute
				return false;
			}
		}
		const FClassType* SuperClassType = GetNormalType(Analysis, OutType).Get()->As<FClassType>();
		if (SuperClassType == nullptr)
		{
			return false;
		}
		Arguments = SuperClassType->TypeVariableSubstitutions.ToArray();
		ChainClass = SuperTypes.SuperClass.Definition;
	}
	return true;
}

// As what AnalyzeArchetypeInstantiation does of an argument that invokes a constructor function (LSA:19496-19538): Node,
// the call that Expr is analyzed to, in an archetype of Class, whose type is ClassType. False if not handled.
static bool AnalyzeConstructorInvocation(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Expr, int32 Node, const TQueryHandle<FType>& ClassType, FArchetypeClass& Class)
{
	IQueryContext& Context = Analysis.Context;
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 Callee = Tree.GetInvocation(Node).Callee;
	const FAnalyzedIdentifier& ConstructorIdentifier = Tree.GetIdentifier(Callee);

	bool bConstructor = false;
	if (!IsConstructorFunction(Analysis, ConstructorIdentifier.Definition, bConstructor))
	{
		return false;
	}
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::RejectNonConstructorDelegation(Analysis.UploadedAtFNVersion) && !bConstructor
		&& !Report(Analysis, Expr, VerseLegacy::EDiagnostic::ErrSemantic_IdentifierConstructorAttribute, "Function invoked with <constructor> is not a constructor."))
	{
		return false;
	}
	if (!Class.ConstructorPositiveReturnType.IsNullOrEmpty() && !Report(Analysis, Expr, VerseLegacy::EDiagnostic::ErrSemantic_MultipleConstructorInvocations))
	{
		return false;
	}
	const FFunctionType* FunctionType = GetNormalType(Analysis, Tree.Nodes[Callee].ResultType).Get()->As<FFunctionType>();
	check(FunctionType != nullptr);
	Class.ConstructorPositiveReturnType = FunctionType->ReturnType;

	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const bool bStrict = VerseLegacy::VerseFN::UploadedAtFNVersion::StrictConstructorFunctionInvocation(Analysis.UploadedAtFNVersion);
	const char* Message = bStrict ? "Constructor invocation in archetype instantiation must be the same class or immediate superclass of the instantiated class."
		: "Constructor invocation in archetype instantiation must be the same class or superclass of the instantiated class.";
	switch (Constrain(Relation, ClassType, ConstructorIdentifier.ConstructorNegativeReturnType))
	{
	case ESubtype::Yes:
		break;
	case ESubtype::No:
		if (!Report(Analysis, Expr, VerseLegacy::EDiagnostic::ErrSemantic_ConstructorInvocationResultType, Message))
		{
			return false;
		}
		break;
	case ESubtype::NotHandled:
	default:
		return false;
	}
	if (!bStrict)
	{
		return true;
	}

	// As Class->_Superclass->_Negative
	const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Analysis.Project, Class.Definition).Get();
	if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
	{
		// TODO: a super type list that is not handled
		return false;
	}
	if (SuperTypes.SuperClass.Definition.Identity.IsZero())
	{
		return true;
	}

	// Of an instance of a parametric class the super class has the instance's arguments
	TQueryHandle<FType> SuperClassNegativeType = SuperTypes.SuperClass.NegativeType;
	const TConstArrayView<FTypeVariableSubstitution> InstanceArguments = ClassType.Get()->As<FClassType>()->TypeVariableSubstitutions;
	if (InstanceArguments.Num() > 0)
	{
		SuperClassNegativeType = Substitute(Relation, SuperClassNegativeType, ETypePolarity::Negative, InstanceArguments);
		if (SuperClassNegativeType.Identity.IsZero())
		{
			// TODO: as Substitute
			return false;
		}
	}
	switch (Constrain(Relation, Class.ConstructorPositiveReturnType, SuperClassNegativeType))
	{
	case ESubtype::Yes:
		return true;
	case ESubtype::No:
		return Report(Analysis, Expr, VerseLegacy::EDiagnostic::ErrSemantic_ConstructorInvocationResultType, Message);
	case ESubtype::NotHandled:
	default:
		return false;
	}
}

// As AnalyzeArchetypeInstantiation (LSA:19381-19591), of an archetype of a class that is known: OutArguments are the nodes
// of the arguments of Instantiation, which its clause ClauseIndex has. ClassType: the class. False if not handled.
static bool AnalyzeArchetypeInstantiation(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& Instantiation, int32 ClauseIndex, const TQueryHandle<FType>& ClassType,
	FArchetypeClass& Class, const FExprCtx& ExprCtx, TArray<int32>& OutArguments)
{
	// Retract the ability to return or break out of an archetype expression
	const FSkipContext Archetype{true, VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation, GetSourceId(Analysis, Instantiation)};
	TGuardValue<FSkipContext> ReturnableGuard(Analysis.Returnable, Archetype);
	TGuardValue<FSkipContext> BreakableGuard(Analysis.Breakable, Archetype);

	// Scope used by any argument `let`s
	int32 ControlScope = -1;
	if (!EnterControlScope(Analysis, GetSourceId(Analysis, Instantiation), ControlScope))
	{
		return false;
	}
	TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, ControlScope);

	// The value of a definition whose type is a leaderboard is not analyzed here (AnalyzeDataDefinitionValue), so no
	// archetype is one ValidateLeaderboard passed (bIsValidLeaderboard)
	bool bLeaderboard = false;
	if (!IsLeaderboardType(Analysis.Context, Analysis.Project, Analysis.UploadedAtFNVersion, ClassType, bLeaderboard))
	{
		return false;
	}
	if (bLeaderboard && !Report(Analysis, Instantiation, VerseLegacy::EDiagnostic::ErrSemantic_NonModuleLeaderboardInstantiation))
	{
		return false;
	}

	// Analyze each expression in the body of the archetype
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Instantiation.Clauses()[ClauseIndex].Exprs())
	{
		int32 Argument = -1;
		if (Expr->GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			// Check that the expression is a definition: i.e. id := ...
			if (!AnalyzeArchetypeDefinitionArgument(Analysis, Instantiation, Class, static_cast<const VerseInc::CExprDefinition&>(*Expr), ExprCtx, Argument))
			{
				return false;
			}

			if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsAttribute)
			{
				const int32 Value = Analysis.Tree.GetDefinition(Argument).Value;
				if (Value != -1 && Analysis.Tree.Nodes[Value].GetNodeType() == VerseInc::EAstNodeType::Invoke_Type
					&& !MaybeAppendUnsupportedAttributeValueErrors(Analysis, Analysis.Tree.GetInvokeType(Value).Argument))
				{
					return false;
				}
			}

			if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceAllInitializersBeforeDelegatingConstructor(Analysis.UploadedAtFNVersion) && !Class.ConstructorPositiveReturnType.IsNullOrEmpty()
				&& !Report(Analysis, *Expr, VerseLegacy::EDiagnostic::ErrSemantic_FieldInitializerAfterConstructorInvocation))
			{
				return false;
			}
		}
		else if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsAttribute)
		{
			if (!Report(Analysis, *Expr, VerseLegacy::EDiagnostic::ErrAssembler_AttributeError,
					uLang::CUTF8String("Unsupported attribute value expression: %s", Expr->GetErrorDesc().AsCString())))
			{
				return false;
			}
			Argument = AddError(Analysis, *Expr);
		}
		else
		{
			// Wrap delegating <constructor> calls in a capture scope
			const VerseInc::EAstNodeType ExprType = Expr->GetNodeType();
			int32 CaptureScope = Analysis.CurrentScope;
			if (ExprType == VerseInc::EAstNodeType::Invoke_Invocation && !EnterControlScope(Analysis, GetSourceId(Analysis, *Expr), CaptureScope))
			{
				return false;
			}
			TGuardValue<int32> CaptureScopeGuard(Analysis.CurrentScope, CaptureScope);

			FExprArgs AnalyzeExprArgs;
			AnalyzeExprArgs.ArchetypeInstantiationContext = EArchetypeInstantiationContext::ArchetypeInstantiationArgument;
			if (!AnalyzeExpression(Analysis, *Expr, ExprCtx.WithResultIsIgnored().With(ExprCtx.AllowedEffects.Without(EVerseEffect::Suspends)), Argument, AnalyzeExprArgs))
			{
				return false;
			}

			// As a node the analysis put in the place of the expression, which is no macro call: a code block is analyzed as it is
			const VerseInc::EAstNodeType ArgumentType = Analysis.Tree.Nodes[Argument].GetNodeType();
			const bool bSynthesizedBlock = ExprType != VerseInc::EAstNodeType::MacroCall && ExprType != ArgumentType;
			if ((ArgumentType == VerseInc::EAstNodeType::Flow_CodeBlock || ArgumentType == VerseInc::EAstNodeType::Flow_Let)
				&& (!VerseLegacy::VerseFN::UploadedAtFNVersion::RejectAssignmentsInArchetypeExpressions(Analysis.UploadedAtFNVersion) || !bSynthesizedBlock))
			{
				// Allow but do nothing
			}
			else if (IsConstructorInvocation(Analysis.Tree, Argument))
			{
				if (!AnalyzeConstructorInvocation(Analysis, *Expr, Argument, ClassType, Class))
				{
					return false;
				}
			}
			else if (ArgumentType == VerseInc::EAstNodeType::Invoke_MakeTuple
				&& VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceDontMixCommaAndSemicolonInBlocks(Analysis.UploadedAtFNVersion))
			{
				if (!Report(Analysis, *Expr, VerseLegacy::EDiagnostic::WarnSemantic_StricterErrorCheck,
						"Mixing comma and semicolon/newline in an instantiation is incorrect. In a future version of Verse this will be an error, now the parts deliminated by comma will not be used when instaniating."))
				{
					return false;
				}

				// Wrap the MakeTuple in a code block to mimic the old behavior
				Argument = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, GetSourceId(Analysis, *Expr), false, Analysis.Tree.Nodes[Argument].ResultType,
					MakeArrayView(&Argument, 1));
			}
			else
			{
				if (!Report(Analysis, *Expr, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Unsupported argument to archetype instantiation."))
				{
					return false;
				}
				Argument = Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), Argument);
			}
		}
		OutArguments.Add(Argument);
	}

	// Check for members that needed to be initialized but were not
	for (int32 MemberIndex = 0; MemberIndex < Class.DataMemberIndex.DataMemberInfos.Num(); ++MemberIndex)
	{
		const FDataMemberInfo& MemberInfo = Class.DataMemberIndex.DataMemberInfos[MemberIndex];
		if (!MemberInfo.bNeedsToBeInitialized || Class.HasInitializer[MemberIndex])
		{
			continue;
		}
		if (!Class.ConstructorPositiveReturnType.IsNullOrEmpty())
		{
			// The class a constructor that is invoked makes gives the members of the classes it is and inherits
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			TQueryHandle<FType> NegativeMemberClass;
			if (!GetNegativeChainClass(Analysis, Class, MemberInfo.MemberClass, NegativeMemberClass))
			{
				return false;
			}
			const ESubtype Initialized = Constrain(Relation, Class.ConstructorPositiveReturnType, NegativeMemberClass);
			if (Initialized == ESubtype::NotHandled)
			{
				return false;
			}
			if (Initialized == ESubtype::Yes)
			{
				continue;
			}
		}
		if (!Report(Analysis, Instantiation, VerseLegacy::EDiagnostic::ErrSemantic_MissingDataMemberInitializer,
				uLang::CUTF8String("Object archetype must initialize data member `%s`.", GetMemberName(*MemberInfo.Member.Get()).AsCString())))
		{
			return false;
		}
	}
	return true;
}

// As RequireConstructorAccessible (LSA:2009-2031) of Class, from the scope the analysis is in, reported on Instantiation.
// False if not handled.
static bool RequireConstructorAccessible(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& Instantiation, const TQueryHandle<FDefinition>& Class,
	const FClassSpecifiers& Specifiers, const char* Kind)
{
	if (Specifiers.ConstructorAccess.Kind == EDefinitionAccessLevelKind::NotHandled)
	{
		// TODO: a constructor level that is not handled (ClassSpecifiersQuery)
		return false;
	}
	switch (IsConstructorAccessibleFrom(Analysis.Context, Analysis.Project, Class, TQueryHandle<FType>(), Analysis.Scope))
	{
	case EAccessible::Yes:
		return true;
	case EAccessible::No:
		break;
	case EAccessible::NotHandled:
	default:
		// TODO: an access level that is not handled, of the class or of a definition it is in (IsAccessibleFrom)
		return false;
	}

	// The scope itself, and not the logical scope it is in as RequireAccessible has it
	const char* ScopeKind = nullptr;
	uLang::CUTF8String ScopePath;
	uLang::CUTF8String Message;
	if (!GetScopeDescription(Analysis, ScopeKind, ScopePath)
		|| !GetConstructorInaccessibleMessage(Analysis.Context, Analysis.Project, Class, Specifiers.ConstructorAccess, Kind, ScopeKind, ScopePath, Message))
	{
		return false;
	}
	return Report(Analysis, Instantiation, VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible, MoveTemp(Message));
}

// As AnyOf(_Context._DataMembers, ClassIsEnclosingScope) (LSA:112-117, 19663-19665): the analysis is in the default of a
// member of Class or of a class it inherits from. False if not handled.
static bool IsInitializingDefaultsOf(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, bool& bOutInitializing)
{
	bOutInitializing = false;
	for (const TQueryHandle<FDefinition>& DataMemberHandle : Analysis.DataMembers)
	{
		const FDefinition& DataMember = *DataMemberHandle.Get();
		if (IsLocal(DataMember) || DataMember.Scope.Get()->Kind != EScopeKind::Class)
		{
			continue;
		}
		if (DataMember.Scope.Get()->Parent.Get()->Kind == EScopeKind::Function)
		{
			// The class of a parametric type: an archetype is of an instance of it, another class. The class of a function
			// with no type variable has no instance but itself.
			const FFunctionSignature& Signature = *Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, DataMember.Scope.Get()->Type).Get();
			if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope || Signature.Params.Num() > 0)
			{
				continue;
			}
		}

		// As CClass::IsSubtypeOf: the class of the member is among what Class is and inherits
		const FInheritanceClosure& Closure = *Analysis.Context.Execute(InheritanceClosureQuery, Analysis.Project, Class).Get();
		const TQueryHandle<FDefinition>& EnclosingClass = DataMember.Scope.Get()->Type;
		if (Closure.OriginalAndInherited.ContainsByPredicate([&EnclosingClass](const FClassAtVersion& Inherited) { return Inherited.Class == EnclosingClass; }))
		{
			bOutInitializing = true;
			return true;
		}
		if (Closure.bCyclic || Closure.bNotHandled)
		{
			// TODO: a class that may inherit more than is known (InheritanceClosureQuery)
			return false;
		}
	}
	return true;
}

// As AnalyzeMacroCall_InstantiateClass (LSA:19600-19732), with what the task it defers does. NameNode: the analyzed name
// of MacroCall. ClauseIndex: the clause the archetype is. ClassType: the class, a normal type. ResultType: the type of the
// archetype. bIsDynamicConcreteType: the class is looked up at runtime, and is ClassType or below it. False if not handled.
static bool AnalyzeMacroCall_InstantiateClass(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, int32 ClauseIndex, const TQueryHandle<FType>& ClassType,
	const TQueryHandle<FType>& ResultType, bool bIsDynamicConcreteType, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FDesugaredProject>& Project = Analysis.Project;

	// Validate that the macro is the right form. Of `p(int){..}` the macro call has the second clause alone here.
	if (ClauseIndex == 0 && !ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
		return true;
	}

	// A built-in class is a class with no macro call, known by the definition a lookup gives of it
	const FTypeDefinition& TypeDefinition = ClassType.Get()->As<FClassType>()->Definition;
	const bool bBuiltIn = TypeDefinition.Declaration.Identity.IsZero();
	const TQueryHandle<FDefinition> ClassDefinition = bBuiltIn ? FindLookupDefinition(*Context.Execute(BuiltInTableQuery).Get(), TypeDefinition.BuiltIn) : TypeDefinition.Declaration;
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, ClassDefinition).Get();
	if ((!bBuiltIn && GetClassMacroCall(Context, *ClassDefinition.Get(), ClassKind) == nullptr) || !Specifiers.bClass)
	{
		return false;
	}
	const ESpecifier AttributeType = IsAttributeType(Context, Project, ClassDefinition);
	if (AttributeType == ESpecifier::NotHandled)
	{
		// TODO: a class whose super class list is not handled
		return false;
	}

	// As the test of an attribute class (LSA:19674-19687): one is instantiated as an attribute, and as what a constructor
	// function returns. False if not handled.
	const auto RequireAttributeUse = [&Analysis, &ExprCtx, &MacroCall, AttributeType]()
	{
		if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsAttribute || AttributeType != ESpecifier::Yes)
		{
			return true;
		}
		if (ExprCtx.ResultContext == EResultContext::ResultIsReturned)
		{
			check(!Analysis.Function.IsNullOrEmpty());
			const FBuiltInTable& Table = *Analysis.Context.Execute(BuiltInTableQuery).Get();
			switch (IsConstructor(Table, *Analysis.Context.Execute(DefinitionAttributesQuery, Analysis.Project, Analysis.Function).Get()))
			{
			case ESpecifier::Yes:
				return true;
			case ESpecifier::No:
				break;
			case ESpecifier::NotHandled:
			default:
				return false;
			}
		}
		return Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_IncorrectUseOfAttributeType, "Attribute class types can only be used as attributes.");
	};

	// As the task the legacy analyzer defers until all types and data members are analyzed (LSA:19634-19729)
	TArray<int32> Arguments;
	// Whether the effects of the class's constructor are required of the context
	bool bConstructs = false;
	bool bInitializingDefaults = false;
	if (!bIsDynamicConcreteType && ClassKind == EClassDefinitionKind::Interface)
	{
		// Can't do archetype instancing though an interface type unless we're using a concrete_subtype(interface)
		if (!Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Archetype construction of interface types is not allowed."))
		{
			return false;
		}
	}
	else if (!bIsDynamicConcreteType && Specifiers.Abstract != ESpecifier::No)
	{
		if (Specifiers.Abstract != ESpecifier::Yes
			|| !Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedAbstractClass,
				uLang::CUTF8String("Cannot instantiate class `%s` because it has the `abstract` attribute. Use a subclass of it.", GetClassName(*ClassType.Get()->As<FClassType>()).AsCString())))
		{
			return false;
		}
	}
	else if (!bBuiltIn && !IsInitializingDefaultsOf(Analysis, ClassDefinition, bInitializingDefaults))
	{
		return false;
	}
	else if (bInitializingDefaults)
	{
		// Don't allow instantiating a class while initializing its defaults
		if (!Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Constructing an instance of a class while initializing its defaults is not implemented."))
		{
			return false;
		}
	}
	else if (!RequireAttributeUse())
	{
		return false;
	}
	else if (bIsDynamicConcreteType)
	{
		// A concrete_subtype() instantiation cannot have arguments (AnalyzeArchetypeInstantiation, LSA:19406-19417): the
		// first is an error, and none is analyzed
		const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Exprs = MacroCall.Clauses()[ClauseIndex].Exprs();
		if (Exprs.Num() > 0)
		{
			uLang::CUTF8String ClassDesc;
			if (!GetErrorDesc(Analysis.Tree, NameNode, ClassDesc)
				|| !Report(Analysis, *Exprs[0], VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
					uLang::CUTF8String("Cannot initialize archetype values through a concrete_subtype definition `%s`", ClassDesc.AsCString())))
			{
				return false;
			}
			Arguments.Add(AddError(Analysis, *Exprs[0]));
		}
		bConstructs = true;
	}
	else
	{
		// Check that the class and its constructor are accessible
		if (!RequireConstructorAccessible(Analysis, MacroCall, ClassDefinition, Specifiers, ClassKind == EClassDefinitionKind::Interface ? "interface" : "class"))
		{
			return false;
		}

		// Attributes previously allowed <transacts> and accepted some expressions which the custom attribute processor
		// ignored: the constructor's effects are held against nothing
		const bool bTransactsAllowed = AttributeType == ESpecifier::Yes && !VerseLegacy::VerseFN::UploadedAtFNVersion::AttributesRequireComputes(Analysis.UploadedAtFNVersion);

		bool bDictatesAllowed = false;
		if (!bTransactsAllowed && !ExprCtx.AllowedEffects.Allows(EVerseEffect::Dictates, bDictatesAllowed))
		{
			// TODO: a context whose effects are not known
			return false;
		}

		// As IsUserPredictsContext (LSA:8805-8808): user code gets a reduced <predicts> feature set
		if (!bTransactsAllowed && ClassKind != EClassDefinitionKind::Struct && !Specifiers.ConstructorEffects[EVerseEffect::Dictates] && !bDictatesAllowed
			&& !CanAccessEpicInternal(Context, Analysis.Scope))
		{
			const TQueryHandle<FType> PrintedClassType = GetPrintedType(Analysis, ClassType);
			if (PrintedClassType.IsNullOrEmpty()
				|| !Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
					uLang::CUTF8String("Class `%s` cannot be instantiated in a <predicts> context; only structs can.", AsCode(Context, *PrintedClassType.Get()).AsCString())))
			{
				return false;
			}
		}

		const FDataMemberIndex BuiltInDataMemberIndex = bBuiltIn ? MakeBuiltInDataMemberIndex(*Context.Execute(BuiltInTableQuery).Get(), TypeDefinition.BuiltIn) : FDataMemberIndex();
		const FDataMemberIndex& DataMemberIndex = bBuiltIn ? BuiltInDataMemberIndex : *Context.Execute(ArchetypeInstantiationMemberIndexQuery, Project, ClassDefinition).Get();
		if (DataMemberIndex.bNotHandled)
		{
			return false;
		}
		FArchetypeClass Class{ClassDefinition, DataMemberIndex, ClassType};
		Class.HasInitializer.SetNumZeroed(DataMemberIndex.DataMemberInfos.Num());
		if (!AnalyzeArchetypeInstantiation(Analysis, MacroCall, ClauseIndex, ClassType, Class,
				bTransactsAllowed ? ExprCtx.With(FAllowedEffects(Context.Execute(BuiltInTableQuery).Get()->EffectSets.Transacts)) : ExprCtx, Arguments))
		{
			return false;
		}
		bConstructs = !bTransactsAllowed;
	}

	// The CExprArchetypeInstantiation takes the place of the macro call, with its mapping. Its type is the class, or the
	// type parameter the class is the bound of. Where it is an error the clause is as the desugarer made it, and it has
	// no arguments.
	OutNode = Analysis.Tree.AddArchetypeInstantiation(GetSourceId(Analysis, MacroCall), IsMapped(MacroCall), ResultType, NameNode, Arguments,
		FAnalyzedArchetypeInstantiation{bIsDynamicConcreteType});
	if (!bConstructs)
	{
		return true;
	}

	// Require that the class's constructor effects are allowed in the current context. The actual concrete type may have
	// greater constructor effects than the class, so require the maximum allowed for a constructor.
	FEffectSet AllowedConstructorEffects;
	const bool bAllowedKnown = ExprCtx.AllowedEffects.GetAllowedConstructorEffects(AllowedConstructorEffects);
	return RequireEffects(Analysis, OutNode, bIsDynamicConcreteType ? Context.Execute(BuiltInTableQuery).Get()->EffectSets.Transacts : Specifiers.ConstructorEffects,
		bAllowedKnown ? FAllowedEffects(AllowedConstructorEffects) : FAllowedEffects(), "archetype instantiation constructs a class that");
}

// As SemanticTypeUtils::AsSingleClass (LegacySemanticTypes.cpp:5972-5980), of two normal types
static bool IsSingleClass(IQueryContext& Context, const TQueryHandle<FType>& NegativeNormalType, const TQueryHandle<FType>& PositiveNormalType)
{
	return PositiveNormalType.Get()->Kind == ETypeKind::Class && AsPositive(Context, NegativeNormalType) == AsPositive(Context, PositiveNormalType);
}

bool AnalyzeTypeMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const FExprCtx& ExprCtx, int32& OutNode, int32 ClauseIndex)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FType> NameType = Analysis.Tree.Nodes[NameNode].ResultType;
	// The type of the name can be a flow type of the analysis that is still live
	const FTypeType* TypeType = GetNormalType(Analysis, NameType).Get()->As<FTypeType>();
	check(TypeType != nullptr);

	// A type parameter is a type variable; the class it may be instantiated as is the upper bound of the variable. The
	// instance is of the parameter's type. The lower bound is left as is, so that a parameter is not taken for its bound
	// by the single known class case below.
	const TQueryHandle<FType> InstanceType = TypeType->PositiveType;
	const TQueryHandle<FType> NegativeNormalType = GetNormalType(Analysis, TypeType->NegativeType);
	const TQueryHandle<FType> PositiveNormalType = StripTypeVariables(Analysis, GetNormalType(Analysis, InstanceType));
	const ETypeKind NegativeKind = NegativeNormalType.Get()->Kind;
	const ETypeKind PositiveKind = PositiveNormalType.Get()->Kind;
	bool bUnknownClass = false;
	if (MentionsSlotType(NegativeNormalType) || MentionsSlotType(PositiveNormalType))
	{
		// An instance of a parametric class with a flow type of the analysis for an argument, as a call of the class gives:
		// the one class where the two are the two classes of one instance (AsSingleClass)
		const FClassType* NegativeClass = NegativeNormalType.Get()->As<FClassType>();
		if (NegativeClass != nullptr && PositiveKind == ETypeKind::Class
			&& Context.Execute(ClassTypeQuery, NegativeClass->Definition, false, FTypeVariableSubstitutionList{NegativeClass->TypeVariableSubstitutions}) == PositiveNormalType)
		{
			return AnalyzeMacroCall_InstantiateClass(Analysis, MacroCall, NameNode, ClauseIndex, PositiveNormalType, PositiveNormalType, false, ExprCtx, OutNode);
		}

		// Two classes of two definitions are no one class
		const FClassType* PositiveClass = PositiveNormalType.Get()->As<FClassType>();
		if (NegativeClass == nullptr || PositiveClass == nullptr || NegativeClass->Definition == PositiveClass->Definition || ClauseIndex != 0)
		{
			// TODO: any other type with a flow type of the analysis in it
			return false;
		}
		bUnknownClass = true;
	}
	else if (ClauseIndex != 0)
	{
		// TODO: `p(int){..}` whose call is the type of no one class: `logic{..}` of the second clause, and what is reported
		// on the name, which is the call
		return IsSingleClass(Context, NegativeNormalType, PositiveNormalType)
			&& AnalyzeMacroCall_InstantiateClass(Analysis, MacroCall, NameNode, ClauseIndex, PositiveNormalType, PositiveNormalType, false, ExprCtx, OutNode);
	}
	const bool bLogicType = NegativeKind == ETypeKind::Logic && PositiveKind == ETypeKind::Logic;
	if (IsLogicMacroCall(Context, MacroCall) != bLogicType)
	{
		// TODO: `logic{..}` by another name, an alias of `logic` or the word with a qualifier (LSA:20525-20528), and the
		// word `logic` that is another type: CollectLocals tells a `logic{..}` by the word, and an archetype by any other name
		return false;
	}
	if (bLogicType)
	{
		return AnalyzeMacroCall_Logic(Analysis, MacroCall, NameNode, ExprCtx, OutNode);
	}
	if (!bUnknownClass && IsSingleClass(Context, NegativeNormalType, PositiveNormalType))
	{
		return AnalyzeMacroCall_InstantiateClass(Analysis, MacroCall, NameNode, ClauseIndex, PositiveNormalType, PositiveNormalType, false, ExprCtx, OutNode);
	}
	if (PositiveKind == ETypeKind::Class)
	{
		// The type is not a single known class, but every type it may be is concrete (it is a `concrete_subtype`, or the
		// join of type literals of classes that may each be constructed as `t{}`), so it may be looked up and instantiated
		// at runtime
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		const TQueryHandle<FType> ConcreteType =
			Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::Concrete);
		switch (Constrain(Relation, NameType, ConcreteType))
		{
		case ESubtype::Yes:
		{
			// Only a function's type parameter has a value at runtime. A type variable introduced by `where`, and a
			// parametric class's type parameter, are erased.
			const TQueryHandle<FType> InstanceNormalType = GetNormalType(Analysis, InstanceType);
			if (const FTypeVariableType* TypeVariable = InstanceNormalType.Get()->As<FTypeVariableType>())
			{
				bool bParametricTypeParam = false;
				for (TQueryHandle<FScope> Scope = Analysis.Scope; !Scope.Identity.IsZero() && !bParametricTypeParam; Scope = Scope.Get()->Parent)
				{
					// As _ExplicitParam->_EnclosingScope._bIsParametricTypeScope: the root is in the class of the parametric type
					const TQueryHandle<FDefinition>& ScopeFunction = Scope.Get()->Function;
					if (Scope.Get()->Kind != EScopeKind::Function || ScopeFunction.Identity.IsZero() || ScopeFunction.Get()->Kind != EDeclarationKind::Function)
					{
						continue;
					}
					const FFunctionSignature& ScopeSignature = *Context.Execute(FunctionSignatureQuery, Analysis.Project, ScopeFunction).Get();
					bParametricTypeParam = ScopeSignature.HasParams() && ScopeSignature.bParametricTypeScope
						&& ScopeSignature.Params.ContainsByPredicate([&InstanceNormalType](const FFunctionParam& Param) { return TQueryHandle<FType>(Param.ImplicitParam) == InstanceNormalType; });
				}
				if (TypeVariable->ExplicitParamVariable.IsNullOrEmpty() || bParametricTypeParam)
				{
					const TQueryHandle<FType> PrintedInstanceType = GetPrintedType(Analysis, InstanceType);
					if (PrintedInstanceType.IsNullOrEmpty()
						|| !Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
							uLang::CUTF8String("The type `%s` is not available at runtime, so may not be instantiated.", AsCode(Context, *PrintedInstanceType.Get()).AsCString())))
					{
						return false;
					}
					OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
					return true;
				}
				if (Analysis.FunctionState == nullptr
					|| !Analysis.FunctionState->TypeVariables.ContainsByPredicate(
						[&InstanceNormalType](const FFunctionTypeVariable& Candidate) { return TQueryHandle<FType>(Candidate.Variable) == InstanceNormalType; }))
				{
					// TODO: a type parameter of a function the root is not the body of and that is no parametric type
					return false;
				}
			}
			return AnalyzeMacroCall_InstantiateClass(Analysis, MacroCall, NameNode, ClauseIndex, PositiveNormalType, InstanceType, true, ExprCtx, OutNode);
		}
		case ESubtype::No:
			break;
		case ESubtype::NotHandled:
		default:
			return false;
		}
	}

	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	if (NegativeKind == ETypeKind::Class && PositiveKind == ETypeKind::Class)
	{
		const TQueryHandle<FType> PrintedNegativeType = GetPrintedType(Analysis, TypeType->NegativeType);
		const TQueryHandle<FType> PrintedPositiveType = GetPrintedType(Analysis, PositiveNormalType);
		if (PrintedNegativeType.IsNullOrEmpty() || PrintedPositiveType.IsNullOrEmpty()
			|| !Report(Analysis, Name, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
				uLang::CUTF8String("Cannot instantiate unknown class bounded below by %s and above by %s.", AsCode(Context, *PrintedNegativeType.Get()).AsCString(),
					AsCode(Context, *PrintedPositiveType.Get()).AsCString())))
		{
			return false;
		}
	}
	else
	{
		// The type of the name is known here: it is a type of types
		const TQueryHandle<FType> PrintedNameType = GetPrintedType(Analysis, NameType);
		if (PrintedNameType.IsNullOrEmpty()
			|| !Report(Analysis, Name, VerseLegacy::EDiagnostic::ErrSemantic_UnrecognizedMacro, uLang::CUTF8String("%s is not a macro.", AsCode(Context, *PrintedNameType.Get()).AsCString())))
		{
			return false;
		}
	}
	OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
	return true;
}
