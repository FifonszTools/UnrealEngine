// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePathInjection.h"
#include "Containers/Array.h"
#include "Delegates/Delegate.h"
#include "HAL/IConsoleManager.h"
#include "Hash/Blake3.h"
#include "IO/IoHash.h"
#include "ISolarisModule.h"
#include "Logging/LogMacros.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryWriter.h"
#include "Verse/VersePathRegistry.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMPackageTypes.h"
#include "VerseScriptReflection.h"
#include "VerseVM/VVMVerseSubobjectBase.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/TypeAlias.h"
#include "ULangUEUtils.h"

DEFINE_LOG_CATEGORY_STATIC(LogVersePathInjection, Log, All);

// Used for Cook On the Fly servers. Currently, not exposed in a public header intentionally (see its definition in Package.cpp)
extern COREUOBJECT_API TMulticastDelegate<void(UPackage*)> OnVersePackageCompiledDelegate;

static bool GEnableVersePathRegistryPopulation = true;
static FAutoConsoleVariableRef CVarEnableVersePathRegistryPopulation(
	TEXT("Verse.EnableVersePathRegistryPopulation"),
	GEnableVersePathRegistryPopulation,
	TEXT("Enables Solaris compilation to populate the Verse Path Registry."),
	ECVF_Default
);

static bool GVersePathRegistryIngestExternalPackages = false;
static FAutoConsoleVariableRef CVarVersePathRegistryIngestExternalPackages(
	TEXT("Verse.VersePathRegistryIngestExternalPackages"),
	GVersePathRegistryIngestExternalPackages,
	TEXT("Requires Verse.EnableVersePathRegistryPopulation. Removes the Source-role restriction in the "
		 "Verse Path Registry ingest so every package in the semantic program (precompiled VNI, cooked "
		 "content, and other digest-built packages) is scanned each build and the registry mirrors what "
		 "the compiler currently sees. Experimental bridge until cook-time VPR serialization."),
	ECVF_Default
);

AUTORTFM_DISABLE static bool IsDefinitionFromPackage(const uLang::CAstPackage& Package, const uLang::CDefinition& Definition)
{
	using namespace uLang;

	if (const CModule* Module = Definition.AsNullable<CModule>())
	{
		// Check if we have a module part that is from our package. If so treat it as 
		// if the definition is from this package and the path registry will handle 
		// the shared definition tracking.
		for (const CModulePart* Part : Module->GetParts())
		{
			const CAstPackage* DefinitionPackage = Part->GetPackage();
			if (DefinitionPackage && DefinitionPackage == &Package)
			{
				return true;
			}
		}
		return false;
	}
	else
	{
		const CAstPackage* DefinitionPackage = Definition._EnclosingScope.GetPackage();
		if (!DefinitionPackage || DefinitionPackage != &Package)
		{
			return false;
		}
		return true;
	}
}

// The compiler grants epic_internal access under the EpicInternalModulePrefixes, which end with a separator
AUTORTFM_DISABLE static ::TArray<UE::Core::FStrongVersePath> GetEpicInternalDomainRoots(const uLang::CSemanticProgram& SemanticProgram)
{
	::TArray<UE::Core::FStrongVersePath> DomainRoots;
	for (const uLang::CUTF8String& EpicInternalModulePrefix : SemanticProgram._EpicInternalModulePrefixes)
	{
		uLang::CUTF8StringView DomainRoot = EpicInternalModulePrefix.ToStringView();
		if (DomainRoot.EndsWith("/"))
		{
			DomainRoot = DomainRoot.SubViewTrimEnd(1);
		}
		DomainRoots.Emplace(FULangConversionUtils::ULangStringViewToFUtf8StringView(DomainRoot));
	}
	return DomainRoots;
}

// An inherited subobject's archetype lives in a super class CDO and the super prefab registers it under its own path.
static bool IsInheritedPrefabSubobject(const UObject* Subobject, const UObject* CDO)
{
	const UObject* Archetype = Subobject ? Subobject->GetArchetype() : nullptr;
	const UObject* ArchetypeOwner = Archetype ? Archetype->GetOuter() : nullptr;
	return ArchetypeOwner && ArchetypeOwner != CDO && ArchetypeOwner->HasAnyFlags(RF_ClassDefaultObject) && CDO->GetClass()->IsChildOf(ArchetypeOwner->GetClass());
}

// Converts the editor-authored VerseAccessibility on a prefab entity/component into the access level and scope paths the registry expects.
static void GetSubobjectMemberAccess(const UObject* Object, EVerseAccessLevel& OutReadAccess, ::TArray<UE::Core::FStrongVersePath>& OutReadScopeAccessPaths)
{
	const UBaseVerseSubobject* Subobject = Cast<UBaseVerseSubobject>(Object);
	if (!Subobject)
	{
		OutReadAccess = EVerseAccessLevel::Public;
		return;
	}

	const FVerseAccessSpecifier& Specifier = UE::AccessSpecifier::GetOwningFieldAccessSpecifier(Subobject);
	OutReadAccess = Specifier.GetAccess().Get(EVerseAccessLevel::Public);
	if (OutReadAccess == EVerseAccessLevel::Scoped)
	{
		for (const FString& ScopePath : Specifier.GetAccessScopes())
		{
			UE::Core::FStrongVersePath StrongPath{FWideStringView(*ScopePath)};
			if (!StrongPath.IsValidHandle())
			{
				// The registry rejects the whole field for a malformed scope, so surface the cause here where the object is known.
				UE_LOGF(LogVersePathInjection, Error, "'%ls' has access scope '%ls' that is not a valid Verse path; the field will not be registered.", *Object->GetPathName(), *ScopePath);
			}
			OutReadScopeAccessPaths.Emplace(MoveTemp(StrongPath));
		}
	}
}

