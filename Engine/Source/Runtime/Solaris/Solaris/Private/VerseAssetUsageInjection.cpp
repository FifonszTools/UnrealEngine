// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_COMPILER

#include "VerseAssetUsageInjection.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "HAL/LowLevelMemTracker.h"
#include "Logging/LogMacros.h"
#include "Misc/PackageName.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SolarisCompiledPackageRegistry.h"
#include "SolarisCVars.h"
#include "SolarisIde.h"
#include "SolarisRuntime.h"
#include "uLang/Toolchain/ProgramBuildManager.h"
#include "ULangUEUtils.h"
#include "VerseAssetReflection.h"
#include "VerseAssetUsage.h"
#include "VerseVM/VVMPackageName.h"
#include "uLang/Semantics/AccessLevel.h"
#include "uLang/Semantics/DataDefinition.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/Semantics/TypeAlias.h"
#include "uLang/SourceProject/PackageRole.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseAssetUsage, Log, All);
LLM_DEFINE_TAG(SolarisIde_AssetUsage);

namespace VerseAssetUsageInjectionPrivate
{

using namespace UE::VersePackage;
using namespace uLang;

namespace
{

/* Classification helpers
 *****************************************************************************/

/**
 * The definition kinds that can be usage nodes. Modules, enums, unions and the rest are inlined into whatever encloses
 * them.
 */
bool IsUsageKind(CDefinition::EKind Kind)
{
	switch (Kind)
	{
	case CDefinition::EKind::Function:
	case CDefinition::EKind::Data:
	case CDefinition::EKind::Class:
	case CDefinition::EKind::TypeAlias:
		return true;
	default:
		return false;
	}
}

AUTORTFM_DISABLE bool IsPathable(const CDefinition& Definition)
{
	for (const CScope* Scope = &Definition._EnclosingScope; Scope; Scope = Scope->GetParentScope())
	{
		switch (Scope->GetKind())
		{
		case CScope::EKind::Program:
			return true;
		case CScope::EKind::Module:
		case CScope::EKind::ModulePart:
		case CScope::EKind::Snippet:
		case CScope::EKind::Class:
			break;
		default:
			return false;
		}
	}
	return true;
}

// `<private>` is only allowed inside classes and interfaces, and grants access only from within that same class or
// interface; each is defined by a single package, so no other package can reference the definition.
AUTORTFM_DISABLE bool IsPackagePrivate(const CDefinition& Definition)
{
	for (const CDefinition* Enclosing = &Definition; Enclosing; Enclosing = Enclosing->GetEnclosingDefinition())
	{
		if (Enclosing->DerivedAccessLevel()._Kind == SAccessLevel::EKind::Private)
		{
			return true;
		}
	}
	return false;
}

// The path a definition's node is keyed by.  The definition must be in a package.  A class's path has to be its
// UVerseClass::PackageRelativeVersePath under VersePathUtils::ReplaceSeparators: FCompiledPackageRegistry::FindClassNode
// depends on it.
AUTORTFM_DISABLE CUTF8String GetDefinitionPath(const CDefinition& Definition)
{
	CUTF8StringBuilder Builder;
	switch (Definition.GetKind())
	{
	case CDefinition::EKind::Function:
		Definition.AsChecked<CFunction>().GetScopePath(Builder, '.', EPathMode::PackageRelative);
		break;
	case CDefinition::EKind::Data:
		Definition.AsChecked<CDataDefinition>().GetScopePath(Builder, '.', EPathMode::PackageRelative);
		break;
	case CDefinition::EKind::Class:
		Definition.AsChecked<CClass>().GetScopePath(Builder, '.', EPathMode::PackageRelative);
		break;
	case CDefinition::EKind::TypeAlias:
		Definition.AsChecked<CTypeAlias>().GetPath(Builder, '.', EPathMode::PackageRelative);
		break;
	default:
		break;
	}
	return Builder.MoveToString();
}

// Identifiers can refer to instantiations (members of a parametric type, a class's negative/instantiated forms).  Edges
// always target the one definition the source declared, so that every use of it agrees on a single path.
AUTORTFM_DISABLE const CDefinition& NormalizeTarget(const CDefinition& Target)
{
	if (const CClass* Class = Target.AsNullable<CClass>())
	{
		return *Class->_Generalized;
	}
	const CDefinition* Prototype = Target.GetPrototypeDefinition();
	return Prototype ? *Prototype : Target;
}

// The class a type alias names, if it names one.
AUTORTFM_DISABLE const CClass* GetAliasedClass(const CTypeAlias& TypeAlias)
{
	const CTypeBase* ToType = TypeAlias.GetType();
	if (!ToType)
	{
		return nullptr;
	}
	const CNormalType& ConcreteType = ToType->GetNormalType();
	return ConcreteType.GetKind() == ETypeKind::Class
		? static_cast<const CClass*>(&ConcreteType)
		: nullptr;
}

/* FAssetUsageVisitor
 *****************************************************************************/

/**
 * Visitor for a single Verse Package.
 * 
 * Default recursive AST walk, keeping a stack of the pathable definitions that enclose the current AST node.
 * Each node has two passes:
 * 1. Identify edges (how the graph is made)
 * 2. Identify soft-object paths (which assets are used?)
 */
class AUTORTFM_DISABLE FAssetUsageVisitor : public SAstVisitor
{
public:
	FAssetUsageVisitor(const CSemanticProgram& InProgram, const CAstPackage& InPackage)
		: Program(InProgram)
		, Package(InPackage)
		, ImportAsAttrClass(InProgram._import_as_attribute.Get())
		, PreloadAttrClass(InProgram._preload.Get())
		, DeprecatedAttrClass(InProgram._deprecatedClass)
	{
	}

