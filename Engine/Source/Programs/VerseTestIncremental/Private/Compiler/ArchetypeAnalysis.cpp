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
#include "Compiler/GlitchQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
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

// As SDataMemberIndex::FindByName (LSA:19112-19124): the first member of the name, -1 if the index has none
static int32 FindByName(const FDataMemberIndex& DataMemberIndex, const uLang::CUTF8StringView& Name)
{
	return DataMemberIndex.DataMemberInfos.IndexOfByPredicate([&Name](const FDataMemberInfo& Info) { return Info.Member.Get()->Name.ToStringView() == Name; });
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

// What the arguments of an archetype are held against: the class and what it may give
struct FArchetypeClass
{
	TQueryHandle<FDefinition> Definition;
	const FDataMemberIndex& DataMemberIndex;

	// As SDataMemberInfo::bHasInitializer, one per member of the index: an argument gives it
	TArray<bool> HasInitializer;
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
	const uLang::CUTF8String& ClassName = Class.Definition.Get()->Name;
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
	if (Class.HasInitializer[MemberIndex]
		&& !Report(Analysis, Definition, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition, uLang::CUTF8String("`%s.%s` already defined.", ClassName.AsCString(), Member.Name.AsCString())))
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
	// its own prototype, so of every upload version (CDefinition::IsFinal).
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFinalSpecifierFixes(Analysis.UploadedAtFNVersion))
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

	if (Member.Scope.Get()->Type.Get()->Kind == EDeclarationKind::Function)
	{
		// TODO: a member of the class of a parametric type, which the class inherits through an instance: its types have the
		// instance's arguments for the type variables (GetInstanceMemberType gives the positive one)
		return false;
	}
	const FDataDefinitionType& MemberType = *Context.Execute(DataDefinitionTypeQuery, Analysis.Project, MemberHandle).Get();
	if (MemberType.Kind != EDataDefinitionTypeKind::HasType)
	{
		// TODO: a member whose type is not handled
		return false;
	}

	// If the data member is a unique pointer, the initializer should be of the pointer's value type
	TQueryHandle<FType> NegativeMemberValueType = MemberType.NegativeType;
	TQueryHandle<FType> PositiveMemberValueType = MemberType.PositiveType;
	if (Member.bVar || Member.bLive)
	{
		const FPointerType* PositiveMemberPointerType = GetNormalType(PositiveMemberValueType).Get()->As<FPointerType>();
		check(PositiveMemberPointerType != nullptr);
		NegativeMemberValueType = PositiveMemberPointerType->NegativeValueType;
		PositiveMemberValueType = PositiveMemberPointerType->PositiveValueType;
	}

	// As SetElement(TSRef<CExprIdentifierData>::New(*_Program, *MemberInfo->Member)): the member, with no mapping
	FAnalyzedDefinition Argument;
	FAnalyzedIdentifier Element;
	Element.Definition = MemberHandle;
	Argument.Element = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, GetSourceId(Analysis, Identifier), false, MemberType.PositiveType, Element);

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

// As AnalyzeArchetypeInstantiation (LSA:19381-19591), of an archetype of a class that is known: OutArguments are the nodes
// of the arguments of Instantiation. ClassType: the class. False if not handled.
static bool AnalyzeArchetypeInstantiation(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& Instantiation, const TQueryHandle<FType>& ClassType, FArchetypeClass& Class,
	const FExprCtx& ExprCtx, TArray<int32>& OutArguments)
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
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Instantiation.Clauses()[0].Exprs())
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
			const VerseInc::EAstNodeType ExprType = Expr->GetNodeType();
			if (ExprType == VerseInc::EAstNodeType::Invoke_Invocation || ExprType == VerseInc::EAstNodeType::MacroCall || ExprType == VerseInc::EAstNodeType::Flow_CodeBlock
				|| ExprType == VerseInc::EAstNodeType::Invoke_MakeTuple)
			{
				// TODO: the call of a constructor function, which is analyzed in a capture scope and stands for the members its
				// class gives (LSA:19468-19538, 19579-19582); `block` and `let`, which stay (LSA:19491-19495); two arguments
				// between which a `;` or a new line is, a tuple that is wrapped in a block with a warning (LSA:19542-19552);
				// and what a `using` reads of an archetype (ArchetypeInstantiationArgument, LSA:20654)
				return false;
			}

			if (!AnalyzeExpression(Analysis, *Expr, ExprCtx.WithResultIsIgnored().With(ExprCtx.AllowedEffects.Without(EVerseEffect::Suspends)), Argument))
			{
				return false;
			}
			const VerseInc::EAstNodeType ArgumentType = Analysis.Tree.Nodes[Argument].GetNodeType();
			if (ArgumentType == VerseInc::EAstNodeType::Flow_CodeBlock || ArgumentType == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				// TODO: an expression that is analyzed to a block, which stays before the version of
				// RejectAssignmentsInArchetypeExpressions, and to a call (LSA:19491-19538)
				return false;
			}
			if (!Report(Analysis, *Expr, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Unsupported argument to archetype instantiation."))
			{
				return false;
			}
			Argument = Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), Argument);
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
		if (!Report(Analysis, Instantiation, VerseLegacy::EDiagnostic::ErrSemantic_MissingDataMemberInitializer,
				uLang::CUTF8String("Object archetype must initialize data member `%s`.", MemberInfo.Member.Get()->Name.AsCString())))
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