// True when one of the field's editable-derived attributes sets EditorIgnoreAccessSpecifiers := true. Reads the AST rather than
// building the full attribute payload, since this pass runs for every field. Only a literal true counts.
AUTORTFM_DISABLE static bool IsEditorIgnoreAccessSpecifiers(const uLang::CSemanticProgram& SemanticProgram, const uLang::CDataDefinition& DataDefinition)
{
	using namespace uLang;

	const CClass* EditableClass = SemanticProgram._editable.Get();
	if (!EditableClass)
	{
		return false;
	}

	// Absent when the editable in scope predates the field
	const CDataDefinition* IgnoreAccessSpecifiersField = EditableClass->FindFirstDefinitionOfKind<CDataDefinition>(
		SemanticProgram.GetSymbols()->AddChecked("EditorIgnoreAccessSpecifiers"), EMemberOrigin::Original);
	if (!IgnoreAccessSpecifiersField)
	{
		return false;
	}

	for (const CExpressionBase* EditableAttribute : DataDefinition.GetPrototypeDefinition()->GetAttributes().FindAttributeSubclassExprs(EditableClass, SemanticProgram))
	{
		if (!EditableAttribute || EditableAttribute->GetNodeType() != EAstNodeType::Invoke_ArchetypeInstantiation)
		{
			continue;
		}

		for (const TSRef<CExpressionBase>& Argument : static_cast<const CExprArchetypeInstantiation*>(EditableAttribute)->Arguments())
		{
			if (Argument->GetNodeType() != EAstNodeType::Definition)
			{
				continue;
			}
			const CExprDefinition& ArgumentDefinition = static_cast<const CExprDefinition&>(*Argument);
			const CExpressionBase* Element = ArgumentDefinition.Element().Get();
			if (!Element || Element->GetNodeType() != EAstNodeType::Identifier_Data)
			{
				continue;
			}
			// Match the epic_internal field declared on editable itself, not a same-named field on a subclass
			if (&static_cast<const CExprIdentifierData*>(Element)->_DataDefinition != IgnoreAccessSpecifiersField)
			{
				continue;
			}

			const CExpressionBase* Value = ArgumentDefinition.Value().Get();
			if (Value && Value->GetNodeType() == EAstNodeType::Invoke_Type)
			{
				Value = static_cast<const CExprInvokeType*>(Value)->_Argument.Get();
			}
			if (Value
				&& Value->GetNodeType() == EAstNodeType::Literal_Logic
				&& static_cast<const CExprLogic*>(Value)->_Value)
			{
				return true;
			}
		}
	}
	return false;
}

// True when the class, or one of its super classes, declares @ignore_constructor_access_specifier. Walking the chain here bakes the
// inherited answer into every subclass path, so the registry never has to follow ClassSuper at runtime. Digest generation keeps the
// attribute in every variant, so the walk also sees it on a super class that was compiled from its digest.
AUTORTFM_DISABLE static bool HasIgnoreConstructorAccessSpecifier(const uLang::CSemanticProgram& SemanticProgram, const uLang::CClass& ClassDefinition)
{
	const uLang::CClass* AttributeClass = SemanticProgram.FindDefinitionByVersePath<uLang::CClass>("/Verse.org/Native/ignore_constructor_access_specifier");
	if (!AttributeClass)
	{
		return false;
	}
	for (const uLang::CClass* RelatedClass = &ClassDefinition; RelatedClass; RelatedClass = RelatedClass->GetSuperClass())
	{
		if (RelatedClass->GetAttributes().HasAttributeClass(AttributeClass, SemanticProgram))
		{
			return true;
		}
	}
	return false;
}

// True when the field declares @validator_ignore_access_specifiers.
AUTORTFM_DISABLE static bool HasValidatorIgnoreAccessSpecifiers(const uLang::CSemanticProgram& SemanticProgram, const uLang::CDataDefinition& DataDefinition)
{
	const uLang::CClass* AttributeClass = SemanticProgram.FindDefinitionByVersePath<uLang::CClass>("/Verse.org/Native/validator_ignore_access_specifiers");
	return AttributeClass && DataDefinition.GetPrototypeDefinition()->GetAttributes().HasAttributeClass(AttributeClass, SemanticProgram);
}

FVersePathVisitor::FVersePathVisitor(const uLang::TSRef<uLang::CSemanticProgram>& InSemanticProgram,
	TSet<TPair<FString,FString>>& InClassToImportedClassPath, UE::VersePathRegistry::FRegistryBuilder& InRegistryBuilder)
	: SemanticProgram(InSemanticProgram)
	, ClassToImportedClassPath(InClassToImportedClassPath)
	, RegistryBuilder(InRegistryBuilder)
{
}