	virtual ~FAssetUsageVisitor() = default;

	/** Visits the package and returns what it recorded. */
	FAssetUsageGraph Run();

	//~ Begin SAstVisitor interface
	virtual void Visit(const char* FieldName, CAstNode& AstNode) override { VisitElement(AstNode); }
	virtual void VisitElement(CAstNode& AstNode) override;
	//~ End SAstVisitor interface

private:
	/** Returns `true` if it pushed a usage node, to be popped once the children have been visited. */
	bool IdentifyEdges(const CAstNode& AstNode);

	/** Returns `true` if it pushed a `@preload` scope, to be popped once the children have been visited. */
	bool IdentifySoftObjectPaths(const CAstNode& AstNode);

	struct FNodeBuilder
	{
		CUTF8String Path;
		CUTF8String ParentClass;
		::TSet<CUTF8String> Calls;
		::TSet<FAssetUsageNodeKey> Imports;

		// Indices into Paths (the visit-order list)
		::TArray<int32> Assets;
		::TArray<int32> PreloadAssets;

		// Overloads share a node, so it is only private if every one of them is (each one clears this if it isn't).
		bool bIsPackagePrivate = true;
	};

	struct FStackEntry
	{
		int32 Node;
		bool bIsClass;
	};

	// GRAPH FUNCTIONS
	// We still need find-or-add even with a strict DAG traversal because function overloads map to the same node.
	int32 FindOrAddNode(const CUTF8String& Path);

	/** The innermost pathable definition, or the package's root node ("") outside of any. */
	int32 GetCurrentNodeIdx();

	// The path of `Definition` if it can be a usage node, else empty (memoized; every identifier asks).
	const CUTF8String& GetUsagePath(const CDefinition& Definition);

	/** Returns false if the definition is not pathable and thus should not have its own node. */
	bool TryPushUsageNode(const CDefinition& Definition, bool bIsClass);

	void AddEdge(const CDefinition& Target);

	// ASSET FUNCTIONS
	/** Records it to the current nod, returns its visit-order index or INDEX_NONE if the string is empty */
	int32 AddSoftObjectPath(const CUTF8String& PathString);

	/** Records the redirector at /<MountPoint>/<PackageRelativePath> if the AssetRegistry holds one there */
	void TryAddRedirectorAsset(const CAstPackage& AliasPackage, const CUTF8String& PackageRelativePath);

	const CSemanticProgram& Program;
	const CAstPackage& Package;
	const CClass* ImportAsAttrClass;
	const CClass* PreloadAttrClass;
	const CClass* DeprecatedAttrClass;

	::TArray<FNodeBuilder> Nodes;
	::TMap<CUTF8String, int32> NodeIndices;
	::TMap<const CDefinition*, CUTF8String> UsagePaths;
	::TArray<FStackEntry> Stack;

	::TArray<FSoftObjectPath> Paths;
	::TMap<FSoftObjectPath, int32> PathIndices;
	/**
	 * Nodes of the `@preload` classes enclosing the current AST node, innermost last.  Digests store preload asset
	 * lists at class granularity.
	 */
	::TArray<int32> PreloadStack;
};

} // namespace

} // namespace VerseAssetUsageInjectionPrivate

/* FAssetUsageInjection
 *****************************************************************************/