// As AnalyzeMacroCall_InstantiateClass (LSA:19600-19732) of a class that is known, with what the task it defers does.
// NameNode: the analyzed name of MacroCall. ClassType: the class it is, a normal type. False if not handled.
static bool AnalyzeMacroCall_InstantiateClass(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const TQueryHandle<FType>& ClassType,
	const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FDesugaredProject>& Project = Analysis.Project;

	// Validate that the macro is the right form
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
		return true;
	}

	const TQueryHandle<FDefinition>& ClassDefinition = ClassType.Get()->As<FClassType>()->Definition.Declaration;
	if (ClassDefinition.Identity.IsZero() || ClassDefinition.Get()->Kind == EDeclarationKind::Function)
	{
		// TODO: a built-in class. An instance of a parametric class, whose name is a call (LSA:20410-20445): the members
		// have the instance's arguments in their types, and so has the name of the class in a message.
		return false;
	}
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, ClassDefinition).Get();
	if (GetClassMacroCall(Context, *ClassDefinition.Get(), ClassKind) == nullptr || !Specifiers.bClass)
	{
		return false;
	}
	const ESpecifier AttributeType = IsAttributeType(Context, Project, ClassDefinition);
	if (AttributeType == ESpecifier::NotHandled
		|| (AttributeType == ESpecifier::Yes
			&& (ExprCtx.ResultContext != EResultContext::ResultIsUsedAsAttribute || !VerseLegacy::VerseFN::UploadedAtFNVersion::AttributesRequireComputes(Analysis.UploadedAtFNVersion))))
	{
		// TODO: a class whose super class list is not handled; an archetype of an attribute class where it is no attribute,
		// which is ErrSemantic_IncorrectUseOfAttributeType but in a constructor function (LSA:19674-19687); and an attribute
		// before the version of AttributesRequireComputes, which is analyzed with `transacts` allowed and held against no
		// effects (LSA:19693-19701)
		return false;
	}
	if (!Analysis.Function.Identity.IsZero())
	{
		const FDefinitionAttributes& FunctionAttributes = *Context.Execute(DefinitionAttributesQuery, Project, Analysis.Function).Get();
		if (FunctionAttributes.bNotHandled || IsConstructor(*Context.Execute(BuiltInTableQuery).Get(), FunctionAttributes) != ESpecifier::No)
		{
			// TODO: the body of a constructor function, which is its archetype and is held against the return type another
			// way (ValidateConstructorFunctionBody, LSA:9655-9702): with constructor functions
			return false;
		}
	}

	// As the task the legacy analyzer defers until all types and data members are analyzed (LSA:19634-19729)
	TArray<int32> Arguments;
	bool bConstructs = false;
	bool bInitializingDefaults = false;
	if (ClassKind == EClassDefinitionKind::Interface)
	{
		// Can't do archetype instancing though an interface type unless we're using a concrete_subtype(interface)
		if (!Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Archetype construction of interface types is not allowed."))
		{
			return false;
		}
	}
	else if (Specifiers.Abstract != ESpecifier::No)
	{
		if (Specifiers.Abstract != ESpecifier::Yes
			|| !Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedAbstractClass,
				uLang::CUTF8String("Cannot instantiate class `%s` because it has the `abstract` attribute. Use a subclass of it.", ClassDefinition.Get()->Name.AsCString())))
		{
			return false;
		}
	}
	else if (!IsInitializingDefaultsOf(Analysis, ClassDefinition, bInitializingDefaults))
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
	else
	{
		// Check that the class and its constructor are accessible
		if (!RequireConstructorAccessible(Analysis, MacroCall, ClassDefinition, Specifiers, ClassKind == EClassDefinitionKind::Interface ? "interface" : "class"))
		{
			return false;
		}

		bool bDictatesAllowed = false;
		if (Specifiers.bConstructorEffectsNotHandled || !ExprCtx.AllowedEffects.Allows(EVerseEffect::Dictates, bDictatesAllowed))
		{
			// TODO: a class whose effect specifiers are not handled (ClassSpecifiersQuery), and a context whose effects are not known
			return false;
		}

		// As IsUserPredictsContext (LSA:8805-8808): user code gets a reduced <predicts> feature set
		if (ClassKind != EClassDefinitionKind::Struct && !Specifiers.ConstructorEffects[EVerseEffect::Dictates] && !bDictatesAllowed && !CanAccessEpicInternal(Context, Analysis.Scope))
		{
			const TQueryHandle<FType> PrintedClassType = GetPrintedType(Analysis, ClassType);
			if (PrintedClassType.IsNullOrEmpty()
				|| !Report(Analysis, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
					uLang::CUTF8String("Class `%s` cannot be instantiated in a <predicts> context; only structs can.", AsCode(Context, *PrintedClassType.Get()).AsCString())))
			{
				return false;
			}
		}

		const FDataMemberIndex& DataMemberIndex = *Context.Execute(ArchetypeInstantiationMemberIndexQuery, Project, ClassDefinition).Get();
		if (DataMemberIndex.bNotHandled)
		{
			return false;
		}
		FArchetypeClass Class{ClassDefinition, DataMemberIndex};
		Class.HasInitializer.SetNumZeroed(DataMemberIndex.DataMemberInfos.Num());
		if (!AnalyzeArchetypeInstantiation(Analysis, MacroCall, ClassType, Class, ExprCtx, Arguments))
		{
			return false;
		}
		bConstructs = true;
	}

	// The CExprArchetypeInstantiation takes the place of the macro call, with its mapping. Its type is the class. Where it
	// is an error the clause is as the desugarer made it, and it has no arguments.
	OutNode = Analysis.Tree.AddArchetypeInstantiation(GetSourceId(Analysis, MacroCall), IsMapped(MacroCall), ClassType, NameNode, Arguments);
	if (!bConstructs)
	{
		return true;
	}

	// Require that the class's constructor effects are allowed in the current context
	FEffectSet AllowedConstructorEffects;
	const bool bAllowedKnown = ExprCtx.AllowedEffects.GetAllowedConstructorEffects(AllowedConstructorEffects);
	return RequireEffects(Analysis, OutNode, Specifiers.ConstructorEffects, bAllowedKnown ? FAllowedEffects(AllowedConstructorEffects) : FAllowedEffects(),
		"archetype instantiation constructs a class that");
}