void FVersePathVisitor::VisitElement(uLang::CAstNode& AstNode)
{
	using namespace uLang;
	const uint32 Hash = GetTypeHash(&AstNode);
	if (VisitedNodes.ContainsByHash(Hash, &AstNode))
	{
		return;
	}
	VisitedNodes.AddByHash(Hash, &AstNode);

	bool bVisitChildren = true;
	const EAstNodeType NodeType = AstNode.GetNodeType();
	switch (NodeType)
	{
		case uLang::EAstNodeType::Definition_Module:
		{
			const uLang::CExprModuleDefinition& ExprModuleDefinition = static_cast<const uLang::CExprModuleDefinition&>(AstNode);
			const CModule* Module = ExprModuleDefinition._SemanticModule->GetModule();
			const bool bIsLocalDefinition = Module->GetImplicitQualifier().IsLocal();
			bVisitChildren = !bIsLocalDefinition && IsDefinitionFromPackage(*VisitedPackage, *Module);
			if (!bIsLocalDefinition)
			{
				ProcessModule(Module);
			}
			break;
		}
		case uLang::EAstNodeType::Definition_Class:
		{
			const uLang::CExprClassDefinition& ExprClassDefinition = static_cast<const uLang::CExprClassDefinition&>(AstNode);
			const CClass& Class = ExprClassDefinition._Class;
			const bool bIsLocalDefinition = Class.GetImplicitQualifier().IsLocal();
			bVisitChildren = !bIsLocalDefinition && IsDefinitionFromPackage(*VisitedPackage, Class);
			if (!bIsLocalDefinition)
			{
				ProcessClass(&Class);
			}
			break;
		}
		case uLang::EAstNodeType::Definition_Data:
		{
			const uLang::CExprDataDefinition& ExprDataDefinition = static_cast<const uLang::CExprDataDefinition&>(AstNode);
			const CDataDefinition* DataDefinition = ExprDataDefinition._DataMember;
			const bool bIsLocalDefinition = DataDefinition->GetImplicitQualifier().IsLocal();
			if (!bIsLocalDefinition)
			{
				ProcessData(DataDefinition);
			}
			// No need to visit data children since they can't have verse paths
			bVisitChildren = false;
			break;
		}
		case uLang::EAstNodeType::Definition_Function:
		{
			const uLang::CExprFunctionDefinition& ExprFunctionDefinition = static_cast<const uLang::CExprFunctionDefinition&>(AstNode);
			const CFunction* Function = ExprFunctionDefinition._Function;
			const bool bIsLocalDefinition = 
				// If it's explicitly `(local:)`-qualified
				(Function->_Qualifier._Type == SQualifier::EType::Local) || 
				// Anything within a function local-scope and which isn't explicitly-qualified is implicitly `(local:)`.
				(Function->_Qualifier._Type == SQualifier::EType::Unknown && Function->_EnclosingScope.GetScopeOfKind(CScope::EKind::Function) != nullptr);

			if (!bIsLocalDefinition)
			{
				// Parametric types are represented as functions so we need to process the underlying type when
				// dealing with those to ensure we record the path for the type other type
				if (const uLang::CExprClassDefinition* SemanticClass = Function->GetBodyClassDefinitionIr())
				{
					const CClass* Def = static_cast<const CClass*>(SemanticClass->_Class.Definition());
					ProcessClass(Def);
				}
				else
				{
					ProcessFunction(Function);
				}
			}

			// No need to visit function children since we handle the only case where they have children we care about above
			bVisitChildren = false;
			break;
		}
		case uLang::EAstNodeType::Definition_TypeAlias:
		{
			const uLang::CExprTypeAliasDefinition& ExprTypeAliasDefinition = static_cast<const uLang::CExprTypeAliasDefinition&>(AstNode);
			const CTypeAlias* TypeAlias = ExprTypeAliasDefinition._TypeAlias;
			const bool bIsLocalDefinition = TypeAlias->GetImplicitQualifier().IsLocal();
			bVisitChildren = !bIsLocalDefinition && IsDefinitionFromPackage(*VisitedPackage, *TypeAlias);
			if (!bIsLocalDefinition)
			{
				ProcessTypeAlias(TypeAlias);
			}
			break;
		}
	}

	if (bVisitChildren)
	{
		AstNode.VisitChildren(*this);
	}
}

UE::Core::FStrongVersePath FVersePathVisitor::ProcessModule(const uLang::CModule* Module)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;
	check(Module);

	UE::Core::FStrongVersePath ScopePath = Module->GetVersePath();
	if (RegistryBuilder.Contains(ScopePath))
	{
		return ScopePath;
	}

	bool bIsAlreadyBeingProcessed = false;
	ModulesBeingProcessed.Add(Module, &bIsAlreadyBeingProcessed);
	if (bIsAlreadyBeingProcessed)
	{
		return ScopePath;
	}
	ON_SCOPE_EXIT
	{
		ModulesBeingProcessed.Remove(Module);
	};

	FRegistryBuilder::FPathDesc PathDesc;
	SetAccessLevel(Module->DerivedAccessLevel(), PathDesc.ReadAccess, PathDesc.ReadScopeAccessPaths);
	PathDesc.Path = MoveTemp(ScopePath);
	PathDesc.Kind = EPathKind::Module;
	PathDesc.ClassSuper.Reset();
	PathDesc.Flags = EFlags::None;

	CScope* EnclosingScope = &Module->_EnclosingScope;
	PathDesc.Parent = UE::Core::FStrongVersePath(GetEnclosingScopePath(EnclosingScope));

	const bool bResult = RegistryBuilder.RegisterPath(PathDesc);
	UE_CLOGF(!bResult, LogVersePathInjection, Warning, "Failed to register verse definition '%s'. This definition will not appear in the registry.", (UTF8CHAR*) Module->GetScopePath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());

	return PathDesc.Path;
}