namespace UE::VersePackage
{

using namespace VerseAssetUsageInjectionPrivate;

FAssetUsageInjection::FAssetUsageInjection(TSharedRef<FSolarisRuntime> InRuntime, const FSolarisIde& InOwner)
	: Runtime(MoveTemp(InRuntime))
	, Owner(&InOwner)
{
}

bool FAssetUsageInjection::Ingest(const TSRef<CSemanticProgram>& SemanticResult, const SProgramContext& ProgramContext, const SBuildContext& BuildContext)
{
	// If there are multiple IDE instances, only process results for the one that this injection is associated with.
	const TSPtr<CProgramBuildManager> OwnerBuildManager = Owner->GetBuildManager();
	if (!OwnerBuildManager || &*OwnerBuildManager->GetProgramContext()._Program != &*ProgramContext._Program)
	{
		return /*bHaltCompilation*/ false;
	}

	LLM_SCOPE_BYTAG(SolarisIde_AssetUsage);
	TRACE_CPUPROFILER_EVENT_SCOPE(FAssetUsageInjection::Ingest);

	FCompiledPackageRegistry& Registry = Runtime->GetCompiledPackageRegistry();

	// During boot, we may be compiling while the AR is scanning causing contention, so pause that processing
	// temporarily
	IAssetRegistry::FPauseBackgroundProcessingScope PauseBackgroundProcessingScope;

	// Don't assume the IDE will discard staged usages from a failed build.
	Registry.DiscardStagedAssetUsage();

	for (const CAstCompilationUnit* CompilationUnit : SemanticResult->_AstProject->OrderedCompilationUnits())
	{
		for (const CAstPackage* Package : CompilationUnit->Packages())
		{
			// Packages built from digests or loaded cooked have no bodies to visit; they keep what their last source
			// compile (or their digest) recorded.
			if (Package->_Role != EPackageRole::Source)
			{
				continue;
			}

			FAssetUsageVisitor Visitor(*SemanticResult, *Package);
			Registry.StagePackageAssetUsage(FULangConversionUtils::ULangStrToFName(Package->_Name), Visitor.Run());
		}
	}

	return /*bHaltCompilation=*/false;
}

}