// As SemanticTypeUtils::AsSingleClass (LegacySemanticTypes.cpp:5972-5980), of two normal types
static bool IsSingleClass(IQueryContext& Context, const TQueryHandle<FType>& NegativeNormalType, const TQueryHandle<FType>& PositiveNormalType)
{
	return PositiveNormalType.Get()->Kind == ETypeKind::Class && AsPositive(Context, NegativeNormalType) == AsPositive(Context, PositiveNormalType);
}

bool AnalyzeTypeMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FType> NameType = Analysis.Tree.Nodes[NameNode].ResultType;
	// The type of the name can be a flow type of the analysis that is still live
	const FTypeType* TypeType = GetNormalType(Analysis, NameType).Get()->As<FTypeType>();
	check(TypeType != nullptr);

	const TQueryHandle<FType> NegativeNormalType = GetNormalType(Analysis, TypeType->NegativeType);
	const TQueryHandle<FType> PositiveNormalType = GetNormalType(Analysis, TypeType->PositiveType);
	if (MentionsSlotType(NegativeNormalType) || MentionsSlotType(PositiveNormalType))
	{
		// TODO: a type with a flow type of the analysis in it, as the instance of a parametric class with one for an argument,
		// whose members' types the archetype reads (LSA:19381-19591, 19634-19729)
		return false;
	}
	const ETypeKind NegativeKind = NegativeNormalType.Get()->Kind;
	const ETypeKind PositiveKind = PositiveNormalType.Get()->Kind;
	if (PositiveKind == ETypeKind::Variable)
	{
		// TODO: a type parameter, which may be instantiated as the class its upper bound is where it has a value at runtime
		// (StripTypeVariables, LSA:20517-20522, 20546-20555): with parametric functions
		return false;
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
	if (IsSingleClass(Context, NegativeNormalType, PositiveNormalType))
	{
		return AnalyzeMacroCall_InstantiateClass(Analysis, MacroCall, NameNode, PositiveNormalType, ExprCtx, OutNode);
	}
	if (PositiveKind == ETypeKind::Class)
	{
		// The type is not a single known class, but every type it may be is concrete, so it may be looked up and
		// instantiated at runtime
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		const TQueryHandle<FType> ConcreteType =
			Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::Concrete);
		if (Constrain(Relation, NameType, ConcreteType) != ESubtype::No)
		{
			// TODO: the archetype of a `concrete_subtype`, whose class is looked up at runtime (bIsDynamicConcreteType,
			// LSA:20537-20556, 19406-19417, 19718-19727), and a relation that is not handled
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