UE::Core::FStrongVersePath FVersePathVisitor::ProcessClass(const uLang::CClass* Class)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;
	check(Class);

	const bool bIsInterface = Class->IsInterface();
	const CClass* ClassDefinition = Class->_Generalized;
	UE::Core::FStrongVersePath ScopePath = Class->GetVersePath();
	if (RegistryBuilder.Contains(ScopePath) || !IsDefinitionFromPackage(*VisitedPackage, *ClassDefinition))
	{
		return ScopePath;
	}

	::TArray<UE::Core::FStrongVersePath> SuperInterfacePaths;
	for (const CClass* SuperInterface : Class->_SuperInterfaces)
	{
		// A UE type the binding exposed has no Verse accessibility, so the registry records no edge to it.
		if (Verse::ScriptReflection::IsBoundUObjectType(*SuperInterface->Definition()))
		{
			continue;
		}
		// Since verse lets users define types in any order, 
		// we can't be certain if we have seen the type yet
		UE::Core::FStrongVersePath SuperInterfacePath = ProcessClass(SuperInterface);
		UE_CLOGF(!SuperInterfacePath.IsValidHandle(), LogVersePathInjection, Warning, "Class '%s' has invalid interface class path and the interface class will not be registered.", (UTF8CHAR*) ClassDefinition->GetScopePath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());
		SuperInterfacePaths.Emplace(MoveTemp(SuperInterfacePath));
	}

	UE::Core::FStrongVersePath SuperPath;
	if (Class->_Superclass && !Verse::ScriptReflection::IsBoundUObjectType(*Class->_Superclass->Definition()))
	{
		// Since verse lets users define types in any order, 
		// we can't be certain if we have seen the type yet
		SuperPath = ProcessClass(Class->_Superclass);
		UE_CLOGF(!SuperPath.IsValidHandle(), LogVersePathInjection, Warning, "Class '%s' has invalid super class path and the super class will not be registered.", (UTF8CHAR*) ClassDefinition->GetScopePath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());
	}

	FRegistryBuilder::FPathDesc PathDesc;
	SetAccessLevel(ClassDefinition->DerivedAccessLevel(), PathDesc.ReadAccess, PathDesc.ReadScopeAccessPaths);
	if (!bIsInterface)
	{
		SetAccessLevel(ClassDefinition->DerivedConstructorAccessLevel(), PathDesc.ConstructorAccess, PathDesc.ConstructorScopeAccessPaths);
	}
	PathDesc.Path = MoveTemp(ScopePath);
	PathDesc.Kind = bIsInterface ? EPathKind::Interface : EPathKind::Class;
	PathDesc.ClassSuper = UE::Core::FStrongVersePath(SuperPath);
	PathDesc.Interfaces = MoveTemp(SuperInterfacePaths);
	PathDesc.Flags = EFlags::None;
	if (!bIsInterface)
	{
		if (Class->IsAbstract())
		{
			PathDesc.Flags |= EFlags::Abstract;
		}
		if (Class->GetEffectAttributable().HasAttributeClass(SemanticProgram->_finalClass, *SemanticProgram))
		{
			PathDesc.Flags |= EFlags::Final;
		}
		if (HasIgnoreConstructorAccessSpecifier(*SemanticProgram, *ClassDefinition))
		{
			PathDesc.Flags |= EFlags::IgnoreConstructorAccessSpecifier;
		}
	}
	PathDesc.Parent = UE::Core::FStrongVersePath(GetEnclosingDefinitionPath(ClassDefinition));
	check(PathDesc.Parent.IsValidHandle());

	const bool bResult = RegistryBuilder.RegisterPath(PathDesc);
	UE_CLOGF(!bResult, LogVersePathInjection, Warning, "Failed to register verse definition '%s'. This definition will not appear in the registry.", (UTF8CHAR*) ClassDefinition->GetScopePath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());

	// If this class has an import_as attribute enqueue a scan of that import as we likely need to generate verse paths for it
	if (!bIsInterface)
	{
		uLang::TOptional<uLang::CUTF8String> MaybeImportPath = ClassDefinition->GetAttributes().GetAttributeTextValue(SemanticProgram->_import_as_attribute.Get(), *SemanticProgram);
		if (MaybeImportPath)
		{
			// We only care about generated classes since these will likely be prefabs
			if (MaybeImportPath->ToStringView().EndsWith("_C"))
			{
				::TPair<FString, FString> ImportPair{ PathDesc.Path.ToString(), FULangConversionUtils::ULangStrToFString(*MaybeImportPath)};
				const uint32 Hash = GetTypeHash(ImportPair);
				if (!ClassToImportedClassPath.ContainsByHash(Hash, ImportPair))
				{
					ClassToImportedClassPath.AddByHash(Hash, MoveTemp(ImportPair));
				}
			}
		}
	}

	return PathDesc.Path;
}

UE::Core::FStrongVersePath FVersePathVisitor::ProcessFunction(const uLang::CFunction* Function)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;
	check(Function);

	const bool bIsLocalDefinition =
		// If it's explicitly `(local:)`-qualified
		(Function->_Qualifier._Type == SQualifier::EType::Local) ||
		// Anything within a function local-scope and which isn't explicitly-qualified is implicitly `(local:)`.
		(Function->_Qualifier._Type == SQualifier::EType::Unknown && Function->_EnclosingScope.GetScopeOfKind(CScope::EKind::Function) != nullptr);
	if (bIsLocalDefinition)
	{
		return {};
	}

	UE::Core::FStrongVersePath FunctionParent = GetEnclosingDefinitionPath(Function);
	if (!FunctionParent.IsValidHandle())
	{
		return {};
	}

	UE::Core::FStrongVersePath ScopePath = Function->GetVersePath();
	if (RegistryBuilder.Contains(ScopePath) || !IsDefinitionFromPackage(*VisitedPackage, *Function))
	{
		return ScopePath;
	}

	FRegistryBuilder::FPathDesc PathDesc;
	SetAccessLevel(Function->DerivedAccessLevel(), PathDesc.ReadAccess, PathDesc.ReadScopeAccessPaths);
	PathDesc.Path = MoveTemp(ScopePath);
	PathDesc.Kind = EPathKind::Function;
	PathDesc.Flags = EFlags::None;
	PathDesc.ClassSuper.Reset();
	PathDesc.Parent = MoveTemp(FunctionParent);
	check(PathDesc.Parent.IsValidHandle());

	const bool bResult = RegistryBuilder.RegisterPath(PathDesc);
	UE_CLOGF(!bResult, LogVersePathInjection, Warning, "Failed to register verse definition '%s'. This definition will not appear in the registry.", (UTF8CHAR*) Function->GetScopePath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());

	return PathDesc.Path;
}

UE::Core::FStrongVersePath FVersePathVisitor::ProcessData(const uLang::CDataDefinition* DataDefinition)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;
	check(DataDefinition);

	// An <override> sets the value of a field declared elsewhere so skip it as it's not a new definition
	if (DataDefinition->GetOverriddenDefinition())
	{
		return {};
	}

	UE::Core::FStrongVersePath ScopePath = DataDefinition->GetVersePath();
	if (RegistryBuilder.Contains(ScopePath) || !IsDefinitionFromPackage(*VisitedPackage, *DataDefinition))
	{
		return ScopePath;
	}

	FRegistryBuilder::FPathDesc PathDesc;
	PathDesc.Path = MoveTemp(ScopePath);
	PathDesc.Kind = EPathKind::Data;
	PathDesc.Flags = DataDefinition->IsFinal(VisitedPackage->_UploadedAtFNVersion) ? EFlags::Final : EFlags::None;
	PathDesc.ClassSuper.Reset();
	SetAccessLevel(DataDefinition->DerivedAccessLevel(), PathDesc.ReadAccess, PathDesc.ReadScopeAccessPaths);
	if (DataDefinition->IsVar())
	{
		PathDesc.Flags |= EFlags::Var;
		SetAccessLevel(DataDefinition->DerivedVarAccessLevel(), PathDesc.WriteAccess, PathDesc.WriteScopeAccessPaths);
	}
	// One flag for both declarations: a field is either editable or not, and the editor and data validation waive its specifier the
	// same way whichever attribute asked for it
	if (IsEditorIgnoreAccessSpecifiers(*SemanticProgram, *DataDefinition) || HasValidatorIgnoreAccessSpecifiers(*SemanticProgram, *DataDefinition))
	{
		PathDesc.Flags |= EFlags::IgnoreAccessSpecifiers;
	}
	PathDesc.Parent = UE::Core::FStrongVersePath(GetEnclosingDefinitionPath(DataDefinition));
	check(PathDesc.Parent.IsValidHandle());
	
	const bool bResult = RegistryBuilder.RegisterPath(PathDesc);
	UE_CLOGF(!bResult, LogVersePathInjection, Warning, "Failed to register verse definition '%s'. This definition will not appear in the registry.", (UTF8CHAR*) DataDefinition->GetScopePath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());

	return PathDesc.Path;
}