namespace VerseAssetUsageInjectionPrivate
{

namespace
{

/* FAssetUsageVisitor: traversal
 *****************************************************************************/

FAssetUsageGraph FAssetUsageVisitor::Run()
{
	if (Package._RootModule && Package._RootModule->GetAstPackage())
	{
		Package._RootModule->GetAstPackage()->VisitChildren(*this);
	}
	check(Stack.IsEmpty() && PreloadStack.IsEmpty());

	// Sort the paths, then translate each node's visit-order indices into sorted-set indices.
	FSoftObjectPaths SortedPaths{ CopyTemp(Paths) };
	::TArray<FSoftObjectPathIndex> VisitToSorted;
	VisitToSorted.Reserve(Paths.Num());
	for (const FSoftObjectPath& Path : Paths)
	{
		VisitToSorted.Add(SortedPaths.IndexOf(Path));
	}

	FAssetUsageNodeMap Result;
	Result.Reserve(Nodes.Num());
	auto ShuffleFromVisitToSortedOrder = [&VisitToSorted](TConstArrayView<int32> VisitIndices)
	{
		::TArray<FSoftObjectPathIndex> Result;
		Result.Reserve(VisitIndices.Num());
		for (const int32 VisitIndex : VisitIndices)
		{
			Result.Add(VisitToSorted[VisitIndex]);
		}
		Result.Sort();
		return Result;
	};

	// Calls will be collected as TSet<string> before being converted to array of node indices in a batch 
	auto CallsToNodeIndices = [this](const CUTF8String& CallerPath, const ::TSet<CUTF8String>& Calls)
	{
		::TArray<FAssetUsageNodeIndex> Indices;
		Indices.Reserve(Calls.Num());
		for (const CUTF8String& Call : Calls)
		{
			if (const int32* Index = NodeIndices.Find(Call))
			{
				Indices.Add(FAssetUsageNodeIndex(*Index));
			}
			else
			{
				// Every same-package definition an edge can name should have been visited by now, so this is a gap in
				// the visitor. The edge has nothing to reach, so it is dropped.
				UE_LOGF(LogVerseAssetUsage, Warning, "'%s' in package %s calls '%s', which has no usage node; dropping the edge.",
					CallerPath.AsCString(), Package._Name.AsCString(), Call.AsCString());
			}
		}
		Indices.Sort();
		return Indices;
	};

	// Many nodes import the same few definitions, so import addressees are tokenized.
	TIndexedArray<FAssetUsageImportIndex, FAssetUsageNodeKey> Imports;
	::TMap<FAssetUsageNodeKey, FAssetUsageImportIndex> ImportIndices;
	auto ImportsToIndices = [&Imports, &ImportIndices](const ::TSet<FAssetUsageNodeKey>& NodeImports)
	{
		::TArray<FAssetUsageImportIndex> Indices;
		Indices.Reserve(NodeImports.Num());
		for (const FAssetUsageNodeKey& Import : NodeImports)
		{
			const FAssetUsageImportIndex* Existing = ImportIndices.Find(Import);
			Indices.Add(Existing ? *Existing : ImportIndices.Add(Import, Imports.Add(Import)));
		}
		Indices.Sort();
		return Indices;
	};

	// Result starts empty and paths are unique.  Each node's insertion index becomes its key for SoA data.
	TIndexedBitArray<FAssetUsageNodeIndex> PackagePrivateNodes(false, Nodes.Num());
	for (int32 Index = 0; Index < Nodes.Num(); ++Index)
	{
		FNodeBuilder& Node = Nodes[Index];
		PackagePrivateNodes[FAssetUsageNodeIndex(Index)] = Node.bIsPackagePrivate;

		::TArray<FAssetUsageNodeIndex> Calls = CallsToNodeIndices(Node.Path, Node.Calls);
		::TArray<FAssetUsageImportIndex> NodeImports = ImportsToIndices(Node.Imports);
		Result.Add(MoveTemp(Node.Path),
			FAssetUsageNode(ShuffleFromVisitToSortedOrder(Node.Assets), MoveTemp(Calls),
				MoveTemp(NodeImports), MoveTemp(Node.ParentClass), ShuffleFromVisitToSortedOrder(Node.PreloadAssets)));
	}
	return FAssetUsageGraph(MoveTemp(SortedPaths), MoveTemp(Imports), MoveTemp(Result), MoveTemp(PackagePrivateNodes));
}

void FAssetUsageVisitor::VisitElement(CAstNode& AstNode)
{
	const EAstNodeType NodeType = AstNode.GetNodeType();
	if (NodeType == EAstNodeType::Definition_Using || NodeType == EAstNodeType::Definition_Import)
	{
		// These affect name resolution, can't result in asset usage.
		return;
	}

	// Edges first, so that "current node" is correct for IdentifySoftObjectPaths
	const bool bPushedNode = IdentifyEdges(AstNode);
	const bool bPushedPreload = IdentifySoftObjectPaths(AstNode);

	AstNode.VisitChildren(*this);

	if (bPushedPreload)
	{
		PreloadStack.Pop(EAllowShrinking::No);
	}
	if (bPushedNode)
	{
		Stack.Pop(EAllowShrinking::No);
	}
}

/* FAssetUsageVisitor: how the graph is made
 *****************************************************************************/

bool FAssetUsageVisitor::IdentifyEdges(const CAstNode& AstNode)
{
	switch (AstNode.GetNodeType())
	{
	case EAstNodeType::Definition_Function:
	{
		const CExprFunctionDefinition& Expr = static_cast<const CExprFunctionDefinition&>(AstNode);
		// _Function is TSRef not TSPtr so dereference is safe without checking, same for cases below
		return TryPushUsageNode(*Expr._Function, /*bIsClass*/ false);
	}
	case EAstNodeType::Definition_Data:
	{
		const CExprDataDefinition& Expr = static_cast<const CExprDataDefinition&>(AstNode);
		return TryPushUsageNode(*Expr._DataMember, /*bIsClass*/ false);
	}
	case EAstNodeType::Definition_Class:
	{
		const CClass& Class = *static_cast<const CExprClassDefinition&>(AstNode)._Class._Generalized;
		const bool bPushed = TryPushUsageNode(Class, /*bIsClass*/ true);

		// SuperTypes is not reliable, must check _Superclass + _SuperInterfaces
		if (Class._Superclass)
		{
			AddEdge(*Class._Superclass);
		}
		for (const CClass* SuperInterface : Class._SuperInterfaces)
		{
			if (SuperInterface)
			{
				AddEdge(*SuperInterface);
			}
		}
		return bPushed;
	}
	case EAstNodeType::Definition_TypeAlias:
	{
		const CTypeAlias& TypeAlias = *static_cast<const CExprTypeAliasDefinition&>(AstNode)._TypeAlias;
		const bool bPushed = TryPushUsageNode(TypeAlias, /*bIsClass*/ false);
		if (const CClass* AliasedClass = GetAliasedClass(TypeAlias))
		{
			AddEdge(*AliasedClass);
		}
		return bPushed;
	}

	case EAstNodeType::Identifier_Function:
		AddEdge(static_cast<const CExprIdentifierFunction&>(AstNode)._Function);
		return false;
	case EAstNodeType::Identifier_Data:
		AddEdge(static_cast<const CExprIdentifierData&>(AstNode)._DataDefinition);
		return false;
	case EAstNodeType::Identifier_Class:
		if (const CClass* Class = static_cast<const CExprIdentifierClass&>(AstNode).GetClass(Program))
		{
			AddEdge(*Class);
		}
		return false;
	case EAstNodeType::Identifier_TypeAlias:
		AddEdge(static_cast<const CExprIdentifierTypeAlias&>(AstNode)._TypeAlias);
		return false;
	case EAstNodeType::Identifier_OverloadedFunction:
		// Special runtime-resolved invocation overload used for getter/setter.
		for (const CFunction* Overload : static_cast<const CExprIdentifierOverloadedFunction&>(AstNode)._FunctionOverloads)
		{
			if (Overload)
			{
				AddEdge(*Overload);
			}
		}
		return false;

	default:
		return false;
	}
}

int32 FAssetUsageVisitor::FindOrAddNode(const CUTF8String& Path)
{
	if (const int32* Existing = NodeIndices.Find(Path))
	{
		return *Existing;
	}
	const int32 Index = Nodes.AddDefaulted();
	Nodes[Index].Path = Path;
	NodeIndices.Add(Path, Index);
	return Index;
}

int32 FAssetUsageVisitor::GetCurrentNodeIdx()
{
	// We might not have encountered a pathable node yet (e.g. still in Module land)
	return Stack.IsEmpty()
		? INDEX_NONE
		: Stack.Last().Node;
}

const CUTF8String& FAssetUsageVisitor::GetUsagePath(const CDefinition& Definition)
{
	if (const CUTF8String* Cached = UsagePaths.Find(&Definition))
	{
		return *Cached;
	}

	CUTF8String Path;
	if (IsUsageKind(Definition.GetKind()) && IsPathable(Definition))
	{
		Path = GetDefinitionPath(Definition);
	}
	return UsagePaths.Add(&Definition, MoveTemp(Path));
}

bool FAssetUsageVisitor::TryPushUsageNode(const CDefinition& Definition, bool bIsClass)
{
	const CUTF8String Path = GetUsagePath(Definition);
	if (Path.IsEmpty())
	{
		return false;
	}

	// A usage node nested in another is linked from it, so reaching a class reaches its data members. Same package by
	// construction (both are in the AST being visited).
	// A class links only those member functions that override something.  An override can run without being directly
	// referenced, when it is called through a base class or interface (type erasure), so reaching the class (as good as
	// instantiating it) is taken to reach its overrides.  Its other member functions are only reached by being called
	// directly.
	if (!Stack.IsEmpty())
	{
		FNodeBuilder& Parent = Nodes[Stack.Last().Node];
		const bool bIsUnlinkedMemberFunction = Stack.Last().bIsClass
			&& Definition.GetKind() == CDefinition::EKind::Function
			&& !Definition.GetOverriddenDefinition();
		if (Parent.Path != Path && !bIsUnlinkedMemberFunction)
		{
			Parent.Calls.Add(Path);
		}
	}

	// The nearest enclosing class, a class counting as its own: a class and its members then share one ParentClass.
	CUTF8String ParentClass;
	if (bIsClass)
	{
		ParentClass = Path;
	}
	else
	{
		for (int32 StackIndex = Stack.Num() - 1; StackIndex >= 0; --StackIndex)
		{
			if (Stack[StackIndex].bIsClass)
			{
				ParentClass = Nodes[Stack[StackIndex].Node].Path;
				break;
			}
		}
	}

	const int32 Index = FindOrAddNode(Path);
	Nodes[Index].ParentClass = MoveTemp(ParentClass);
	Nodes[Index].bIsPackagePrivate &= IsPackagePrivate(Definition);
	Stack.Add({ Index, bIsClass });
	return true;
}

void FAssetUsageVisitor::AddEdge(const CDefinition& Target)
{
	int32 CurrentIndex = GetCurrentNodeIdx();
	if (CurrentIndex == INDEX_NONE)
	{
		return;
	}

	const CDefinition& Normalized = NormalizeTarget(Target);

	// Checked first: GetUsagePath needs a package.
	const CAstPackage* TargetPackage = Normalized._EnclosingScope.GetPackage();
	if (!TargetPackage)
	{
		return;
	}

	// Non-pathable targets are locals of the definition being visited: their own assets already land in the current
	// node, because the walk passes through their definitions.
	const CUTF8String& Path = GetUsagePath(Normalized);
	if (Path.IsEmpty())
	{
		return;
	}

	FNodeBuilder& Node = Nodes[CurrentIndex];
	if (TargetPackage == &Package)
	{
		if (Path != Node.Path)
		{
			Node.Calls.Add(Path);
		}
	}
	else
	{
		Node.Imports.Add(FAssetUsageNodeKey(FULangConversionUtils::ULangStrToFName(TargetPackage->_Name), Path));
	}
}

/* FAssetUsageVisitor: how assets are found
 *****************************************************************************/

// Every pattern that names an asset, recorded on the current usage node:
// - (/Verse.org/Assets)MakeAsset(asset_type, "/Asset/Path")
// - (/Verse.org/Assets)MakeFontFamilyAsset(font_family, "/Asset/Path", Faces)
// - (/Verse.org/Assets)MakeTextureAsset("/Asset/Path", Width, Height)
// - (/Verse.org/Assets/asset:)SetPath("/Asset/Path")
// - (/Verse.org/Assets/material:)MaterialPath:string = "/Asset/Path"
// - @import_as("/Path/To/Generated.Class_C") on a class
// - in an asset-redirector-reflecting package, a class alias or a `@deprecated` asset alias standing for a redirector
//   (`OldName := Folder.NewName`, `OldName_asset:mesh = Folder.NewName_asset`), naming the redirector asset itself
// Inside a `@preload` class, a MakeAsset of an item_definition is additionally recorded as a preload on that class. It
// is recorded by path: resolving it to a primary asset id costs an AssetRegistry lookup, left until it is asked for.
//
// Explicit qualification in the source isn't required; callees and overridden members are matched by their resolved
// qualified names.
bool FAssetUsageVisitor::IdentifySoftObjectPaths(const CAstNode& AstNode)
{
	// Semantic members dereferenced unchecked, as in IdentifyEdges: TSRefs cannot be null.
	switch (AstNode.GetNodeType())
	{
	case EAstNodeType::Definition_Data:
	{
		const CDataDefinition& DataDefinition = *static_cast<const CExprDataDefinition&>(AstNode)._DataMember;
		if (GetQualifiedNameString(DataDefinition.GetBaseOverriddenDefinition()) == "(/Verse.org/Assets/material:)MaterialPath")
		{
			const CExprDefinition* DefinitionAst = DataDefinition.GetAstNode();
			if (DefinitionAst && DefinitionAst->Value() && DefinitionAst->Value()->GetNodeType() == EAstNodeType::Invoke_Type)
			{
				const CExprInvokeType& InvokeTypeExpr = *DefinitionAst->Value().As<CExprInvokeType>();
				if (InvokeTypeExpr._Argument && InvokeTypeExpr._Argument->GetNodeType() == EAstNodeType::Literal_String)
				{
					AddSoftObjectPath(InvokeTypeExpr._Argument.As<CExprString>()->_String);
				}
			}
			return false;
		}

		// Asset aliases emitted for redirectors (`OldName_asset:mesh = Folder.NewName_asset`) only reference the
		// destination, so the redirector itself is found through the alias name, like the class aliases below.
		const CAstPackage* DefinitionPackage = DataDefinition._EnclosingScope.GetPackage();
		if (DefinitionPackage && DefinitionPackage->_bEnableAssetRedirectorReflection && DeprecatedAttrClass && DataDefinition.HasAttributeClass(DeprecatedAttrClass, Program))
		{
			CUTF8StringBuilder RelativePathBuilder;
			DataDefinition._EnclosingScope.GetScopePath(RelativePathBuilder, '/', EPathMode::PackageRelative);
			DataDefinition._EnclosingScope.GetScopePath(RelativePathBuilder, '/', EPathMode::PackageRelative);

			FString AssetName = FULangConversionUtils::ULangStrToFString(DataDefinition.AsNameCString());
			AssetName.RemoveFromEnd(Verse::AssetReflection::ToString(Verse::AssetReflection::ESuffix::Asset));

			if (RelativePathBuilder.IsFilled())
			{
				RelativePathBuilder.Append('/');
			}
			RelativePathBuilder.Append(FULangConversionUtils::FStringToULangStr(AssetName).ToStringView());
			TryAddRedirectorAsset(*DefinitionPackage, RelativePathBuilder.MoveToString());
		}
		return false;
	}

	case EAstNodeType::Definition_Class:
	{
		const CClass& Class = *static_cast<const CExprClassDefinition&>(AstNode)._Class._Generalized;

		// A class imported from an existing UClass (e.g. a Blueprint-generated `_C` class) names that class's asset.
		if (ImportAsAttrClass)
		{
			const uLang::TOptional<CUTF8String> ImportPath = Class.GetAttributes().GetAttributeTextValue(ImportAsAttrClass, Program);
			if (ImportPath && ImportPath->ToStringView().EndsWith("_C"))
			{
				AddSoftObjectPath(*ImportPath);
			}
		}

		if (Verse::bProcessPreloadAttributes && PreloadAttrClass && Class.HasAttributeClass(PreloadAttrClass, Program))
		{
			// IdentifyEdges has already pushed the class's own node. A `@preload` class that is not pathable (declared
			// inside a function) lends its preloads to whatever pathable definition encloses it.
			PreloadStack.Push(GetCurrentNodeIdx());
			return true;
		}
		return false;
	}

	case EAstNodeType::Definition_TypeAlias:
	{
		const CTypeAlias& TypeAlias = *static_cast<const CExprTypeAliasDefinition&>(AstNode)._TypeAlias;
		const CAstPackage* AliasPackage = TypeAlias._EnclosingScope.GetPackage();
		if (!ensure(AliasPackage) || !AliasPackage->_bEnableAssetRedirectorReflection || !GetAliasedClass(TypeAlias))
		{
			return false;
		}

		// In such packages, class aliases stand for asset redirectors; the redirector asset itself is named if it
		// really is one.
		TryAddRedirectorAsset(*AliasPackage, TypeAlias.GetPath('/', EPathMode::PackageRelative));
		return false;
	}

	case EAstNodeType::Invoke_Invocation:
	{
		const CExprInvocation& Invocation = static_cast<const CExprInvocation&>(AstNode);
		const CExprIdentifierFunction* CalleeFunc = AsNullable<CExprIdentifierFunction>(Invocation.GetCallee());
		if (!CalleeFunc)
		{
			return false;
		}

		const TSPtr<CExpressionBase>& Argument = Invocation.GetArgument();
		if (const CExprString* AssetPathLiteral = AsNullable<CExprString>(Argument))
		{
			const CUTF8String QualifiedName = GetQualifiedNameString(CalleeFunc->_Function);
			if (QualifiedName == "(/Verse.org/Assets/asset:)SetPath"
				|| QualifiedName == "(/Verse.org/Tests/VerseTestScriptCmd/asset:)SetPath"
				)
			{
				AddSoftObjectPath(AssetPathLiteral->_String);
			}
			return false;
		}

		if (!Argument || Argument->GetNodeType() != EAstNodeType::Invoke_MakeTuple)
		{
			return false;
		}

		const CExprMakeTuple& MakeTupleExpr = *Argument.As<CExprMakeTuple>();
		if (MakeTupleExpr.GetSubExprs().Num() == 2
			&& MakeTupleExpr.GetSubExprs()[0]->GetNodeType() == EAstNodeType::Identifier_Class
			&& MakeTupleExpr.GetSubExprs()[1]->GetNodeType() == EAstNodeType::Literal_String)
		{
			const CUTF8String QualifiedName = GetQualifiedNameString(CalleeFunc->_Function);
			if (QualifiedName == "(/Verse.org/Assets:)MakeAsset"
				|| QualifiedName == "(/Verse.org/Tests/VerseTestScriptCmd:)MakeAsset"
				|| QualifiedName == "(/Verse.org/Tests/VerseCompileBench:)MakeAsset"
				)
			{
				const CExprString& StringExpr = *MakeTupleExpr.GetSubExprs()[1].As<CExprString>();
				const int32 VisitIndex = AddSoftObjectPath(StringExpr._String);

				// Gated on the type so that only the item definition is preloaded, not every mesh/texture/sound the
				// class references. Recorded by path; the registry resolves it to a primary asset id only when asked
				// (including for a digest's payload as it's saved).
				if (Verse::bProcessPreloadAttributes && !PreloadStack.IsEmpty() && VisitIndex != INDEX_NONE)
				{
					const CClass* AssetClass = MakeTupleExpr.GetSubExprs()[0].As<CExprIdentifierClass>()->GetClass(Program);
					if (AssetClass && GetQualifiedNameString(*AssetClass) == "(/UnrealEngine.com/Itemization:)item_definition")
					{
						Nodes[PreloadStack.Last()].PreloadAssets.AddUnique(VisitIndex);
					}
				}
			}
		}
		else if (MakeTupleExpr.GetSubExprs().Num() == 3
			&& MakeTupleExpr.GetSubExprs()[0]->GetNodeType() == EAstNodeType::Literal_String
			&& MakeTupleExpr.GetSubExprs()[1]->GetNodeType() == EAstNodeType::Literal_Number
			&& MakeTupleExpr.GetSubExprs()[2]->GetNodeType() == EAstNodeType::Literal_Number)
		{
			const CUTF8String QualifiedName = GetQualifiedNameString(CalleeFunc->_Function);
			if (QualifiedName == "(/Verse.org/Assets:)MakeTextureAsset"
				|| QualifiedName == "(/Verse.org/Tests/VerseTestScriptCmd:)MakeTextureAsset"
				)
			{
				AddSoftObjectPath(MakeTupleExpr.GetSubExprs()[0].As<CExprString>()->_String);
			}
		}
		else if (MakeTupleExpr.GetSubExprs().Num() == 3
			&& MakeTupleExpr.GetSubExprs()[1]->GetNodeType() == EAstNodeType::Literal_String)
		{
			// The callee alone identifies the call: the family type can be any expression of its subtype, a type alias
			// among them. The faces argument is baked face data, not an asset reference.
			const CUTF8String QualifiedName = GetQualifiedNameString(CalleeFunc->_Function);
			if (QualifiedName == "(/Verse.org/Assets:)MakeFontFamilyAsset"
				|| QualifiedName == "(/Verse.org/Tests/VerseTestScriptCmd:)MakeFontFamilyAsset"
				)
			{
				AddSoftObjectPath(MakeTupleExpr.GetSubExprs()[1].As<CExprString>()->_String);
			}
		}
		return false;
	}

	default:
		return false;
	}
}

int32 FAssetUsageVisitor::AddSoftObjectPath(const CUTF8String& PathString)
{
	const FSoftObjectPath Path(FULangConversionUtils::ULangStrToFString(PathString));
	if (Path.IsNull())
	{
		UE_LOGF(LogVerseAssetUsage, Log, "Ignoring unrecognized asset path '%s' in package %s.",
			PathString.AsCString(), Package._Name.AsCString());
		return INDEX_NONE;
	}

	int32 VisitIndex = Paths.Num();
	if (const int32* Existing = PathIndices.Find(Path))
	{
		VisitIndex = *Existing;
	}
	else
	{
		Paths.Add(Path);
		PathIndices.Add(Path, VisitIndex);
	}
	Nodes[GetCurrentNodeIdx()].Assets.AddUnique(VisitIndex);
	return VisitIndex;
}

void FAssetUsageVisitor::TryAddRedirectorAsset(const CAstPackage& AliasPackage, const CUTF8String& PackageRelativePath)
{
	// Asset reflection names the asset package after the content mount point (see GetVerseNameAndPathForPackage), so
	// the mount point is recovered from the package name. The Verse root module name is not guaranteed to match it.
	const FString MountPointName = Verse::FPackageName::GetMountPointName(*FULangConversionUtils::ULangStrToFString(AliasPackage._Name));
	const FString RedirectorPackageName = FString::Format(TEXT("/{0}/{1}"), { *MountPointName, *FULangConversionUtils::ULangStrToFString(PackageRelativePath) });

	// The alias is named after the redirector object itself (see FInstancedAssetQueryOutput::AddRedirectorFragment).
	const FString RedirectorAssetName = FPackageName::GetShortName(RedirectorPackageName);
	const FTopLevelAssetPath ObjectPath = FTopLevelAssetPath(FName(*RedirectorPackageName), FName(*RedirectorAssetName));
	const FAssetData RedirectorAsset = FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(FSoftObjectPath(ObjectPath));
	if (!RedirectorAsset.IsValid() || !RedirectorAsset.IsRedirector())
	{
		UE_LOGF(LogVerseAssetUsage, Warning, "Redirector alias '%s' in package '%s': '%ls' is invalid or not a redirector.",
			PackageRelativePath.AsCString(), AliasPackage._Name.AsCString(), *ObjectPath.ToString());
		return;
	}

	UE_LOGF(LogVerseAssetUsage, Verbose, "Redirector alias '%s' in package '%s': Recorded redirector '%ls'.",
		PackageRelativePath.AsCString(), AliasPackage._Name.AsCString(), *ObjectPath.ToString());
	AddSoftObjectPath(FULangConversionUtils::FStringToULangStr(RedirectorAsset.GetObjectPathString()));
}

} // namespace

} // namespace VerseAssetUsageInjectionPrivate

#endif // WITH_VERSE_COMPILER