UE::Core::FStrongVersePath FVersePathVisitor::ProcessTypeAlias(const uLang::CTypeAlias* TypeAlias)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;
	check(TypeAlias);

	const CTypeType* TypeType = TypeAlias->GetTypeType();
	const CTypeBase* PositiveType = TypeType->PositiveType();
	const CNormalType& ConcreteType = PositiveType->GetNormalType();
	if (ConcreteType.GetKind() != uLang::ETypeKind::Class)
	{
		return {};
	}

	const CTypeAlias& TypeDefinition = PositiveType->AsAliasType()->GetDefinition();
	UE::Core::FStrongVersePath ScopePath = TypeDefinition.GetVersePath();
	if (RegistryBuilder.Contains(ScopePath) || !IsDefinitionFromPackage(*VisitedPackage, TypeDefinition))
	{
		return ScopePath;
	}

	const uLang::CClass* TargetClass = static_cast<const uLang::CClass*>(&ConcreteType);
	UE::Core::FStrongVersePath TargetPath = ProcessClass(TargetClass);
	UE_CLOGF(!TargetPath.IsValidHandle(), LogVersePathInjection, Warning, "TypeAlias '%s' has invalid class path and the class will not be registered.", (UTF8CHAR*) TypeDefinition.GetPath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());

	FRegistryBuilder::FPathDesc PathDesc;
	SetAccessLevel(TypeDefinition.DerivedAccessLevel(), PathDesc.ReadAccess, PathDesc.ReadScopeAccessPaths);
	PathDesc.Path = MoveTemp(ScopePath);
	PathDesc.Kind = EPathKind::Alias;
	PathDesc.TypeAliasTarget = UE::Core::FStrongVersePath(TargetPath);
	PathDesc.Flags = EFlags::None;
	PathDesc.Parent = UE::Core::FStrongVersePath(GetEnclosingDefinitionPath(TypeAlias));
	check(PathDesc.Parent.IsValidHandle());
	
	const bool bResult = RegistryBuilder.RegisterPath(PathDesc);
	UE_CLOGF(!bResult, LogVersePathInjection, Warning, "Failed to register verse definition '%s'. This definition will not appear in the registry.", (UTF8CHAR*) TypeDefinition.GetPath('/', CScope::EPathMode::PrefixSeparator).AsUTF8());

	return PathDesc.Path;
}

void FVersePathVisitor::ProcessBuiltinDefinitions(const uLang::CLogicalScope& Scope)
{
	using namespace uLang;

	for (const TSRef<CDefinition>& Definition : Scope.GetDefinitions())
	{
		// A builtin module also holds the definitions other packages add to it, and those packages register them
		if (!IsDefinitionFromPackage(*VisitedPackage, *Definition))
		{
			continue;
		}

		switch (Definition->GetKind())
		{
			case CDefinition::EKind::Module:
			{
				const CModule& Module = Definition->AsChecked<CModule>();
				ProcessModule(&Module);
				ProcessBuiltinDefinitions(Module);
				break;
			}
			case CDefinition::EKind::Class:
			{
				const CClass& Class = Definition->AsChecked<CClass>();
				ProcessClass(&Class);
				ProcessBuiltinDefinitions(Class);
				break;
			}
			case CDefinition::EKind::Function:
			{
				ProcessFunction(&Definition->AsChecked<CFunction>());
				break;
			}
			case CDefinition::EKind::Data:
			{
				ProcessData(&Definition->AsChecked<CDataDefinition>());
				break;
			}
			case CDefinition::EKind::TypeAlias:
			{
				ProcessTypeAlias(&Definition->AsChecked<CTypeAlias>());
				break;
			}
			default:
			{
				// VisitElement registers no other kind for a package either
				break;
			}
		}
	}
}

UE::Core::FStrongVersePath FVersePathVisitor::GetEnclosingScopePath(const uLang::CScope* Scope)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;
	auto GetDataScope = [](const CScope* Scope) -> const CLogicalScope*
		{
			for (const CScope* I = Scope; I; I = I->GetParentScope())
			{
				if (I->GetKind() == CScope::EKind::Class || I->GetKind() == CScope::EKind::Module)
				{
					return static_cast<const CLogicalScope*>(I);
				}
				else if (I->GetKind() == CScope::EKind::ModulePart)
				{
					I = static_cast<const CModulePart*>(I)->GetModule();
				}
			}
			return nullptr;
		};

	if (!Scope)
	{
		return {};
	}

	// Data are only defined in classes but we need to skip over snippets if there are any
	const CLogicalScope* EnclosingDefinition = GetDataScope(Scope);
	if (!EnclosingDefinition)
	{
		return {};
	}

	check(EnclosingDefinition->GetKind() == CScope::EKind::Class || EnclosingDefinition->GetKind() == CScope::EKind::Module || EnclosingDefinition->GetKind() == CScope::EKind::ModulePart);
	if (EnclosingDefinition->GetKind() == CScope::EKind::Class)
	{
		return ProcessClass(EnclosingDefinition->AsClass());
	}

	const CModule* Module;
	if (EnclosingDefinition->GetKind() == CScope::EKind::ModulePart)
	{
		const CModulePart* ModulePart = static_cast<const CModulePart*>(EnclosingDefinition->GetModulePart());
		Module = ModulePart->GetModule();
	}
	else
	{
		Module = static_cast<const CModule*>(EnclosingDefinition);
	}
	return ProcessModule(Module);
}

UE::Core::FStrongVersePath FVersePathVisitor::GetEnclosingDefinitionPath(const uLang::CDefinition* Definition)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;
	const CDefinition* EnclosingDefinition = Definition->GetEnclosingDefinition();
	if (EnclosingDefinition)
	{
		switch (EnclosingDefinition->GetKind())
		{
			case CDefinition::EKind::Module:
			{
				const CModule* Scope = static_cast<const CModule*>(EnclosingDefinition);
				return ProcessModule(Scope);
			}
			case CDefinition::EKind::Class:
			{
				return ProcessClass(static_cast<const CClass*>(EnclosingDefinition));
			}
			case CDefinition::EKind::Function:
			{
				// If our enclosing definition is a function then we are a parametric function
				// and for verse paths we skip the function outer. 
				// Use the enclosing definition of the function.
				check(Definition->GetKind() == CDefinition::EKind::Class);
				return GetEnclosingDefinitionPath(EnclosingDefinition);
			}
			default:
			{
				// Missing use case
				checkNoEntry();
			}
		}
	}
	return {};
}

void FVersePathVisitor::SetAccessLevel(const uLang::SAccessLevel& AccessLevel, EVerseAccessLevel& OutAccess, ::TArray<UE::Core::FStrongVersePath>& OutScopeAccessPaths)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;

	switch (AccessLevel._Kind)
	{
		case SAccessLevel::EKind::Public:
			OutAccess = EVerseAccessLevel::Public;
			break;
		case SAccessLevel::EKind::Private:
			OutAccess = EVerseAccessLevel::Private;
			break;
		case SAccessLevel::EKind::Protected:
			OutAccess = EVerseAccessLevel::Protected;
			break;
		case SAccessLevel::EKind::Internal:
			OutAccess = EVerseAccessLevel::Internal;
			break;
		case SAccessLevel::EKind::EpicInternal:
			OutAccess = EVerseAccessLevel::EpicInternal;
			break;
		case SAccessLevel::EKind::Scoped:
		{
			OutAccess = EVerseAccessLevel::Scoped;
			for (const CScope* Scope : AccessLevel._Scopes)
			{
				UE::Core::FStrongVersePath ScopePath = GetEnclosingScopePath(Scope);
				check(ScopePath.IsValidHandle());
				OutScopeAccessPaths.Emplace(MoveTemp(ScopePath));
			}
			break;
		}
	}
}

void FVersePathVisitor::SetPackage(const uLang::CAstPackage* Package)
{
	VisitedPackage = Package;
}

UE::VersePathRegistry::UVersePathRegistryPayload* FVersePathVisitor::RegisterBuiltinPaths(const uLang::TSRef<uLang::CSemanticProgram>& InSemanticProgram)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;

	static UVersePathRegistryPayload* BuiltinsPayload = [&] 
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(RegisterBuiltinPaths);
		const CAstPackage* BuiltInPackage = InSemanticProgram->_BuiltInPackage.Get();
		const CModule* RootModule = BuiltInPackage->_RootModule->GetModule();
	
		FRegistryBuilder Builder{FName(UVersePathRegistryPayload::BuiltinsPackageName)};
		::TSet<::TPair<FString, FString>> ClassToImportedClassPath;
		FVersePathVisitor Visitor(InSemanticProgram, ClassToImportedClassPath, Builder);
		Visitor.SetPackage(BuiltInPackage);
		Visitor.ProcessModule(RootModule);
		Visitor.ProcessBuiltinDefinitions(*RootModule);
	
		// Every cooked payload loads the builtins payload first, so it carries the Epic domains to a cooked runtime
		for (const UE::Core::FStrongVersePath& DomainRoot : GetEpicInternalDomainRoots(*InSemanticProgram))
		{
			Builder.DeclareEpicInternalCapableRoot(DomainRoot);
		}

		FVersePathRegistry::Get().RegisterPackagePaths(Builder);
	
		// A cooked editor has already loaded the builtins package through the first package payload that refers to it
		UPackage* Package = FindPackage(nullptr, UVersePathRegistryPayload::BuiltinsPackageName);
		const bool bCreatedPackage = (Package == nullptr);
		if (bCreatedPackage)
		{
			// Created like a Verse package, as the cooker saves in-memory packages only if they are Verse packages
			Package = CreatePackage(UVersePathRegistryPayload::BuiltinsPackageName);
			Package->SetPackageFlags(PKG_InMemoryOnly | PKG_RuntimeGenerated);
			Package->ClearPackageFlags(PKG_NotExternallyReferenceable);
		}
	
		UVersePathRegistryPayload* LocalBuiltinsPayload = FindObject<UVersePathRegistryPayload>(Package, UVersePathRegistryPayload::PayloadObjectName);
		if (!LocalBuiltinsPayload)
		{
			LocalBuiltinsPayload = NewObject<UVersePathRegistryPayload>(Package, UVersePathRegistryPayload::PayloadObjectName, RF_Public | RF_Standalone);
			LocalBuiltinsPayload->SetBuilder(Builder);
		}
#if WITH_EDITORONLY_DATA
		// An incremental cook keys a Verse package on its saved hash, which for a compiled package is its fingerprint (see
		// SetPackageSavedHashFromFingerprint). The builtins have no fingerprint and only change with the compiler, so hash what
		// the payload serializes and the registry format version, or the package would never be recooked.
		if (bCreatedPackage)
		{
			::TArray<uint8> SerializedBuiltins;
			FMemoryWriter Writer(SerializedBuiltins);
			Builder.Serialize(Writer);
			const int32 PathRegistryVersion = FVersePathRegistrySerializationVersion::LatestVersion;
			FBlake3 Hasher;
			Hasher.Update(SerializedBuiltins.GetData(), SerializedBuiltins.Num());
			Hasher.Update(&PathRegistryVersion, sizeof(PathRegistryVersion));
			Package->SetSavedHash(FIoHash(Hasher.Finalize()));
		}
#endif
		// Every package payload compiled later refers to it, so it lives as long as the process
		LocalBuiltinsPayload->AddToRoot();
	
		if (bCreatedPackage && IsRunningCookOnTheFly())
		{
			OnVersePackageCompiledDelegate.Broadcast(Package);
		}
		return LocalBuiltinsPayload;
	}();
	return BuiltinsPayload;
}

void FVersePathInjection::Empty()
{
	PackageNameToClassPathPairs.Empty();
	PackageRegistryBuilders.Empty();

	// Drop any verse path registry payloads registered
	UE::VersePathRegistry::FVersePathRegistry::Get().ClearCompilationPayloads();
}

bool FVersePathInjection::PopulatePrefabRegistry(UE::VersePathRegistry::FRegistryBuilder& OutPrefabRegistryBuilder)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;

	::TSet<::TPair<FString, FString>>* ClassToImportedClassPath = PackageNameToClassPathPairs.Find(OutPrefabRegistryBuilder.GetPackageName());
	if (!ClassToImportedClassPath || ClassToImportedClassPath->IsEmpty())
	{
		return false;
	}

	for (const ::TPair<FString, FString>& Pair : *ClassToImportedClassPath)
	{
		const FString& ClassScopePath = Pair.Key;
		const FString& ImportedClassPath = Pair.Value;

		// Imported paths should have been loaded by Solaris by this point so we assert if not as it means
		// this code needs updating. We don't want to silently issue loads if something changes in the future
		// as ideally we aren't loading all imported content during compilation in the first place.
		UStruct* Struct = FindObject<UStruct>(nullptr, ImportedClassPath);
		if (!Struct)
		{
			UE_LOGF(LogVersePathInjection, Warning, "Expected imported class '%ls' to be loaded during VPR population, but FindObject returned null. Skipping.", *ImportedClassPath);
			continue;
		}

		UClass* AsClass = Cast<UClass>(Struct);
		if (!AsClass)
		{
			continue;
		}
		if (ClassScopePath != AsClass->GetVersePath().ToString())
		{
			UE_LOGF(LogVersePathInjection, Warning, "VersePath mismatch for '%ls': expected '%ls', got '%ls'. Skipping.", *ImportedClassPath, *ClassScopePath, *AsClass->GetVersePath().ToString());
			continue;
		}

		FProperty* OwnedEntitiesProperty = AsClass->FindPropertyByName(FName("OwnedEntities"));
		FProperty* ComponentsProperty = AsClass->FindPropertyByName(FName("Components"));
		if (!OwnedEntitiesProperty || !ComponentsProperty)
		{
			// This class isn't a prefab so skip it before registering
			continue;
		}

		TUtf8StringBuilder<256> VersePathBuilder;
		VersePathBuilder.Appendf("%ls", *ClassScopePath);
		int32 BasePathLen = VersePathBuilder.Len();

		const UObject* CDO = AsClass->GetDefaultObject(false);
		checkf(CDO, TEXT("We expect Class Default Objects for Prefabs to have already been created before we register paths for them."));
		if (FArrayProperty* OwnedEntitiesArray = CastField<FArrayProperty>(OwnedEntitiesProperty))
		{
			FObjectProperty* InnerProperty = CastFieldChecked<FObjectProperty>(OwnedEntitiesArray->Inner);
			FScriptArrayHelper ArrayHelper(OwnedEntitiesArray, OwnedEntitiesArray->ContainerPtrToValuePtr<void>(CDO));
			const int32 ArrayNum = ArrayHelper.Num();
			for (int32 Index = 0; Index < ArrayNum; ++Index)
			{
				UObject* Entity = InnerProperty->GetObjectPropertyValue(ArrayHelper.GetRawPtr(Index));
				if (IsInheritedPrefabSubobject(Entity, CDO))
				{
					continue;
				}
				VersePathBuilder.RemoveSuffix(VersePathBuilder.Len() - BasePathLen);
				// Entities defined in Blueprint-based Prefabs can have grammar non-conforming names so we generate them here
				VersePathBuilder.Appendf("/%ls", *FVersePathRegistry::GenerateEntityNameForBlueprintPrefab(Entity));

				FRegistryBuilder::FPathDesc EntityFieldDesc;
				EntityFieldDesc.Path = UE::Core::FStrongVersePath(VersePathBuilder.ToView());
				checkf(EntityFieldDesc.Path, TEXT("Prefab entity field '%hs' is not a valid verse path"), VersePathBuilder.ToString());
				EntityFieldDesc.Parent = UE::Core::FStrongVersePath(ClassScopePath);
				EntityFieldDesc.Kind = EPathKind::Data;
				GetSubobjectMemberAccess(Entity, EntityFieldDesc.ReadAccess, EntityFieldDesc.ReadScopeAccessPaths);
				// We do not allow prefab fields to be stripped
				EntityFieldDesc.Flags = EFlags::Preserve;
				OutPrefabRegistryBuilder.RegisterPath(EntityFieldDesc);
			}
		}

		if (FArrayProperty* ComponentsArray = CastField<FArrayProperty>(ComponentsProperty))
		{
			FObjectProperty* InnerProperty = CastFieldChecked<FObjectProperty>(ComponentsArray->Inner);
			FScriptArrayHelper ArrayHelper(ComponentsArray, ComponentsArray->ContainerPtrToValuePtr<void>(CDO));
			const int32 ArrayNum = ArrayHelper.Num();
			for (int32 Index = 0; Index < ArrayNum; ++Index)
			{
				UObject* Component = InnerProperty->GetObjectPropertyValue(ArrayHelper.GetRawPtr(Index));
				if (IsInheritedPrefabSubobject(Component, CDO))
				{
					continue;
				}
				VersePathBuilder.RemoveSuffix(VersePathBuilder.Len() - BasePathLen);
				// Components defined in Blueprint-based Prefabs can have grammar non-conforming names so we generate them here
				VersePathBuilder.Appendf("/%ls", *FVersePathRegistry::GenerateComponentNameForBlueprintPrefab(Component->GetClass()));

				FRegistryBuilder::FPathDesc ComponentFieldDesc;
				ComponentFieldDesc.Path = UE::Core::FStrongVersePath(VersePathBuilder.ToView());
				checkf(ComponentFieldDesc.Path, TEXT("Prefab component field '%hs' is not a valid verse path"), VersePathBuilder.ToString());
				ComponentFieldDesc.Parent = UE::Core::FStrongVersePath(ClassScopePath);
				ComponentFieldDesc.Kind = EPathKind::Data;
				GetSubobjectMemberAccess(Component, ComponentFieldDesc.ReadAccess, ComponentFieldDesc.ReadScopeAccessPaths);
				// We do not allow prefab fields to be stripped
				ComponentFieldDesc.Flags = EFlags::Preserve;
				OutPrefabRegistryBuilder.RegisterPath(ComponentFieldDesc);
			}
		}
	}
	return true;
}

bool FVersePathInjection::Ingest(const uLang::TSRef<uLang::CSemanticProgram>& SemanticProgram, const uLang::SProgramContext& ProgramContext, const uLang::SBuildContext& BuildContext)
{
	using namespace UE::VersePathRegistry;
	using namespace uLang;

	if (!GEnableVersePathRegistryPopulation)
	{
		return /*bHaltCompilation*/false;
	}

	FVersePathRegistry& Registry = FVersePathRegistry::Get();
	for (const UE::Core::FStrongVersePath& DomainRoot : GetEpicInternalDomainRoots(*SemanticProgram))
	{
		Registry.DeclareEpicInternalCapableRoot(DomainRoot);
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FVersePathInjection::Ingest);

	// InternalUser packages grant epic_internal access under their verse path, regardless of package role. A plugin's packages
	// share its Verse path, but only its code package's scope says whether the plugin is InternalUser, since its assets package
	// is InternalUser even in a PublicUser plugin. The two packages can be in different compilation units, so the roots are
	// collected before any builder.
	::TSet<UE::Core::FStrongVersePath> CapableRoots;
	for (const CAstCompilationUnit* CompilationUnit : SemanticProgram->_AstProject->OrderedCompilationUnits())
	{
		for (const CAstPackage* Package : CompilationUnit->Packages())
		{
			if (!Package->_VersePath.IsEmpty()
				&& Verse::FPackageName::PackageRequiresInternalAPI(
					Package->_Name.AsCString(), static_cast<EVersePackageScope>(Package->_VerseScope))
				&& !(Package->_Role == uLang::ConstraintPackageRole))
			{
				const UE::Core::FStrongVersePath CapableRoot(FULangConversionUtils::ULangStrToFUtf8StringView(Package->_VersePath));
				CapableRoots.Add(CapableRoot);
				// Declared here as well as on the payloads below, since Ingest builds no payload for a package it doesn't compile
				// from source, and such a package's loaded payload can predate the roots.
				Registry.DeclareEpicInternalCapableRoot(CapableRoot);
			}
		}
	}

	UVersePathRegistryPayload* BuiltinsPayload = FVersePathVisitor::RegisterBuiltinPaths(SemanticProgram);
	for (const CAstCompilationUnit* CompilationUnit : SemanticProgram->_AstProject->OrderedCompilationUnits())
	{
		for (const CAstPackage* Package : CompilationUnit->Packages())
		{
			// With fingerprints we only rebuild based on package granularity, so capture registry information per source package
			// so that we may update a package's path tree with what actually changed.
			const bool bIsSourcePackage = Package->_Role == uLang::EPackageRole::Source;
			if (!bIsSourcePackage && !GVersePathRegistryIngestExternalPackages)
			{
				continue;
			}

			const FUtf8StringView VersePackageName = FULangConversionUtils::ULangStrToFUtf8StringView(Package->_Name);
			FName PackagePath(Verse::Names::GetUPackagePath(VersePackageName));
			FRegistryBuilder RegistryBuilder(PackagePath);
			// A cooked runtime never compiles Verse, so the payload of every package at a capable root carries it. That includes
			// the assets package of an InternalUser plugin without Verse definitions, whose code package has no payload.
			if (!Package->_VersePath.IsEmpty())
			{
				const UE::Core::FStrongVersePath PackageVersePath(FULangConversionUtils::ULangStrToFUtf8StringView(Package->_VersePath));
				if (CapableRoots.Contains(PackageVersePath))
				{
					RegistryBuilder.DeclareEpicInternalCapableRoot(PackageVersePath);
				}
			}

			::TSet<::TPair<FString, FString>> ClassToImportedClassPath;
			FVersePathVisitor Visitor(SemanticProgram, ClassToImportedClassPath, RegistryBuilder);
			Visitor.SetPackage(Package);

			// The root module, the module for the mount point, comes from the package's Verse path rather than the code walked below,
			// so register it here; otherwise a package with nothing defined has no path for its root module.
			if (Package->_RootModule)
			{
				Visitor.ProcessModule(Package->_RootModule->GetModule());
			}

			Package->VisitChildren(Visitor);

			if (RegistryBuilder.Num())
			{
				if (ClassToImportedClassPath.Num())
				{
					PackageNameToClassPathPairs.Add(RegistryBuilder.GetPackageName(), MoveTemp(ClassToImportedClassPath));
				}

				// Create the payload object now with a transient outer so VM backends can store references to it on procedures/functions. 
				// When cooking, FSolarisIde::UpdateVersePathRegistry re-outers this payload into the package's Verse UPackage 
				// and makes it saveable so it serializes with the cooked package. 
				UVersePathRegistryPayload* Payload = NewObject<UVersePathRegistryPayload>(GetTransientPackage());
				Payload->SetBuilder(RegistryBuilder);
				Payload->SetBuiltinsPayload(BuiltinsPayload);
				Registry.RegisterCompilationPayload(RegistryBuilder.GetPackageName(), Payload);

				PackageRegistryBuilders.Add(MoveTemp(RegistryBuilder));
			}
		}
	}

	return /*bHaltCompilation*/false;
}
