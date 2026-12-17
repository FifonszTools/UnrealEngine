// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM

#include "SolarisClassGenerator.h"

#include "AutoRTFM/Defines.h"
#include "Misc/VersePath.h"
#include "Verse/VersePathRegistry.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseClassFlags.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseFunction.h"
#include "VerseVM/VVMVerseStruct.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Interface.h"
#include "UObject/PropertyOptional.h"
#include "PropertyReference.h"
#include "SolarisUtilLibrary.h"
#include "UObject/VerseStringProperty.h"
#include "VerseUObjectGenerator.h"
#include "VerseUObjectGenerator.inl"
#include "SolarisRuntime.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "SolBuildDiagnostic.h" // for FSolDiagnosticLocus
#include "ULangUEUtils.h" // for FULangConversionUtils::FStringToULangStr()
#include "uLang/Common/Algo/AnyOf.h"
#include "uLang/Common/Algo/Cases.h"
#include "uLang/Semantics/AccessLevel.h"
#include "uLang/Semantics/AccessibilityScope.h"
#include "uLang/Semantics/MemberOrigin.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "BPVerseInteropBindingRules.h"
#include "BPVerseInteropPlans.h"
#include "ValkyrieMetaData.h"
#include "VerseScriptReflection.h"
#include "uLang/Semantics/TypeAlias.h"
#include "uLang/Semantics/TypeVariable.h"
#include "uLang/SourceProject/UploadedAtFNVersion.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMTypeInitOrValidate.h"
#include "VerseVM/VVMVerse.h"
#include "VersePropertyGenerator.h"
#include "VerseCustomAttributes.h"
#include "VerseSemanticTypeQuery.h"
#include "VVMULangUtils.h"
#include "VVMULangNames.h"
#include "Misc/Paths.h"

/* FSolClassGenerator
 *****************************************************************************/

const FName FSolClassGenerator::ContextSelfName("_Self");

namespace
{

UScriptStruct* MakeDummyStruct()
{
	UVerseStruct* Result = NewObject<UVerseStruct>(GetTransientPackage(), TEXT("_DUMMY_VSTRUCT___"));
	Result->VerseClassFlags |= VCLASS_InternalCodegen;
	Result->Bind();
	Result->StaticLink(/*bRelinkExistingProperties =*/true);
	return Result;
}

// Helper function to get the VersePath from a CAstNode* of a class/module/interface definition
AUTORTFM_DISABLE FString GetPackageRelativeVersePathFromDefinition(const uLang::CAstNode* DefinitionAstNode)
{
	if (DefinitionAstNode)
	{
		const uLang::CScope* Scope = nullptr;
		if (DefinitionAstNode->GetNodeType() == uLang::EAstNodeType::Definition_Class)
		{
			const uLang::CExprClassDefinition& ClassDefinition = static_cast<const uLang::CExprClassDefinition&>(*DefinitionAstNode->AsExpression());
			Scope = &ClassDefinition._Class.GetParametricTypeScope();
		}
		else if (DefinitionAstNode->GetNodeType() == uLang::EAstNodeType::Definition_Module)
		{
			const uLang::CExprModuleDefinition& ModuleDefinition = static_cast<const uLang::CExprModuleDefinition&>(*DefinitionAstNode->AsExpression());
			Scope = ModuleDefinition._SemanticModule;
		}

		if (Scope)
		{
			return FULangConversionUtils::ULangStrToFString(Scope->GetScopePath('/', uLang::CScope::EPathMode::PackageRelative));
		}
	}
	return {};
}

AUTORTFM_DISABLE FString ValidateNativeModule(const FName& DefinitionName, const uLang::CExpressionBase* LocusExpr, const uLang::TSRef<uLang::CDiagnostics>& OutDiagnostics)
{
	FString NativeModuleName;

	const Verse::Vst::Package* PackageNode = nullptr;
	if (const Verse::Vst::Node* VstNode = LocusExpr->GetMappedVstNode())
	{
		PackageNode = VstNode->GetParentOfType<Verse::Vst::Package>();
		if (PackageNode && PackageNode->GetVniDestDir())
		{
			// Verse VNI packages in UE are guaranteed to be named "<mount_point>/<cpp_module_name>"
			NativeModuleName = FPaths::GetBaseFilename(FULangConversionUtils::ULangStrToFString(PackageNode->GetName()));
		}
	}

	FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(LocusExpr);
	if (NativeModuleName.IsEmpty())
	{
		uLang::CUTF8StringView PackageName = (PackageNode != nullptr) ? PackageNode->GetName() : "";
		OutDiagnostics->AppendGlitch(
			{
				uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("`%s` is declared `native` but its package `%.*s` does not specify VNI settings.",
					TCHAR_TO_ANSI(*DefinitionName.ToString()), PackageName.ByteLen(), PackageName.Data())
			},
			{ LocusExpr }
		);
	}
	// Try to catch typos which would normally cause runtime issues.
	else if (!FModuleManager::Get().ModuleExists(*NativeModuleName))
	{
		OutDiagnostics->AppendGlitch(
			{
				uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("`%s` is declared `native` but the specified C++ module `%s` does not exist -- did you make a typo?",
					TCHAR_TO_ANSI(*DefinitionName.ToString()), TCHAR_TO_ANSI(*NativeModuleName))
			},
			{ LocusExpr }
		);
	}
	return NativeModuleName;
}

AUTORTFM_DISABLE EVerseEffectSet MakeEffectSet(const uLang::SEffectSet& EffectSet)
{
	return
		(EffectSet[uLang::EEffect::suspends] ? EVerseEffectSet::Suspends : EVerseEffectSet::None) |
		(EffectSet[uLang::EEffect::decides] ? EVerseEffectSet::Decides : EVerseEffectSet::None) |
		(EffectSet[uLang::EEffect::diverges] ? EVerseEffectSet::Diverges : EVerseEffectSet::None) |
		(EffectSet[uLang::EEffect::reads] ? EVerseEffectSet::Reads : EVerseEffectSet::None) |
		(EffectSet[uLang::EEffect::writes] ? EVerseEffectSet::Writes : EVerseEffectSet::None) |
		(EffectSet[uLang::EEffect::allocates] ? EVerseEffectSet::Allocates : EVerseEffectSet::None) |
		(EffectSet[uLang::EEffect::no_rollback] ? EVerseEffectSet::NoRollback : EVerseEffectSet::None);
}

}

// Helper structure to simplify adding properties
struct AUTORTFM_DISABLE FSolPropertyGenerator
{
	FSolPropertyGenerator(const FSolClassGenerator* InClassGenerator, UStruct* InOuter, const uLang::CAstNode* InAstNode)
		: ClassGenerator(InClassGenerator)
		, Outer(InOuter)
		, AstNode(InAstNode)
		, PropertyListBuilder(&InOuter->ChildProperties)
	{
		PropertyListBuilder.MoveToEnd(); // just in case we are working with an existing instance
	}

	FSolPropertyGenerator(const FSolClassGenerator* InClassGenerator, const FSolarisScopeBindingData* InBindingData, const uLang::CDefinition* InDefinition)
		: ClassGenerator(InClassGenerator)
		, Outer(InBindingData->UEObject)
		, AstNode(InBindingData->DefinitionAstNode)
		, PropertyListBuilder(&InBindingData->UEObject->ChildProperties)
		, BindingData(InBindingData)
		, Definition(InDefinition)
	{
		PropertyListBuilder.MoveToEnd(); // just in case we are working with an existing instance
	}

	FProperty* Add(const uLang::CUTF8String& ParamName, const uLang::CTypeBase* Type, EPropertyFlags PropertyFlags, const uLang::CAstNode* LocalAstNode = nullptr)
	{
		return AddCanonicalized(ParamName, ParamName, &uLang::SemanticTypeUtils::Canonicalize(*Type), PropertyFlags, false, LocalAstNode);
	}

	FProperty* Add(const uLang::CUTF8String& ParamName, const uLang::CUTF8String& CrcParamName, const uLang::CTypeBase* Type, EPropertyFlags PropertyFlags, bool bIsNativeRepresentation, const uLang::CAstNode* LocalAstNode = nullptr)
	{
		return AddCanonicalized(ParamName, CrcParamName, &uLang::SemanticTypeUtils::Canonicalize(*Type), PropertyFlags, bIsNativeRepresentation, LocalAstNode);
	}

	FProperty* AddCanonicalized(const uLang::CUTF8String& ParamName, const uLang::CTypeBase* CanonicalizedType, EPropertyFlags PropertyFlags, bool bIsNativeRepresentation, const uLang::CAstNode* LocalAstNode = nullptr)
	{
		return AddCanonicalized(ParamName, ParamName, CanonicalizedType, PropertyFlags, bIsNativeRepresentation, LocalAstNode);
	}

	FProperty* AddCanonicalized(const uLang::CUTF8String& ParamName, const uLang::CUTF8String& CrcParamName, const uLang::CTypeBase* CanonicalizedType, EPropertyFlags PropertyFlags, bool bIsNativeRepresentation, const uLang::CAstNode* LocalAstNode = nullptr)
	{
		const uLang::CAstNode* MyAstNode = LocalAstNode ? LocalAstNode : AstNode;

		switch (BindingData != nullptr ? BindingData->ImportType : ESolarisImportType::Verse)
		{
		case ESolarisImportType::Verse:
			return Add(ClassGenerator->GeneratePropertyFromType(
				ParamName,
				CrcParamName,
				CanonicalizedType,
				PropertyFlags,
				Outer,
				MyAstNode));

		case ESolarisImportType::UHT:
		{
			FName MangledName = Verse::Names::VersePropToUEFName(ClassGenerator->GetDiagnostics(), MyAstNode, ParamName, CrcParamName);
			FProperty* Property = BindingData->UEObject->FindPropertyByName(MangledName);

			if (Property == nullptr)
			{
				ClassGenerator->GetDiagnostics()->AppendGlitch(
					{ uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("The native type: `%s` does not contain the required property `%s`", Definition->AsNameCString(), ParamName.AsCString()) },
					{ MyAstNode });
				return nullptr;
			}

			Verse::FPropertyGenerator Generator(ClassGenerator, &ClassGenerator->GetBuildParams(), MyAstNode);
			if (!Generator.ValidateProperty(FName(ParamName.AsCString()), CanonicalizedType, Property, bIsNativeRepresentation))
			{
				ClassGenerator->GetDiagnostics()->AppendGlitch(
					{ uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("The native type: `%s` does not have the required property type for the property `%s`", Definition->AsNameCString(), ParamName.AsCString()) },
					{ MyAstNode });
				return nullptr;
			}
			return Property;
		}

		case ESolarisImportType::Script:
			ClassGenerator->GetDiagnostics()->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The imported type: `%s(%s)` contains the property `%s` which isn't allowed", Definition->AsNameCString(),
						FULangConversionUtils::FStringToULangStr(BindingData->ImportName).AsCString(), ParamName.AsCString()) },
				{ MyAstNode });
			return nullptr;

		default:
			check(false);
			return nullptr;
		}
	}

	template <typename T>
	T* Add(T* NewProperty)
	{
		PropertyListBuilder.AppendNoTerminate(*NewProperty);
		return NewProperty;
	}

private:
	const FSolClassGenerator* ClassGenerator;
	FFieldVariant Outer;
	const uLang::CAstNode* AstNode;
	FField::FLinkedListBuilder PropertyListBuilder;
	const FSolarisScopeBindingData* BindingData = nullptr;
	const uLang::CDefinition* Definition = nullptr;
};

FSolClassGenerator::FSolClassGenerator(
	const uLang::TSRef<uLang::CSemanticProgram>& InProgram, 
	const TSharedPtr<FSolarisRuntime>& InRuntime, 
	const uLang::SBuildParams& InBuildParams,
	const uLang::TSRef<uLang::CDiagnostics>& OutDiagnostics, 
	Verse::FUObjectGenerator& OutUObjectGenerator)
	: DummyStruct(MakeDummyStruct())
	, SemanticProgram(InProgram)
	, TargetRuntime(InRuntime)
	, BuildParams(InBuildParams)
	, Diagnostics(OutDiagnostics)
	, UObjectGenerator(OutUObjectGenerator)
{
	ScopeBindingDatas.Reserve(2048);
}

void FSolClassGenerator::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(DummyStruct);
}

namespace SolarisClassGeneratorInternal
{
	struct TypeAliasRecord
	{
		UPackage* SourcePackage = nullptr;
		const uLang::CTypeAlias* SourceAlias = nullptr;
		const uLang::CClass* TargetClass = nullptr;
	};
}

TOptional<TArray<const uLang::CScope*>> FSolClassGenerator::GenerateUClassesForCompilationUnit(const uLang::CAstCompilationUnit* CompilationUnit, const uint32_t PackageRevision)
{
	TGuardValue<bool> IsExternalGuard(bCurrentCompilationUnitIsExternal, CompilationUnit->GetRole() == uLang::EPackageRole::External);
	TGuardValue<bool> AllowNativeGuard(bCurrentCompilationUnitAllowsNative, CompilationUnit->IsAllowNative());
	bCurrentPackageCreated = false;

	TArray<const uLang::CClass*> ClassesProcessed;
	TArray<const uLang::CClass*> InterfacesProcessed;
	TArray<const uLang::CModulePart*> ModulesProcessed;
	TArray<SolarisClassGeneratorInternal::TypeAliasRecord> TypeAliasesProcessed;
	ClassesProcessed.Reserve(2048);
	InterfacesProcessed.Reserve(2048);
	ModulesProcessed.Reserve(2048);
	TypeAliasesProcessed.Reserve(2048);

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Pass 1 - Instantiate (incomplete) UClass objects
	uLang::EIterateResult IterateResult = SemanticProgram->IterateRecurseLogicalScopes([this, CompilationUnit, PackageRevision, &ClassesProcessed, &InterfacesProcessed, &ModulesProcessed, &TypeAliasesProcessed]
		(const uLang::CLogicalScope& LogicalScope)
		{
			if (LogicalScope.GetKind() == uLang::CScope::EKind::Class)
			{
				const uLang::CClass* SemanticClass = LogicalScope.AsClass();
				if (SemanticClass != SemanticClass->_Generalized)
				{
					return uLang::EVisitResult::SkipChildren;
				}
				if (SemanticClass->GetCompilationUnit() != CompilationUnit
					|| SemanticClass->IsBuiltIn()
					|| uLang::SemanticTypeUtils::IsAttributeType(SemanticClass))
				{
					return uLang::EVisitResult::SkipChildren;
				}

				if (SemanticClass->GetRevision() != PackageRevision)
				{
					const EEnsure ProcessedClass = SemanticClass->IsStruct() 
						? FindOrCreateType<UVerseStruct, uLang::CClass>(SemanticClass) 
						: FindOrCreateType<UVerseClass, uLang::CClass>(SemanticClass);
					if (ProcessedClass == EEnsure::Failure)
					{
						return uLang::EVisitResult::Stop;
					}
					if (ProcessedClass == EEnsure::Processed)
					{
						if (SemanticClass->IsInterface())
						{
							InterfacesProcessed.Add(SemanticClass);
						}
						else
						{
							ClassesProcessed.Add(SemanticClass);
						}
					}
				}
			}
			else if (LogicalScope.GetKind() == uLang::CScope::EKind::Module)
			{
				const uLang::CModule* SemanticModule = static_cast<const uLang::CModule*>(&LogicalScope);

				// Do not process modules that are not in the desired package
				if (!SemanticModule->HasParts()
					|| SemanticModule->IsBuiltIn())
				{
					// Note: We keep going even if the package if not ours as modules from different packages may share the same parent module
					return uLang::EVisitResult::Continue;
				}

				if (SemanticModule->GetRevision() != PackageRevision)
				{
					// We loop over the packages individually here because we generate a module UClass per package that the module is used in
					for (const uLang::CAstPackage* Package : CompilationUnit->Packages())
					{
						// Does this module have a part that belongs to the current compilation unit?
						const uLang::CModulePart* ModulePart = SemanticModule->GetParts().FindByPredicate([Package](const uLang::CModulePart* Part) { return Part->GetPackage() == Package; });

						if (!ModulePart)
						{
							continue; // Continue package loop
						}

						BindDelegateOperations(SemanticModule, Package);
						if (ShouldGenerateUClassForModule(SemanticModule, Package))
						{
							const EEnsure ProcessedModule = FindOrCreateType<UVerseClass, uLang::CModulePart>(ModulePart);

							if (ProcessedModule == EEnsure::Failure)
							{
								return uLang::EVisitResult::Stop;
							}
							if (ProcessedModule == EEnsure::Processed)
							{
								ModulesProcessed.Add(ModulePart);
							}
						}

						// Catalogue verse asset redirectors.
						if (Package->_bEnableAssetRedirectorReflection)
						{
							for (const uLang::CTypeAlias* TypeAlias : ModulePart->AsLogicalScopeNullable()->GetDefinitionsOfKind<uLang::CTypeAlias>())
							{
								if (const uLang::CTypeBase* ToType = TypeAlias->GetType())
								{
									const uLang::CNormalType& ConcreteType = ToType->GetNormalType();

									if (ConcreteType.GetKind() == uLang::ETypeKind::Class)
									{
										if (const uLang::CClass* TargetClass = static_cast<const uLang::CClass*>(&ConcreteType))
										{
											SolarisClassGeneratorInternal::TypeAliasRecord Record;
											Record.SourcePackage = FindOrCreateUPackage(Package);
											Record.SourceAlias = TypeAlias;
											Record.TargetClass = TargetClass;
											TypeAliasesProcessed.Add(Record);
										}
									}
								}
							}
						}
					}
				}
			}
			else if (LogicalScope.GetKind() == uLang::CScope::EKind::Enumeration)
			{
				const uLang::CEnumeration* Enumeration = static_cast<const uLang::CEnumeration*>(&LogicalScope);
				if (Enumeration->IsBuiltIn()
					|| Enumeration->_EnclosingScope.GetCompilationUnit() != CompilationUnit)
				{
					return uLang::EVisitResult::Continue;
				}

				const EEnsure ProcessedEnum = FindOrCreateType<UVerseEnum, uLang::CEnumeration>(Enumeration);
				if (ProcessedEnum == EEnsure::Failure)
				{
					return uLang::EVisitResult::Stop;
				}
			}

			return uLang::EVisitResult::Continue;
		});

	// Did any errors occur?
	if (IterateResult == uLang::EIterateResult::Stopped)
	{
		// Yes, bail
		return TOptional<TArray<const uLang::CScope*>>();
	}

	// Look up the generic task class, if it exists.
	GenericTaskClass = SemanticProgram->GetTaskClass();
	if (GenericTaskClass)
	{
		GenericTaskClassBinding = FindBindingDataForScope(GenericTaskClass);
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Pass 2 - Populate all type members 
	// NOTE: It's required that this occurs prior to the LinkClassHierarchy() 
	//       loop, as this can determine if a class should be natively bound or not.

	// Pass 2a - Populate interfaces first, flag methods with default implementations.
	// NOTE: This needs to happen before class methods are populated, as they
	//       generate methods for interface implementations they inherit
	for (const uLang::CClass* SemanticInterface : InterfacesProcessed)
	{
		if (!PopulateInterfaceMembers(SemanticInterface, PackageRevision))
		{
			Diagnostics->AppendGlitch(
				{
					uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("PopulateInterfaceMembers(SemanticInterface %s) failed.", SemanticInterface->AsNameCString()).AsCString()
				},
				{ SemanticInterface->GetAstNode() }
			);
			return TOptional<TArray<const uLang::CScope*>>();
		}
	}

	// Pass 2b - Populate class members
	for (const uLang::CClass* SemanticClass : ClassesProcessed)
	{
		if (!PopulateClassMembers(SemanticClass, PackageRevision))
		{
			Diagnostics->AppendGlitch(
				{
					uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("PopulateClassMembers(SemanticClass %s) failed.", SemanticClass->AsNameCString()).AsCString()
				},
				{ SemanticClass->GetAstNode() }
			);
			return TOptional<TArray<const uLang::CScope*>>();
		}
	}

	// Pass 2c - Populate module members
	for (const uLang::CModulePart* SemanticModule : ModulesProcessed)
	{
		if (!PopulateModuleMembers(SemanticModule, PackageRevision))
		{
			Diagnostics->AppendGlitch(
				{
					uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("PopulateModuleMembers(SemanticModule %s) failed.", SemanticModule->ScopeAsDefinition()->AsNameCString()).AsCString()
				},
				{ SemanticModule->GetAstNode() }
			);
			return TOptional<TArray<const uLang::CScope*>>();
		}
	}

	if (!bCurrentCompilationUnitIsExternal)
	{
		// Pass 2d - Second pass over scopes that can have data members to
		// hook up initialization expressions. Needs to be in a separate pass
		// because data members can be overridden and we need to be able
		// to drill down to the base scope to find the FProperty

		// There are no "real" data properties in interfaces, but we need to keep track of accessor functions or it will fail if the interface is read from a digest.
		for (const uLang::CClass* SemanticInterface : InterfacesProcessed)
		{
			if (!PopulateInterfaceDataMemberInitializers(SemanticInterface))
			{
				Diagnostics->AppendGlitch(
					{
						uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("PopulateInterfaceDataMemberInitializers(SemanticInterface %s) failed.", SemanticInterface->AsNameCString()).AsCString()
					},
					{ SemanticInterface->GetAstNode() }
				);
				return TOptional<TArray<const uLang::CScope*>>();
			}
		}

		for (const uLang::CClass* SemanticClass : ClassesProcessed)
		{
			if (!PopulateClassDataMemberInitializers(SemanticClass))
			{
				Diagnostics->AppendGlitch(
					{
						uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("PopulateClassDataMemberInitializers(SemanticClass %s) failed.", SemanticClass->AsNameCString()).AsCString()
					},
					{ SemanticClass->GetAstNode() }
				);
				return TOptional<TArray<const uLang::CScope*>>();
			}
		}

		for (const uLang::CModulePart* SemanticModule : ModulesProcessed)
		{
			if (!PopulateDataMemberInitializers(SemanticModule))
			{
				Diagnostics->AppendGlitch(
					{
						uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("PopulateDataMemberInitializers(SemanticModule %s) failed.", SemanticModule->ScopeAsDefinition()->AsNameCString()).AsCString()
					},
					{ SemanticModule->GetAstNode() }
				);
				return TOptional<TArray<const uLang::CScope*>>();
			}
		}

		// Pass 2f - For every asset redirector, find the target class generated in Pass 1, and register this redirector with the object generator.
		for (const SolarisClassGeneratorInternal::TypeAliasRecord& Record : TypeAliasesProcessed)
		{
			if (FSolarisScopeBindingData* ScopeBindingData = FindBindingDataForScope(Record.TargetClass))
			{
				if (UVerseClass* TargetVerseClass = Cast<UVerseClass>(ScopeBindingData->UEObject))
				{
					GetUObjectGenerator().AddAssetRedirector(Record.SourcePackage, Record.SourceAlias, Record.TargetClass, TargetVerseClass);
				}
			}
		}

		//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
		// Pass 3 - Set class supers, & set-up linker dependency graph
		// Handy shortcut, may be nullptr if no coroutines are being used
		for (const uLang::CClass* SemanticClass : ClassesProcessed)
		{
			if (!SemanticClass->IsStruct())
			{
				LinkClassHierarchy(SemanticClass);
			}
		}
		for (const uLang::CClass* SemanticInterface : InterfacesProcessed)
		{
			LinkInterfaceHierarchy(SemanticInterface);
		}
		for (const uLang::CModulePart* SemanticModule : ModulesProcessed)
		{
			FSolarisScopeBindingData* ScopeBindingData = FindBindingDataForScope(SemanticModule);
			ULANG_ASSERTF(ScopeBindingData, "Missing expected module data!");
		}
		for (TPair<FFunctionBindingKey, FSolarisFunctionBindingData>& FunctionBindingDataPair : FunctionBindingDatas)
		{
			if (FunctionBindingDataPair.Key.Get<1>()->GetCompilationUnit() == CompilationUnit)
			{
				LinkFunction(FunctionBindingDataPair.Value);
			}
		}

		if (!ValidateUniqueScopeFNames(ClassesProcessed, InterfacesProcessed, ModulesProcessed))
		{
			return TOptional<TArray<const uLang::CScope*>>();
		}
	}

	TArray<const uLang::CScope*> ScopesProcessed;
	ScopesProcessed.Reserve(ClassesProcessed.Num() + InterfacesProcessed.Num() + ModulesProcessed.Num());
	ScopesProcessed.Append(ClassesProcessed);
	ScopesProcessed.Append(InterfacesProcessed);
	ScopesProcessed.Append(ModulesProcessed);
	return ScopesProcessed;
}

UFunction* FSolClassGenerator::MakeSignatureFunction(UPackage* Package, const uLang::CAstNode* LocusExpr) const
{
	FPackageInfo& PackageInfo = PackageInfoMap.FindOrAdd(Package);
	if (!PackageInfo.SignatureFunctionOuter)
	{
		FSolarisScopeBindingDataSimple BindingData;
		BindingData.DefinitionAstNode = LocusExpr;
		UVerseClass* SignatureFunctionOuter = nullptr;
		FindOrCreateType(&BindingData, (void*)nullptr, Package, TEXT("$SolarisSignatureFunctionOuter"), SignatureFunctionOuter);
		checkf(SignatureFunctionOuter, TEXT("Failed to create SolarisSignatureFunctionOuter for %s!"), *Package->GetName());
		SignatureFunctionOuter->SolClassFlags |= VCLASS_InternalCodegen;
		UClass* ParentClass = UObject::StaticClass();
		PackageInfo.SignatureFunctionOuter = SignatureFunctionOuter;
		PackageInfo.SignatureFunctionOuter->SetSuperStruct(ParentClass);
		PackageInfo.SignatureFunctionOuter->PropertyLink = ParentClass->PropertyLink;
		PackageInfo.SignatureFunctionOuter->ClassConfigName = ParentClass->ClassConfigName;
		PackageInfo.SignatureFunctionOuter->ClassFlags
			|= CLASS_Abstract      // Prevents the class from being instantiated.
			|  CLASS_Hidden        // Prevents the class from showing up in the editor (e.g. when choosing a base class for a new blueprint)
			|  CLASS_HideDropDown; // Not sure how this is different from CLASS_Hidden, but it can't hurt.
	}
	UVerseFunction* NewFunction = NewObject<UVerseFunction>(PackageInfo.SignatureFunctionOuter, NAME_None, RF_Public);
	ULANG_ASSERTF(NewFunction->GetOwnerClass()->GetClass()->IsChildOf<UVerseClass>(), "Only UVerseClass types should contain UFunctions from Verse code.");

	// Store a reference to the payload so the package's paths are unregistered when this function is collected
	if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(NewFunction->GetOutermost()->GetFName()))
	{
		// Signature functions are synthetic delegate signatures with no addressable Verse path
		NewFunction->SetVersePathRegistryPayloadAndPath(Payload, {});
	}

	NewFunction->FunctionFlags |= FUNC_Delegate;
	return NewFunction;
}

FProperty* FSolClassGenerator::GeneratePropertyFromType(
	const uLang::CUTF8String& Name,
	const uLang::CUTF8String& CrcName,
	const uLang::CTypeBase* Type,
	EPropertyFlags PropertyFlags,
	FFieldVariant Outer,
	const uLang::CAstNode* LocusExpr) const
{
	return Verse::FPropertyGenerator(this, &BuildParams, LocusExpr).GenerateProperty(Name, CrcName, Type, PropertyFlags, Outer);
}

FProperty* FSolClassGenerator::GeneratePropertyFromType(
	const FName& Name,
	const uLang::CTypeBase* Type,
	EPropertyFlags PropertyFlags,
	FFieldVariant Outer,
	const uLang::CAstNode* LocusExpr) const
{
	return Verse::FPropertyGenerator(this, &BuildParams, LocusExpr).GenerateProperty(Name, Type, PropertyFlags, Outer);
}

template<typename UEType>
bool FSolClassGenerator::ImportAsResolve(
	FSolarisScopeBindingDataBase<UEType>& BindingData,
	const uLang::CDefinition* Definition,
	const uLang::CScope* Scope,
	const uLang::CScope* ParametricScope)
{
	// Determine if this class is a runtime linker import.
	// @HACK: SOL-972, We need full proper support for compile-time evaluation of attribute types
	Verse::uLangUtils::TImportAs<UEType> ImportAs(Diagnostics, SemanticProgram, Definition, Scope, ParametricScope);
	switch (ImportAs.Results)
	{
	case Verse::uLangUtils::EImportAsResults::NA:
		BindingData.ImportType = ESolarisImportType::Verse;
		return true;
	case Verse::uLangUtils::EImportAsResults::Failure:
		return false;
	case Verse::uLangUtils::EImportAsResults::ScriptSuccess:
	case Verse::uLangUtils::EImportAsResults::UHTSuccess:
		BindingData.UEObject = ImportAs.Type;
		BindingData.ImportType = ImportAs.Results == Verse::uLangUtils::EImportAsResults::ScriptSuccess ? ESolarisImportType::Script : ESolarisImportType::UHT;
		BindingData.ImportName = ImportAs.ImportPath;
		return true;
	case Verse::uLangUtils::EImportAsResults::ScriptDelay:
		if constexpr (!std::is_same_v<UEType, UEnum>)
		{
			BindingData.UEObject = UObject::StaticClass();
			BindingData.ImportType = ESolarisImportType::Script;
			BindingData.ImportName = ImportAs.ImportPath;
			BindingData.DelayedImportAsIndex = GetUObjectGenerator().AddImportAsTask(ImportAs.ImportPath, Verse::MakeDiagnosticLocus(Definition->GetIrNode()));
			return true;
		}
		if constexpr (std::is_same_v<UEType, UEnum>)
		{
			ULANG_ERRORF("Unexpected import results");
			return false;
		}

	default:
		ULANG_ERRORF("Unexpected import results");
		return false;
	}
}

// Wrapper class to implement the logging for the FInitOrValidate types
template<typename UEType>
struct FSolarisInitOrValidate : Verse::FInitOrValidatorSelector<UEType>::Validator
{
	template<typename UEBaseType>
	FSolarisInitOrValidate(const uLang::TSRef<uLang::CDiagnostics>& InDiagnostics, const FSolarisScopeBindingDataBase<UEBaseType>* InBindingData)
		: Verse::FInitOrValidatorSelector<UEType>::Validator(CastChecked<UEType>(InBindingData->UEObject), InBindingData->ImportType == ESolarisImportType::UHT)
		, Diagnostics(InDiagnostics)
		, AstNode(InBindingData->DefinitionAstNode)
	{
	}

	virtual void LogError(const FString& text) const override
	{
		Diagnostics->AppendGlitch(
			{
				uLang::EDiagnostic::ErrAssembler_Internal,
				FULangConversionUtils::FStringToULangStr(text)
			},
			{ AstNode }
		);
	}

protected:
	const uLang::TSRef<uLang::CDiagnostics>& Diagnostics;
	const uLang::CAstNode* AstNode;
};

FSolarisScopeBindingData& FSolClassGenerator::CreateBindingData(const uLang::CModulePart* SemanticModule)
{
	return ScopeBindingDatas.Emplace(SemanticModule);
}

FSolarisScopeBindingData& FSolClassGenerator::CreateBindingData(const uLang::CClass* SemanticType)
{
	return ScopeBindingDatas.Emplace(SemanticType);
}

FSolarisEnumerationBindingData& FSolClassGenerator::CreateBindingData(const uLang::CEnumeration* SemanticEnum)
{
	return EnumBindingDatas.Emplace(SemanticEnum);
}

template<typename ULangSemanticType>
void FSolClassGenerator::Prepare(const Verse::FInitOrValidateUVerseEnum& InitOrValidate, const ULangSemanticType* SemanticType, const uLang::CAstNode* AstNode)
{
	using FQuery = Verse::FVerseSemanticTypeQuery<ULangSemanticType>;
	UVerseEnum* VerseEnum = InitOrValidate.GetUVerseEnum();

	if constexpr (FQuery::bIsEnum)
	{
		InitOrValidate.SetValue(VerseEnum->CppType, VerseEnum->GetName(), TEXT("CppType"));
		InitOrValidate.SetValue(VerseEnum->QualifiedName, FULangConversionUtils::ULangStrToFUtf8String(uLang::GetQualifiedNameString(*SemanticType)), TEXT("QualifiedName"));

		TArray<TPair<FName, int64>> NameValuePairs;
		NameValuePairs.Reserve(SemanticType->GetDefinitions().Num());
		for (const uLang::CEnumerator* Enumerator : SemanticType->template GetDefinitionsOfKind<uLang::CEnumerator>())
		{
			NameValuePairs.Add(TPair<FName, int64>(
				*FString::Printf(TEXT("%s::%s"), *VerseEnum->CppType, *FULangConversionUtils::ULangStrToFString(Enumerator->AsNameStringView())),
				Enumerator->_IntValue));
		}

		InitOrValidate.SetEnums(NameValuePairs, UEnum::ECppForm::EnumClass, UEnum::EUnderlyingType::uint8);
	}
}

template<typename ULangSemanticType>
void FSolClassGenerator::Prepare(const Verse::FInitOrValidateUVerseStruct& InitOrValidate, const ULangSemanticType* SemanticType, const uLang::CAstNode* AstNode)
{
	using FQuery = Verse::FVerseSemanticTypeQuery<ULangSemanticType>;
	UVerseStruct* VerseStruct = InitOrValidate.GetUVerseStruct();

	// NOTE: We don't setup the super, nor its data-members (yet).  This is because their type could be a something that wasn't generated yet.
	FString GuidName = VerseStruct->GetName();
	if constexpr (FQuery::bIsTuple)
	{
		// Tuples were once named without module paths. Keeping that name in the Guid lets tagged data saved under it still load.
		GuidName = FULangConversionUtils::ULangStrToFString(Verse::Private::GenerateValidFNameStringFromType(SemanticType));
	}
	InitOrValidate.SetValue(VerseStruct->Guid, FGuid(FCrc::Strihash_DEPRECATED(*GuidName), GetTypeHash(VerseStruct->GetPackage()->GetName()), 0, 0), TEXT("Guid"));

#if WITH_EDITOR
	InitOrValidate.SetMetaData(true, TEXT("IsBlueprintBase"), TEXT("false"));
#endif

	InitOrValidate.ForceVerseClassFlags(VCLASS_Parametric, FQuery::IsParametric(SemanticType));
	InitOrValidate.ForceVerseClassFlags(VCLASS_PersonaConstructible, FQuery::IsPersonaConstructible(SemanticType));

	if constexpr (FQuery::bIsClass)
	{
		InitOrValidate.ForceValue(VerseStruct->ConstructorEffects, MakeEffectSet(SemanticType->_ConstructorEffects));
		InitOrValidate.SetValue(VerseStruct->QualifiedName, FULangConversionUtils::ULangStrToFUtf8String(uLang::GetQualifiedNameString(*SemanticType->Definition())), TEXT("QualifiedName"));

#if WITH_EDITOR
		const FString UnmangledClassName = FULangConversionUtils::ULangStrToFString(SemanticType->GetParametricTypeScope().GetScopeName().AsString());
		InitOrValidate.SetMetaData(true, TEXT("DisplayName"), *UnmangledClassName);
#endif
	}

	if constexpr (FQuery::bIsTuple)
	{
		// At this time, tuples are ALWAYS generated by Verse compilation and do not have a UHT counterpart
		check(InitOrValidate.IsInitializing());

		VerseStruct->VerseClassFlags |= VCLASS_Tuple;
		VerseStruct->VerseClassFlags |= VCLASS_InternalCodegen;

		// Populate with element members - Elem0, Elem1, ... ElemN
		FSolPropertyGenerator PropertyGenerator(this, VerseStruct, AstNode);
		int32_t ElemIdx = 0;
		for (const uLang::CTypeBase* CanonicalElementType : SemanticType->GetElements())
		{
			// Append property to end of list so order is correct
			uLang::CUTF8String PropertyName = uLang::CUTF8String("Elem%i", ElemIdx);
			FProperty* GeneratedProperty = PropertyGenerator.AddCanonicalized(PropertyName, CanonicalElementType, CPF_None, false);
			check(GeneratedProperty);
			ElemIdx++;
		}

		if (!VerseStruct->ChildProperties)
		{
			// Add a dummy local to work around empty/0-byte structs causing
			// problems in the BPVM.
			VerseStruct->ChildProperties = new FByteProperty(VerseStruct, UVerseClass::StructPaddingDummyName);
		}
	}
}

template<typename ULangSemanticType>
void FSolClassGenerator::Prepare(const Verse::FInitOrValidateUVerseClass& InitOrValidate, const ULangSemanticType* SemanticType, const uLang::CAstNode* AstNode)
{
	using FQuery = Verse::FVerseSemanticTypeQuery<ULangSemanticType>;
	UVerseClass* VerseClass = InitOrValidate.GetUVerseClass();

	// NOTE: This method is also invoked for the "on the fly" classes generated to support functions.  
	//		 In these cases SemanticType will be null and FQuery::bIsVoid will be true. 
	// NOTE: We don't setup the super, nor its data-members (yet).  This is because their type could be a something that wasn't generated yet.
	// This function corresponds to UhtNamespaceParser::ParseVModule and they should be kept in sync

	// Preserve Verse identity of this class or module
	InitOrValidate.SetValue(VerseClass->PackageRelativeVersePath, GetPackageRelativeVersePathFromDefinition(AstNode), TEXT("PackageRelativeVersePath"));

	InitOrValidate.SetValue(VerseClass->ClassWithin, UObject::StaticClass(), TEXT("ClassWithin"));
	InitOrValidate.SetClassFlags(CLASS_EditInlineNew, true, TEXT("EditInlineNew"));
	InitOrValidate.SetClassFlags(CLASS_HasInstancedReference, true, TEXT("HasInstancedReference"));
	InitOrValidate.SetClassFlagsNoValidate(CLASS_CompiledFromBlueprint, true);
#if WITH_EDITOR
	InitOrValidate.SetMetaData(true, TEXT("IsBlueprintBase"), TEXT("false"));
#endif

	// Note that this flag differs from 'CLASS_HasInstancedReference' which is used by engine code to indicate the
	// class may contain a reference to an instanced (owned) subobject, which is always true for Verse class types.
	InitOrValidate.ForceVerseClassFlags(VCLASS_HasInstancedSemantics, Verse::uLangUtils::ShouldUseInstancedReferenceSemantics(BuildParams));

	// The dialect of the class's package travels with the class: the runtime keys per-actor content scopes and the engine
	// entry thunk on it (VerseBPVerseDialect.h), and a loaded class carries it like a generated one. A class generated for
	// a function rather than for a definition (the void query, the one case without a SemanticType) takes the program's
	// dialect; no such class is entered by the engine.
	const uLang::CAstPackage* DialectPackage = nullptr;
	if constexpr (FQuery::bIsClass || FQuery::bIsModule || FQuery::bIsEnum)
	{
		DialectPackage = SemanticType->GetPackage();
	}
	const uLang::EVerseDialect Dialect = DialectPackage ? DialectPackage->_Dialect : SemanticProgram->_Dialect;
	InitOrValidate.ForceVerseClassFlags(VCLASS_BPVerseDialect, Dialect == uLang::EVerseDialect::BPVerse);

	if constexpr (FQuery::bIsClass || FQuery::bIsModule)
	{
		auto* Definition = SemanticType->ScopeAsDefinition();
		const bool bIsPublicScope = uLang::IsPublicScope(SemanticType->GetPackage()->_VerseScope);
		const bool bIsUniversal = GetAccessibilityScope(*Definition).IsUniversal();
		const bool bIsEpicInternal = GetAccessibilityScope(*Definition).IsEpicInternal();

		if (FQuery::IsInterfaceKind(SemanticType) || FQuery::bIsModule)
		{
			// The interface/module classes aren't instantiated, so just use UObject as its parent class.
			UClass* ParentClass = FQuery::IsInterfaceKind(SemanticType) ? UInterface::StaticClass() : UObject::StaticClass();
			InitOrValidate.SetSuperStruct(ParentClass); // Also sets property link
			InitOrValidate.SetValue(VerseClass->ClassConfigName, ParentClass->ClassConfigName, TEXT("ClassConfigName"));
		}

		InitOrValidate.SetClassFlags(CLASS_Interface, FQuery::IsInterfaceKind(SemanticType), TEXT("Interface"));
		InitOrValidate.SetClassFlags(CLASS_Abstract, FQuery::IsAbstract(SemanticType), TEXT("Abstract"));
		InitOrValidate.SetVerseClassFlags(VCLASS_Module, FQuery::bIsModule, TEXT("Module"));

		// Hide module classes from the editor
		InitOrValidate.SetClassFlags(CLASS_Hidden, FQuery::bIsModule, TEXT("Hidden"));

		// For now, we set this verse class flags from the compilation results and not UHT
		InitOrValidate.ForceVerseClassFlags(VCLASS_Concrete, FQuery::IsConcrete(SemanticType));
		InitOrValidate.ForceVerseClassFlags(VCLASS_Castable, FQuery::IsCastable(SemanticType));
		InitOrValidate.ForceVerseClassFlags(VCLASS_FinalSuper, FQuery::HasFinalSuperAttribute(SemanticType));
		InitOrValidate.ForceVerseClassFlags(VCLASS_UniversallyAccessible, bIsUniversal && bIsPublicScope);
		InitOrValidate.ForceVerseClassFlags(VCLASS_EpicInternal, bIsEpicInternal || !bIsPublicScope);
		InitOrValidate.ForceVerseClassFlags(VCLASS_Persistable, FQuery::IsPersistable(SemanticType));
		InitOrValidate.ForceVerseClassFlags(VCLASS_Parametric, FQuery::IsParametric(SemanticType));
		InitOrValidate.ForceVerseClassFlags(VCLASS_PersonaConstructible, FQuery::IsPersonaConstructible(SemanticType));
		InitOrValidate.ForceVerseClassFlags(VCLASS_HasVar, FQuery::HasVars(SemanticType));
		InitOrValidate.ForceVerseClassFlags(VCLASS_Deprecated, Definition->IsDeprecated());

		if constexpr (FQuery::bIsClass)
		{
			InitOrValidate.ForceVerseClassFlags(VCLASS_OverridesSceneEventOnReceive, Verse::uLangUtils::DoesClassOverrideSceneEventOnReceive(*SemanticType));
			InitOrValidate.ForceVerseClassFlags(VCLASS_SceneEventOnReceiveClientRunnable, Verse::uLangUtils::IsSceneEventOnReceiveClientRunnable(*SemanticType));
			InitOrValidate.ForceVerseClassFlags(VCLASS_PredictsCompatible, SemanticType->IsPredictsCompatible());
			const bool bIsConstructorEpicInternal = GetConstructorAccessibilityScope(*SemanticType).IsEpicInternal();
			InitOrValidate.ForceVerseClassFlags(VCLASS_EpicInternalConstructor, bIsConstructorEpicInternal || !bIsPublicScope);
			InitOrValidate.ForceValue(VerseClass->ConstructorEffects, MakeEffectSet(SemanticType->_ConstructorEffects));

#if WITH_EDITOR
			// Splitting the development status from the engine as it is not as clean as expected. We seem to be using Experimental classes in UEFN.
			const UValkyrieMetaData* ValkyrieMetaData = GetDefault<UValkyrieMetaData>();
			InitOrValidate.SetMetaData(Definition->IsExperimental(), ValkyrieMetaData->DevelopmentStatusKey, *ValkyrieMetaData->DevelopmentStatusValue_Experimental);
			InitOrValidate.SetMetaData(Definition->IsDeprecated(), ValkyrieMetaData->DeprecationStatusKey, *ValkyrieMetaData->DeprecationStatusValue_Deprecated);

			const FString UnmangledClassName = FULangConversionUtils::ULangStrToFString(SemanticType->GetParametricTypeScope().GetScopeName().AsString());
			InitOrValidate.SetMetaData(true, TEXT("DisplayName"), *UnmangledClassName);
#endif // WITH_EDITOR
		}

		FName PackageVersePath = NAME_None;
		if (const uLang::CAstPackage* Package = SemanticType->GetPackage())
		{
			// We mangle the FName so that it remains case sensitive
			FString FPath = FULangConversionUtils::ULangStrToFString(Package->_VersePath);
			PackageVersePath = FName(Verse::Names::Private::MangleCasedName(FPath, FPath));
		}
		InitOrValidate.SetValue(VerseClass->MangledPackageVersePath, PackageVersePath, TEXT("MangledPackageVersePath"));

		// Store reference to VersePathPayload so that we may tie the payload lifetime to this object, as well as lookup this object's registry data at runtime
		if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(VerseClass->GetOutermost()->GetFName()))
		{
			VerseClass->SetVersePathRegistryPayloadAndPath(Payload, Definition->GetVersePath());
		}
	}
}

template<typename UEType, typename BindingDataType, typename ULangSemanticType>
FSolClassGenerator::EEnsure FSolClassGenerator::CommonPrepare(BindingDataType* BindingData, const ULangSemanticType* SemanticType, UEType* VerseType)
{
	using FQuery = Verse::FVerseSemanticTypeQuery<ULangSemanticType>;
	check(BindingData != nullptr); // type can be null when void
	check(VerseType != nullptr);

	// The only combination of settings is if we are building an external module and trying to prepare a UHT type.
	// Oh, and we also should never prepare a UE script type.
	check(BindingData->ImportType != ESolarisImportType::Script);
	check(BindingData->ImportType != ESolarisImportType::UHT || !bCurrentCompilationUnitIsExternal);

	// Initialize or validate things that aren't external
	if (!bCurrentCompilationUnitIsExternal)
	{
		FSolarisInitOrValidate<UEType> InitOrValidate(Diagnostics, BindingData);
		Prepare(InitOrValidate, SemanticType, BindingData->DefinitionAstNode);
	}

	if constexpr (FQuery::bIsClass || FQuery::bIsModule || FQuery::bIsEnum)
	{
		// Create/find the class's CDO and instance init functions for verse and UHT verse classes
		if (BindingData->ImportType == ESolarisImportType::Verse ||
			BindingData->ImportType == ESolarisImportType::UHT)
		{
			// We need to also filter on UEType since bIsClass will catch both classes and structs.  
			// bIsClass represents that the semantic type is a class.
			if constexpr (FQuery::bIsClass && std::is_same_v<UVerseClass, UEType>)
			{
				if (!SemanticType->IsInterface())
				{
					if (!FindOrCreateInitFunctionForCDO(BindingData) ||
						!FindOrCreateBlockFunctionForInstance(BindingData) ||
						!FindOrCreateInitFunctionForInstance(BindingData))
					{
						return EEnsure::Failure;
					}
				}
			}
			if constexpr (FQuery::bIsModule)
			{
				if (!FindOrCreateInitFunctionForCDO(BindingData))
				{
					return EEnsure::Failure;
				}
			}
		}

		// Process custom attributes for anything that isn't external
		if (!bCurrentCompilationUnitIsExternal && BindingData->ImportType == ESolarisImportType::Verse)
		{
			// Add the custom attributes only if we are creating
			GetUObjectGenerator().AddCustomAttributes(VerseType, VerseType, Verse::CustomAttributes::Collect(SemanticProgram, FQuery::GetDefinition(SemanticType), VerseType));

			// Check for native
			if (const uLang::CExpressionBase* Expr = FQuery::GetNativeExpression(SemanticProgram, SemanticType))
			{
				ValidateNativeModule(VerseType->GetFName(), Expr, Diagnostics);
				BindingData->bIsNativeBound = true;
				VerseType->SetNativeBound();
			}
		}

		// For UHT, verify that the type description matches what we expect
		if (BindingData->ImportType == ESolarisImportType::UHT)
		{
			const FVniTypeDesc* TypeDesc = VerseType->GetNativeTypeDesc();
			if (ensure(TypeDesc != nullptr))
			{
				FTopLevelAssetPath AssetPath(VerseType);
				check(AssetPath.GetPackageName() == FName(TypeDesc->UEPackageName, FNAME_Find));
				check(AssetPath.GetAssetName() == FName(TypeDesc->UEName, FNAME_Find));
				const uLang::CAstPackage* Package = SemanticType->GetPackage();
				if (ensure(Package != nullptr))
				{
					const FString VersePackageName{ *Package->_Name };
					const FString VerseModulePath{ *Package->_VersePath };
					const FString VerseScopeName{ *SemanticType->GetParametricTypeScope().GetScopeName().AsString() };
					FSolarisInitOrValidate<UEType> InitOrValidate(Diagnostics, BindingData);
					InitOrValidate.CheckValueMismatch(TypeDesc->VersePackageName, VersePackageName, TEXT("NativeTypeDesc"), TEXT("VersePackageName"));
					InitOrValidate.CheckValueMismatch(TypeDesc->VerseModulePath, VerseModulePath, TEXT("NativeTypeDesc"), TEXT("VerseModulePath"));
					InitOrValidate.CheckValueMismatch(TypeDesc->VerseScopeName, VerseScopeName, TEXT("NativeTypeDesc"), TEXT("VerseScopeName"));
				}
			}
		}

		// Add redirector for created and UHT types (we always do this???)
		GetUObjectGenerator().AddName(VerseType->GetPackage(), FQuery::GetRedirectFlags(SemanticType), VerseType->GetName(), FQuery::GetScope(SemanticType)->GetScopeName().AsCString());
	}

	return EEnsure::Processed;
}

template<typename UEType, typename BindingDataType, typename ULangSemanticType>
FSolClassGenerator::EEnsure FSolClassGenerator::FindOrCreateType(BindingDataType* BindingData, const ULangSemanticType* SemanticType, UPackage* Package, const TCHAR* Name, UEType*& OutType) const
{
	using FQuery = Verse::FVerseSemanticTypeQuery<ULangSemanticType>;

	EEnsure Results = EEnsure::Processed;
	OutType = GetUObjectGenerator().FindOrCreateUObject<UEType>(*BindingData, Package, Name, FQuery::WhatAmI(SemanticType),
		[this, BindingData, SemanticType, &Results](UEType* NewType) {
			FSolClassGenerator* TempThis = const_cast<FSolClassGenerator*>(this);
			Results = TempThis->CommonPrepare(BindingData, SemanticType, NewType);
		});

	// This code makes sure that the OutType and Results are in sync.  Can only have an type pointer if successful and visa versa.
	if (OutType == nullptr)
	{
		Results = EEnsure::Failure;
	}
	else if (Results != EEnsure::Processed)
	{
		OutType = nullptr;
	}
	return Results;
}

template<typename UEType, typename ULangSemanticType>
FSolClassGenerator::EEnsure FSolClassGenerator::FindOrCreateType(const ULangSemanticType* SemanticType)
{
	using FQuery = Verse::FVerseSemanticTypeQuery<ULangSemanticType>;

	// Generate the name of the asset
	const uLang::CAstNode* AstNode = FQuery::GetAstNode(SemanticType);
	const FString AssetName = FQuery::GetAssetName(SemanticType, bCurrentCompilationUnitAllowsNative);
	check(AssetName.Len() > 0);
	if (AssetName.Len() >= NAME_SIZE)
	{
		AppendLinkerGlitch(FQuery::GetDefinition(SemanticType)->AsNameCString(), FQuery::WhatAmI(SemanticType), AstNode);
		return EEnsure::Failure;
	}

	// Get the binding data
	auto& BindingData = CreateBindingData(SemanticType);
	BindingData.DefinitionAstNode = AstNode;

	// Check to see if this is an import
	if constexpr (FQuery::bIsClass || FQuery::bIsEnum || FQuery::bIsModule)
	{
		if (UObject* Reflected = Verse::ScriptReflection::FindReflectedObject(*FQuery::GetDefinition(SemanticType)))
		{
			// Materialized from reflection at name lookup (VerseScriptReflection.cpp): the UE object is known, there is no
			// `@import_as` attribute to resolve.
			BindingData.UEObject = CastChecked<std::remove_pointer_t<decltype(BindingData.UEObject)>>(Reflected);
			BindingData.ImportType = ESolarisImportType::Script;
			BindingData.ImportName = Reflected->GetPathName();
			BindingData.bIsReflected = true;
		}
		else if (!ImportAsResolve(BindingData, FQuery::GetDefinition(SemanticType), SemanticType, FQuery::GetScope(SemanticType)))
		{
			return EEnsure::Failure;
		}
	}

	switch (BindingData.ImportType)
	{
	case ESolarisImportType::Script:
		return EEnsure::Processed;

	case ESolarisImportType::UHT:
		if (!bCurrentCompilationUnitIsExternal)
		{
			if constexpr (!FQuery::bIsEnum)
			{
				GetUObjectGenerator().ResetUHTType(BindingData.UEObject);
			}
			GetUObjectGenerator().AddUHTType(BindingData.UEObject);

			// Currently disable due to the number of errors
			return CommonPrepare(&BindingData, SemanticType, CastChecked<UEType>(BindingData.UEObject));
		}
		return EEnsure::Processed;

	case ESolarisImportType::Verse:
	{
		// Create package for the class
		UPackage* Package = FindOrCreateUPackage(SemanticType->GetPackage());
		if (!Package)
		{
			return EEnsure::Failure;
		}

		UEType* OutType = nullptr;
		EEnsure Results = FindOrCreateType(&BindingData, SemanticType, Package, *AssetName, OutType);

		// Prepare types that are external only.  Internal to this compilation unit would have been prepared inside of FindOrCreateType
		if (Results == EEnsure::Processed && bCurrentCompilationUnitIsExternal)
		{
			Results = CommonPrepare(&BindingData, SemanticType, OutType);
		}
		return Results;
	}

	default:
		check(false);
		return EEnsure::Failure;
	}
}

const FSolarisScopeBindingData* FSolClassGenerator::FindBindingDataForScope(const uLang::CScope* Scope) const
{
	if (!Scope)
	{
		return nullptr;
	}

	// If this is a snippet, we want to look up its parent instead (a module part)
	if (Scope->GetKind() == uLang::CScope::EKind::Snippet)
	{
		Scope = Scope->GetParentScope();
		ULANG_ENSUREF(Scope->GetKind() == uLang::CScope::EKind::ModulePart, "In this context, the parent of the snippet must be a module part.");
	}

	if (Scope->GetKind() == uLang::CScope::EKind::ModulePart)
	{
		if (const FSolarisScopeBindingData* BindingData = ScopeBindingDatas.Find(Scope))
		{
			return BindingData;
		}

		// handle edge case observed in FORT-722788: ScopeBindingDatas only contains the first
		// ModulePart that's in the same package, but a given definition could be parented
		// to any part
		const uLang::CModule* Module = static_cast<const uLang::CModulePart*>(Scope)->GetModule();
		for (const uLang::CModulePart* Part : Module->GetParts())
		{
			if (Part == Scope || Part->GetPackage() != Scope->GetPackage())
			{
				continue;
			}
			if (const FSolarisScopeBindingData* BindingData = ScopeBindingDatas.Find(Part))
			{
				return BindingData;
			}
		}
	}

	return ScopeBindingDatas.Find(Scope);
}

FSolarisScopeBindingDataSimple* FSolClassGenerator::FindBindingDataForTuple(UPackage* Package, const uLang::CTupleType* SemanticTupleType) const
{
	check(!bCurrentCompilationUnitIsExternal);

	// Find or create a binding data for this tuple in this package.
	FPackageInfo& PackageInfo = PackageInfoMap.FindOrAdd(Package);
	const uLang::CTupleType& CanonicalTupleType = uLang::SemanticTypeUtils::Canonicalize(*SemanticTupleType);

	// First we try looking up the tuple by canonical tuple type.
	FSolarisTupleBindingData& TuplePtrBindingData = PackageInfo.TuplePtrBindingDatas.FindOrAdd(&CanonicalTupleType);
	if (TuplePtrBindingData.BindingData)
	{
		return TuplePtrBindingData.BindingData;
	}

	// If not found, we try to lookup by name.  We want to avoid doing the UObject find/create code only once for simplicity
	const uLang::CUTF8String TupleName = Verse::Private::GenerateQualifiedFNameStringFromType(&CanonicalTupleType);
	const FString Name = FULangConversionUtils::ULangStrToFString(TupleName);

	// If we are enforcing UE case insensitive names
	if (VerseFN::UploadedAtFNVersion::EnforceUECaseInsensitiveNames(BuildParams._UploadedAtFNVersion))
	{
		TUniquePtr<FSolarisScopeBindingDataSimple>& BindingDataPtr = PackageInfo.TupleNameBindingDatas.FindOrAdd(Name);
		if (BindingDataPtr)
		{
			TuplePtrBindingData.BindingData = BindingDataPtr.Get();
			return TuplePtrBindingData.BindingData;
		}

		// There was nothing in the name lookup, so we will need to create a tuple
		BindingDataPtr = MakeUnique<FSolarisScopeBindingDataSimple>();
		TuplePtrBindingData.BindingData = BindingDataPtr.Get();
	}
	else
	{
		TuplePtrBindingData.OwnedBindingData = MakeUnique<FSolarisScopeBindingDataSimple>();
		TuplePtrBindingData.BindingData = TuplePtrBindingData.OwnedBindingData.Get();
	}
	FSolarisScopeBindingDataSimple& BindingData = *TuplePtrBindingData.BindingData; // Important we do this since the tuple containers can get resized.

	// Create the UStruct.  If this returns an existing structure (already created this compile cycle with the same name), return immediately
	UVerseStruct* NewStruct = nullptr;
	FindOrCreateType(&BindingData, &CanonicalTupleType, Package, *Name, NewStruct);
	check(NewStruct->IsTuple());
	return &BindingData;
}

FSolarisLatentSpawnWrapper* FSolClassGenerator::FindOrCreateLatentSpawnWrapper(UVerseClass* SpawningClass, UFunction* LatentFunction, const uLang::CFunction* SemanticFunction, const uLang::CTypeBase* ResultType, FName WorldContextParameterName, const uLang::CAstPackage* Package, const uLang::CAstNode* Locus)
{
	check(!bCurrentCompilationUnitIsExternal);
	TUniquePtr<FSolarisLatentSpawnWrapper>& Slot = LatentSpawnWrappers.FindOrAdd(TPair<UVerseClass*, UFunction*>(SpawningClass, LatentFunction));
	if (Slot)
	{
		return Slot.Get();
	}
	if (GenericTaskClass == nullptr || GenericTaskClassBinding == nullptr)
	{
		AppendLinkerGlitch(TCHAR_TO_UTF8(*LatentFunction->GetName()), "task class of a spawned latent function", Locus);
		return nullptr;
	}

	TUniquePtr<FSolarisLatentSpawnWrapper> Wrapper = MakeUnique<FSolarisLatentSpawnWrapper>();
	Wrapper->LatentFunction = LatentFunction;
	Wrapper->SemanticFunction = SemanticFunction;
	Wrapper->Package = Package;
	Wrapper->ResultType = ResultType;
	Wrapper->WorldContextParameterName = WorldContextParameterName;

	// Named for the latent function. `$` keeps the name apart from anything a Verse identifier can mangle to
	// (Verse::Names::VerseFuncToUEName only emits letters, digits and `_`), like a `<suspends>` override's `$Task`.
	const FString InitName = FString::Printf(TEXT("$LatentSpawn_%s_%s"), *LatentFunction->GetOuterUClass()->GetName(), *LatentFunction->GetName());
	if (InitName.Len() >= NAME_SIZE || SpawningClass->FindFunctionByName(FName(*InitName), EIncludeSuperFlag::ExcludeSuper) != nullptr)
	{
		AppendLinkerGlitch(TCHAR_TO_UTF8(*InitName), "task-init function of a spawned latent function", Locus);
		return nullptr;
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// The task class, as FindOrGenerateVerseFunction makes a coroutine's: the inputs with CPF_Parm (the task-init
	// function copies its parameters into them in order, FCodeGenerator::EmitTaskInitFunction), `_RetVal`, and `Update`.
	const FString TaskClassName = Verse::FPackageName::GetTaskUClassName(*SpawningClass, *InitName);
	Wrapper->TaskClass.DefinitionAstNode = Locus;
	UVerseClass* TaskClass = nullptr;
	FindOrCreateType(&Wrapper->TaskClass, (void*)nullptr, SpawningClass->GetOutermost(), *TaskClassName, TaskClass);
	if (TaskClass == nullptr)
	{
		return nullptr;
	}
	TaskClass->SolClassFlags |= VCLASS_InternalCodegen;
	SpawningClass->TaskClasses.Add(TaskClass);
	{
		FSolPropertyGenerator PropertyGenerator(this, TaskClass, Locus);
		if (!LatentFunction->HasAnyFunctionFlags(FUNC_Static))
		{
			FObjectProperty* Receiver = PropertyGenerator.Add(new FObjectProperty(TaskClass, TEXT("Receiver")));
			Receiver->PropertyFlags |= CPF_Parm;
			Receiver->SetPropertyClass(LatentFunction->GetOuterUClass());
			Wrapper->ReceiverProperty = Receiver;
			Wrapper->InputProperties.Add(Receiver);
		}
		for (TFieldIterator<FProperty> ParamIt(LatentFunction, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			const FProperty* Parameter = *ParamIt;
			if (Parameter->HasAnyPropertyFlags(CPF_ReturnParm)
				|| !Verse::BPVerseInterop::IsInputParameter(Parameter)
				|| (!WorldContextParameterName.IsNone() && Parameter->GetFName() == WorldContextParameterName)
				|| Verse::BPVerseInterop::GetHiddenParameter(*LatentFunction, *Parameter) == Verse::BPVerseInterop::EHiddenParameter::LatentInfo)
			{
				continue; // Not a Verse-visible input: the latent call task supplies it (SolarisLatentTask.h).
			}
			// The parameter's exact UE type, which the spawn site converts into; held by value whatever the parameter's passing mode.
			FProperty* Input = CastFieldChecked<FProperty>(FField::Duplicate(Parameter, TaskClass, Parameter->GetFName()));
			Input->PropertyFlags = (Input->PropertyFlags & ~CPF_ParmFlags) | CPF_Parm;
			PropertyGenerator.Add(Input);
			Wrapper->InputProperties.Add(Input);
		}
		PropertyGenerator.Add("_RetVal", ResultType, CPF_Parm | CPF_ReturnParm | CPF_OutParm);
	}
	UVerseFunction* UpdateFunction;
	{
		UField::FLinkedListBuilder FunctionListBuilder(ToRawPtr(MutableView(TaskClass->Children)));
		UpdateFunction = NewObject<UVerseFunction>(TaskClass, "Update", RF_Public);
		if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(UpdateFunction->GetOutermost()->GetFName()))
		{
			// Synthesized function with no semantic definition, so there's no Verse path to record
			UpdateFunction->SetVersePathRegistryPayloadAndPath(Payload, {});
		}
		GetUObjectGenerator().AddBindAndLinkTask(UpdateFunction, Verse::MakeDiagnosticLocus(Locus));
		UpdateFunction->SetSuperStruct(nullptr);
		UpdateFunction->ReturnValueOffset = MAX_uint16;
		UpdateFunction->FirstPropertyToInit = nullptr;
		UpdateFunction->FunctionFlags |= FUNC_Public | FUNC_HasOutParms;
#if WITH_EDITOR
		UpdateFunction->SetMetaData(TEXT("ScriptNoExport"), TEXT("true"));  // Don't export to other scripting languages
#endif
		// Update's signature: no parameters, only the ECoroutineResult return value
		FSolPropertyGenerator PropertyGenerator(this, UpdateFunction, Locus);
		PropertyGenerator.Add("RetVal", SemanticProgram->_intType, CPF_Parm | CPF_ReturnParm | CPF_OutParm);
		FunctionListBuilder.AppendNoTerminate(*UpdateFunction);
		TaskClass->AddFunctionToFunctionMap(UpdateFunction, UpdateFunction->GetFName());
	}
	Wrapper->TaskClass.UEObject = TaskClass;
	Wrapper->TaskClass.TaskUpdateFunction = UpdateFunction;
	{
		// Under the generic task class, as LinkFunction does for a Verse coroutine's task class.
		FSolarisInitOrValidate<UVerseClass> InitOrValidate(Diagnostics, &Wrapper->TaskClass);
		LinkSuperClass(InitOrValidate, GenericTaskClassBinding);
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// The task-init function, static on the spawning class, with a coroutine's parameters: the caller state, then
	// one parameter per input of the task class in the same order, returning the task.
	UVerseFunction* InitFunction = NewObject<UVerseFunction>(SpawningClass, *InitName, RF_Public);
	if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(InitFunction->GetOutermost()->GetFName()))
	{
		// Synthesized function with no semantic definition, so there's no Verse path to record
		InitFunction->SetVersePathRegistryPayloadAndPath(Payload, {});
	}
	GetUObjectGenerator().AddBindAndLinkTask(InitFunction, Verse::MakeDiagnosticLocus(Locus));
	InitFunction->SetSuperStruct(nullptr);
	InitFunction->ReturnValueOffset = MAX_uint16;
	InitFunction->FirstPropertyToInit = nullptr;
	InitFunction->FunctionFlags |= FUNC_Public | FUNC_Static | FUNC_HasOutParms;
#if WITH_EDITOR
	InitFunction->SetMetaData(TEXT("ScriptNoExport"), TEXT("true"));  // Don't export to other scripting languages
#endif
	{
		FSolPropertyGenerator PropertyGenerator(this, InitFunction, Locus);
		PropertyGenerator.Add("CallingTask", GenericTaskClass, CPF_Parm);
		PropertyGenerator.Add("CallerResumeState", SemanticProgram->_intType, CPF_Parm);
		PropertyGenerator.Add("CallerCancelState", SemanticProgram->_intType, CPF_Parm);
		for (const FProperty* Input : Wrapper->InputProperties)
		{
			FProperty* Parameter = CastFieldChecked<FProperty>(FField::Duplicate(Input, InitFunction, Input->GetFName()));
			Parameter->PropertyFlags = (Parameter->PropertyFlags & ~CPF_ParmFlags) | CPF_Parm;
			PropertyGenerator.Add(Parameter);
		}
		PropertyGenerator.Add("RetVal", SemanticProgram->InstantiateTaskType(ResultType), CPF_Parm | CPF_ReturnParm | CPF_OutParm);
	}
	InitFunction->Next = SpawningClass->Children;
	SpawningClass->Children = InitFunction;
	SpawningClass->AddFunctionToFunctionMap(InitFunction, InitFunction->GetFName());
	Wrapper->InitFunction = InitFunction;
	bNewFunctionsGenerated = true;

	LatentSpawnWrappersPendingCode.Add(Wrapper.Get());
	Slot = MoveTemp(Wrapper);
	return Slot.Get();
}

TArray<FSolarisLatentSpawnWrapper*> FSolClassGenerator::TakeLatentSpawnWrappersPendingCode()
{
	return MoveTemp(LatentSpawnWrappersPendingCode);
}

bool FSolClassGenerator::ShouldGenerateUClassForModule(const uLang::CModule* Module, const uLang::CAstPackage* Package) const
{
	for (const uLang::TSRef<uLang::CDefinition>& Definition : Module->GetDefinitions())
	{
		if (Definition->_EnclosingScope.GetPackage() == Package)
		{
			if (Definition->GetKind() == uLang::CDefinition::EKind::Data)
			{
				// The dialect is the package's (CAstPackage::_Dialect): a reflection package is BPVerse whatever the build's default.
				if (Package->_Dialect == uLang::EVerseDialect::BPVerse)
				{
					// A reflected value asset (VerseScriptReflection.cpp, DeclareValueAsset) has no property: the code generator
					// emits the asset itself, and its content root's package has no UPackage to put a module class in.
					if (Verse::ScriptReflection::FindReflectedObject(*Definition) == nullptr)
					{
						return true;
					}
				}
				else
				{
					return true;
				}
			}
			else if (Definition->GetKind() == uLang::CDefinition::EKind::Function)
			{
				// Check whether this function is a delegate extension function before creating a UClass:
				// A reflected delegate's extension methods (Bind, Unbind, Call etc) compile to bytecode directly (EmitDelegateOperation),
				// and since there is no actual UFunction here in these cases, we don't need a uclass for these types
				const FSolarisFunctionBindingData* Binding = FindBindingDataForFunction(&Definition->AsChecked<uLang::CFunction>(), &Definition->_EnclosingScope);
				if (!Binding || !Binding->bIsReflected)
				{
					return true;
				}
			}
			else if (Definition->GetKind() == uLang::CDefinition::EKind::Class)
			{
				if (Definition->AsChecked<uLang::CClass>().GetClassKind() == uLang::Cases<uLang::EClassKind::Struct, uLang::EClassKind::Interface>)
				{
					// The module class hosts a struct's factory and init functions. A reflected struct has none, and its
					// `/Script/` package has no UPackage to put a module class in.
					if (Verse::ScriptReflection::FindReflectedObject(*Definition) == nullptr)
					{
						return true;
					}
				}
			}
		}
	}
	return false;
}

void FSolClassGenerator::BindDelegateOperations(const uLang::CModule* Module, const uLang::CAstPackage* Package)
{
	// A reflected delegate type's extension methods compile to opcodes on their receiver (EmitDelegateOperation). They are
	// reflected functions with no UFunction: the code generator takes a call down the reflected path, and refuses them as values.
	for (const uLang::TSRef<uLang::CDefinition>& Definition : Module->GetDefinitions())
	{
		if (Definition->_EnclosingScope.GetPackage() != Package || Definition->GetKind() != uLang::CDefinition::EKind::Function)
		{
			continue;
		}
		const uLang::CFunction& Function = Definition->AsChecked<uLang::CFunction>();
		if (Verse::ScriptReflection::FindDelegateOperation(Function))
		{
			FSolarisFunctionBindingData& Binding = FunctionBindingDatas.FindOrAdd(FFunctionBindingKey{&Function, &Function._EnclosingScope});
			Binding.bIsNative = true;
			Binding.bIsReflected = true;
		}
	}
}

UPackage* FSolClassGenerator::FindOrCreateUPackage(const uLang::CAstPackage* AstPackage)
{
	FUtf8StringView PackageName = FULangConversionUtils::ULangStrToFUtf8StringView(AstPackage->_Name);
	FString PackagePath = FString(Verse::Names::GetUPackagePath(PackageName));
	if (PackagePath.Len() >= NAME_SIZE)
	{
		AppendLinkerGlitch(*AstPackage->_Name, "UPackage for scope (too long path)", AstPackage);
		return nullptr;
	}

	// External packages, or VNI previously created packages, must already exist
	if (bCurrentCompilationUnitIsExternal || (bCurrentCompilationUnitAllowsNative && bCurrentPackageCreated))
	{
		UPackage* Package = FindPackage(nullptr, *PackagePath);
		if (!Package)
		{
			AppendLinkerGlitch(*AstPackage->_Name, "UPackage for scope", AstPackage);
		}
		else
		{
			Package->ClearGarbage();
		}
		return Package;
	}

	// Create brand new package
	UPackage* Package = TargetRuntime->CreateUClassPackage(*PackagePath);
	if (Package)
	{
		Package->ClearGarbage();
	}
	bCurrentPackageCreated = true;

	return Package;
}

void FSolClassGenerator::CreateDataProperty(FSolarisScopeBindingData* BindingData, const uLang::CDefinition* Definition,
	FSolPropertyGenerator& PropertyGenerator, const uLang::CDataDefinition* DataDefinition, bool bIsVirtual)
{
	uLang::CUTF8StringView PropertyName = DataDefinition->AsNameStringView();
	const uLang::CDataDefinition& BaseDataDef = *DataDefinition->GetBaseOverriddenDefinition().GetPrototypeDefinition();
	// In a perfect world all names should be qualified and case sensitive, but due to limitations in the backend this isn't possible.
	// A CRC is calculated to distinguish names that only differ in case.
	// If the property is a field in an interface then the qualified name is used for the crc
	// to distinguish fields with the same name inherited from different interfaces.
	// Always using the qualified name for the crc is not possible due to backward compatibility restrains.
	uLang::CUTF8String CrcPropertyName = uLang::GetCrcNameString(BaseDataDef);
	const uLang::CAstNode* LocusExpr = DataDefinition->GetIrNode();

	EPropertyFlags PropertyFlags = CPF_None;
	if (bIsVirtual)
	{
		PropertyFlags |= CPF_Virtual;
	}
	if (!DataDefinition->HasInitializer())
	{
		// For the editor: This property has no default and therefore must be specified
		PropertyFlags |= EPropertyFlags::CPF_RequiredParm;
	}

	if (DataDefinition->_OptionalAccessors)
	{
		PropertyFlags |= EPropertyFlags::CPF_ExperimentalNeverOverriden;
	}

	if (!DataDefinition->IsVar())
	{
		PropertyFlags |= EPropertyFlags::CPF_BlueprintReadOnly;
	}

	FProperty* DataProperty = PropertyGenerator.Add(PropertyName, CrcPropertyName, BaseDataDef.GetType(), PropertyFlags, BaseDataDef.IsNativeRepresentation(), LocusExpr);

#if WITH_METADATA
	// The declaring definition's path, not the owner's: an interface field's property lives on the implementing class.
	// Fields declared under a function (parametric type bodies, function-local types) have a Verse path but no registry entry, so they
	// get none.
	if (DataProperty && !BaseDataDef._EnclosingScope.GetScopeOfKind(uLang::CScope::EKind::Function))
	{
		const UE::Core::FStrongVersePath FieldPath = BaseDataDef.GetVersePath();
		if (FieldPath.IsValidHandle())
		{
			DataProperty->SetMetaData(Verse::Names::GetVersePathMetaDataKey<TCHAR>(), FString(FieldPath.ToString()));
		}
	}
#endif

	// Process custom attributes with handlers, if any
	if (BindingData->ImportType == ESolarisImportType::Verse)
	{
		GetUObjectGenerator().AddCustomAttributes(BindingData->UEObject, DataProperty, Verse::CustomAttributes::Collect(SemanticProgram, DataDefinition, DataProperty));
	}
}

AUTORTFM_DISABLE static uLang::TArray<const uLang::CFunction*> GetSortedFunctionsFromScope(const uLang::CLogicalScope& Scope)
{
	// Cache each function's name once then sort because GetDecoratedName() builds the string each call.
	struct FNamedFunction
	{
		uLang::CUTF8String DecoratedName;
		const uLang::CFunction* Function;
	};

	uLang::TArray<FNamedFunction> NamedFunctions;
	for (const uLang::CFunction* Function : Scope.GetDefinitionsOfKind<uLang::CFunction>())
	{
		NamedFunctions.Add({Function->GetDecoratedName(), Function});
	}

	NamedFunctions.Sort([](const FNamedFunction& LHS, const FNamedFunction& RHS) -> bool
		{
			return strcmp(LHS.DecoratedName.AsCString(), RHS.DecoratedName.AsCString()) < 0;
		});

	uLang::TArray<const uLang::CFunction*> OutArray;
	OutArray.Reserve(NamedFunctions.Num());
	for (const FNamedFunction& NamedFunction : NamedFunctions)
	{
		OutArray.Add(NamedFunction.Function);
	}
	return OutArray;
}

// Search all inherited interfaces for data members that need to be added to this class.
// Only scan each interface once.
void FSolClassGenerator::PopulateDataMembersFromInterfaces(
	FSolarisScopeBindingData* BindingData,
	const uLang::CClass* SemanticClass,
	const uLang::TArray<const uLang::CDataDefinition*>& ImmediateOverrides,
	FSolPropertyGenerator& PropertyGenerator,
	uLang::TArray<uLang::CClass*>& InheritedInterfaces,
	uLang::CClass* Interface)
{
	// Only look for data properties in interfaces that is included for the "First" time, i.e., not in any superclass or through some already done path.
	if (!InheritedInterfaces.Contains(Interface))
	{
		InheritedInterfaces.Add(Interface);
		for (uLang::CClass* SuperInterface : Interface->_SuperInterfaces)
		{
			PopulateDataMembersFromInterfaces(BindingData, SemanticClass, ImmediateOverrides, PropertyGenerator, InheritedInterfaces, SuperInterface);
		}
		for (const uLang::CDataDefinition* DataMember : Interface->GetDefinitionsOfKind<uLang::CDataDefinition>())
		{
			// don't generate a property for data members that have getters/setters
			if (IsAccessorBackedInterfaceDataMember(*DataMember))
			{
				continue;
			}

			// Don't generate a property that is overridden by the class.
			if (ImmediateOverrides.Contains(DataMember))
			{
				continue;
			}

			checkSlow(DataMember->HasInitializer() || !SemanticClass->HasConcreteAttribute());
			CreateDataProperty(BindingData, SemanticClass->Definition(), PropertyGenerator, DataMember);
		}
	}
	return;
}


bool FSolClassGenerator::PopulateClassMembers(const uLang::CClass* SemanticClass, const uint32_t PackageRevision)
{
	FSolarisScopeBindingData* ClassBindingData = FindBindingDataForScope(SemanticClass);
	ULANG_ASSERTF(ClassBindingData, "Missing expected class data!");

	FSolPropertyGenerator PropertyGenerator(this, ClassBindingData, SemanticClass->Definition());

	if (!bCurrentCompilationUnitIsExternal)
	{
		// Scan interfaces for any data members that must be added to this class,
		// ignore those that are defined in any superclass
		uLang::TArray<uLang::CClass*> InheritedInterfaces;
		if (SemanticClass->_Superclass)
		{
			InheritedInterfaces = SemanticClass->_Superclass->GetImplementedInterfaces();
		}

		uLang::TArray<const uLang::CDataDefinition*> DataMembers;
		uLang::TArray<const uLang::CDataDefinition*> ImmediateOverrides;
		for (const uLang::CDataDefinition* DataMember : SemanticClass->GetDefinitionsOfKind<uLang::CDataDefinition>())
		{
			if (const uLang::CDataDefinition* OverriddenDefinition = DataMember->GetOverriddenDefinition())
			{
				if (uLang::CClass* Interface = OverriddenDefinition->_EnclosingScope.AsClass(uLang::EClassKind::Interface))
				{
					if (!InheritedInterfaces.Contains(Interface))
					{
						// Allow the super-most class that inherits from an interface to control the creation of its properties.
						// TODO: Is this necessary? Or should we just skip these like we do any other inherited property?
						DataMembers.Add(DataMember);
						ImmediateOverrides.Add(OverriddenDefinition);
					}
				}
			}
			else
			{
				// Create properties for new (non-override) definitions.
				DataMembers.Add(DataMember);
			}
		}

		for (uLang::CClass* Interface : SemanticClass->_SuperInterfaces)
		{
			PopulateDataMembersFromInterfaces(ClassBindingData, SemanticClass, ImmediateOverrides, PropertyGenerator, InheritedInterfaces, Interface);
		}

		for (const uLang::CDataDefinition* DataMember : DataMembers)
		{
			// don't generate a property for data members that have getters/setters
			if (DataMember->_OptionalAccessors)
			{
				continue;
			}

			checkSlow(DataMember->HasInitializer() || !SemanticClass->HasConcreteAttribute());
			CreateDataProperty(ClassBindingData, SemanticClass->Definition(), PropertyGenerator, DataMember);
		}
	}

	if (IsReflectedBinding(ClassBindingData))
	{
		// Reflected types have no generated members: bind the declared functions to the UFunctions the imported type already has.
		return BindReflectedFunctions(*SemanticClass, ClassBindingData, SemanticClass->GetPackage());
	}

	uLang::TArray<const uLang::CFunction*> InstFunctions = GetSortedFunctionsFromScope(*SemanticClass);
	if (UVerseClass* UeVerseClass = Cast<UVerseClass>(ClassBindingData->UEObject))
	{
		FFunctionMap UHTNativeFunctionMap = CollectUHTNativeFunctions(ClassBindingData);
		for (const uLang::CFunction* InstFunction : InstFunctions)
		{
			UFunction* Function = FindOrGenerateFunctionForClass(InstFunction, SemanticClass, ClassBindingData, PackageRevision, UHTNativeFunctionMap);
			if (!bCurrentCompilationUnitIsExternal)
			{
				if (!Function)
				{
					return false;
				}

				// For instance functions that don't override a function, check and record the display name.
				if (InstFunction == &InstFunction->GetBaseCoercedOverriddenFunction())
				{
					UVerseClass* GeneratedClass = CastChecked<UVerseClass>(ClassBindingData->UEObject);
					GeneratedClass->DisplayNameToUENameFunctionMap.Add(InstFunction->GetName().AsCString(), Function->GetFName());
				}

				// Process custom attributes with handlers, if any
				GetUObjectGenerator().AddCustomAttributes(ClassBindingData->UEObject, Function, Verse::CustomAttributes::Collect(SemanticProgram, InstFunction, Function));
			}
		}
		if (!bCurrentCompilationUnitIsExternal)
		{
			StubUnimplementedReflectedInterfaceFunctions(SemanticClass, ClassBindingData);
		}
	}
	else
	{
		checkf(InstFunctions.Num() == 0, TEXT("Structures should not have functions at this point.  They should be in the module."));
	}


	if (ClassBindingData->ImportType != ESolarisImportType::Verse)
	{
		return true;
	}

	if (ClassBindingData->UEObject->IsA<UScriptStruct>())
	{
		if (!bCurrentCompilationUnitIsExternal && !ClassBindingData->UEObject->ChildProperties && !ClassBindingData->bIsNativeBound)
		{
			// Add a dummy local to work around empty/0-byte structs causing
			// problems in the BPVM.  Note that native structs will never be
			// of zero size - the size of an empty struct in C++ is nonzero.
			ClassBindingData->UEObject->ChildProperties = new FByteProperty(ClassBindingData->UEObject, UVerseClass::StructPaddingDummyName);
		}

		// Also create the struct's factory and init instance functions.
		FSolarisScopeBindingData* ModuleBindingData = FindBindingDataForScope(SemanticClass->GetModulePart());
		if (ULANG_ENSURE(ModuleBindingData && ModuleBindingData->UEObject))
		{
			UClass* ModuleClass = CastChecked<UClass>(ModuleBindingData->UEObject);
			if (!FindOrCreateFactoryFunctionsForStruct(ClassBindingData, ModuleClass))
			{
				return false;
			}

			// If the struct has any 'block' clauses, also create an instance init function that is
			// run after members are initialized from the archetype.
			if (SemanticClass->_IrBlockClauses.Num()
				&& !FindOrCreateInitFunctionForStruct(ClassBindingData, ModuleClass))
			{
				return false;
			}
		}
	}

	return true;
}

// Digests drop <getter>/<setter>, so _OptionalAccessors is empty for an interface seen through its digest.
// Fall back to the accessors the interface's UVerseClass recorded in VarAccessors when its package was compiled.
bool FSolClassGenerator::IsAccessorBackedInterfaceDataMember(const uLang::CDataDefinition& DataMember) const
{
	if (DataMember._OptionalAccessors)
	{
		return true;
	}

	const uLang::CClass* Interface = DataMember._EnclosingScope.AsClass(uLang::EClassKind::Interface);
	if (Interface == nullptr)
	{
		return false;
	}

	const FSolarisScopeBindingData* InterfaceBindingData = FindBindingDataForScope(Interface);
	if (InterfaceBindingData == nullptr)
	{
		return false;
	}

	const UVerseClass* InterfaceClass = Cast<UVerseClass>(InterfaceBindingData->UEObject);
	if (InterfaceClass == nullptr)
	{
		return false;
	}

	// Same key ProcessOptionalAccessors stores the accessors under.
	const FName PropertyName = Verse::Names::VersePropToUEFName(DataMember.AsNameStringView(), GetCrcNameString(DataMember.GetBaseOverriddenDefinition()));
	return InterfaceClass->VarAccessors.Contains(PropertyName);
}

void FSolClassGenerator::ProcessOptionalAccessors(FSolarisScopeBindingData* ScopeBindingData, const uLang::CDataDefinition* DataMember)
{
	auto&& FindUFunction = [this](const uLang::CFunction& Func) -> UFunction* {
		FSolarisFunctionBindingData* BindingData = FindBindingDataForFunction(&Func, Func.GetParentScope());
		ULANG_ASSERTF(BindingData, "could not find binding data for function");
		return BindingData->GetUEFunctionChecked();
		};

	auto&& IsFallible = [](const uLang::CFunction& Func) -> bool
		{
			return Func._Signature.GetFunctionType()->GetEffects()[uLang::EEffect::decides];
		};

	FVerseClassVarAccessors Accessors;
	for (const auto& [NumParams, Getter] : DataMember->_OptionalAccessors.Getters)
	{
		UFunction* Func = FindUFunction(*Getter);
		Accessors.Getters.Add(NumParams - 1, { Func, Getter->IsInstanceMember(), IsFallible(*Getter) });
	}
	for (const auto& [NumParams, Setter] : DataMember->_OptionalAccessors.Setters)
	{
		UFunction* Func = FindUFunction(*Setter);
		Accessors.Setters.Add(NumParams - 1, { Func, Setter->IsInstanceMember(), IsFallible(*Setter) });
	}
	for (const auto& [NumParams, Remover] : DataMember->_OptionalAccessors.Removers)
	{
		UFunction* Func = FindUFunction(*Remover);
		Accessors.Removers.Add(NumParams - 1, { Func, Remover->IsInstanceMember(), IsFallible(*Remover) });
	}

	UVerseClass* Class = CastChecked<UVerseClass>(ScopeBindingData->UEObject);
	FName PropName = Verse::Names::VersePropToUEFName(DataMember->AsNameStringView(), GetCrcNameString(DataMember->GetBaseOverriddenDefinition()));
	Class->VarAccessors.Add(PropName, Accessors);
	USolarisUtilLibrary::FlushCallSiteCaches();
}

bool FSolClassGenerator::PopulateDataMemberInitializer(FSolarisScopeBindingData* ScopeBindingData, const uLang::CAstPackage* Package, const uLang::CDataDefinition* DataMember)
{
	if (DataMember->_OptionalAccessors)
	{
		ProcessOptionalAccessors(ScopeBindingData, DataMember);
		// proxy vars are either "initialized" with "= external{}" or aren't initialized at all
		return true;
	}

	// Proxy var from an interface seen through its digest, so it has no property either. Its accessors stay on the
	// interface, which UVerseClass::FindAccessors searches.
	if (IsAccessorBackedInterfaceDataMember(*DataMember))
	{
		return true;
	}

	const uLang::CExpressionBase* ValueExpr{ nullptr };
	FProperty* DataProperty{ nullptr };
	if (DataMember->_EnclosingScope.AsClass(uLang::EClassKind::Interface))
	{
		// When DataMember is a non-overridden interface field, ScopeBindingData represents the
		// super-most class to inherit from that interface, so it is also the one to own the property.
		ValueExpr = DataMember->GetPrototypeDefinition()->DefaultValue;
		DataProperty = FindPropertyForDataDef(*DataMember, ScopeBindingData);
	}
	else
	{
		// DataMember may either be defined in this module or class, a superclass, or an interface.
		// This overload of FindPropertyForDataDef searches the class hierarchy for the property.
		ValueExpr = DataMember->GetPrototypeDefinition()->GetIrNode()->Value();
		DataProperty = FindPropertyForDataDef(*DataMember);
	}
	if (DataProperty == nullptr)
	{
		return false;
	}

	if (DataMember->HasPredictsAttribute())
	{
		if (UVerseClass* Class = Cast<UVerseClass>(ScopeBindingData->UEObject))
		{
			FPredictsVarInfo VarInfo;
			VarInfo.PropertyName = DataProperty->GetFName();
			VarInfo.bExtern = DataMember->HasPredictsExternAttribute();
			Class->PredictsVars.Add(DataMember->AsNameCString(), VarInfo);
		}
		else if (UVerseStruct* Struct = Cast<UVerseStruct>(ScopeBindingData->UEObject))
		{
			Struct->PredictsVars.Add(DataMember->AsNameCString(), DataProperty->GetFName());
		}
		else
		{
			Diagnostics->AppendGlitch(
				{
					uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("Class binding data contains a non-UVerseClass UE object.")
				},
				{ DataMember->GetIrNode() }
			);
		}
	}

	// ValueExpr can be null if there is no initialization expression (in that case it is meant to come from
	// either a more derived class, or the archetype instantiation)
	// if it is null, there's nothing more to do here
	if (!DataMember->HasInitializer())
	{
		return true;
	}

	if (ValueExpr == nullptr)
	{
		// ValueExpr can be null, but not if HasInitializer() is true.
		return false;
	}

	if (DataMember->IsModuleScopedVar())
	{
		uLang::CUTF8String Path = DataMember->GetScopePath('/', uLang::CScope::EPathMode::Default);
		uLang::CUTF8String RelativePath = DataMember->GetScopePath('/', uLang::CScope::EPathMode::PackageRelative);
		UVerseClass* Class = CastChecked<UVerseClass>(ScopeBindingData->UEObject);
		const uLang::CPointerType& PointerType = DataMember->GetType()->GetNormalType().AsChecked<uLang::CPointerType>();
		const uLang::CMapType& MapType = PointerType.PositiveValueType()->GetNormalType().AsChecked<uLang::CMapType>();
		const uLang::CClass& KeyType = MapType.GetKeyType()->GetNormalType().AsChecked<uLang::CClass>();
		if (KeyType.IsPersistent())
		{
			Class->PersistentVars.Emplace(FVersePersistentVar(
				FULangConversionUtils::ULangStrToFString(Path),
				FULangConversionUtils::ULangStrToFString(RelativePath),
				static_cast<Verse::EPersistenceExternalAccess>(DataMember->GetPersistenceExternalAccess()),
				CastFieldChecked<FMapProperty>(DataProperty)));
			uLang::SemanticTypeUtils::ForEachDataTypeRecursive(MapType.GetValueType(), [this, ScopeBindingData](const uLang::CTypeBase* DataType)
				{
					if (const uLang::CClass* Class = DataType->GetNormalType().AsNullable<uLang::CClass>())
					{
						// Ensure instances of classes reachable from a
						// persistent `var` are able to be created when the
						// containing module is initialized.  Module
						// initialization will result in the save service
						// loading in related data, instantiating needed
						// classes.
						FSolarisScopeBindingData* ClassBindingData = FindBindingDataForScope(Class);
						GetUObjectGenerator().AddAdditionalInitCDODependency(ScopeBindingData->UEObject, ClassBindingData->UEObject, ClassBindingData->DelayedImportAsIndex);
					}
				});
		}
		else
		{
			Class->SessionVars.Emplace(FVerseSessionVar(
				CastFieldChecked<FMapProperty>(DataProperty)));
		}
	}

	ScopeBindingData->DataMemberInitializers.Add({DataMember, ValueExpr, DataProperty});
	return true;
}

bool FSolClassGenerator::PopulateDataMembersFromInterfaceInitializer(
	FSolarisScopeBindingData* ScopeBindingData,
	const uLang::CAstPackage* Package,
	const uLang::CClass* SemanticClass,
	const uLang::TArray<const uLang::CDataDefinition*>& ImmediateOverrides,
	uLang::TArray<uLang::CClass*>& InheritedInterfaces,
	uLang::CClass* Interface)
{
	// Only look for data properties in interfaces that is included for the "First" time, i.e., not in any superclass.
	if (!InheritedInterfaces.Contains(Interface))
	{
		InheritedInterfaces.Add(Interface);
		for (uLang::CClass* SuperInterface : Interface->_SuperInterfaces)
		{
			if (!PopulateDataMembersFromInterfaceInitializer(ScopeBindingData, Package, SemanticClass, ImmediateOverrides, InheritedInterfaces, SuperInterface))
			{
				return false;
			}
		}
		for (uLang::TSRef<uLang::CDataDefinition> DataMember : Interface->GetDefinitionsOfKind<uLang::CDataDefinition>())
		{
			// Don't initialize a property that will be initialized by the class.
			if (ImmediateOverrides.Contains(DataMember))
			{
				continue;
			}

			if (!PopulateDataMemberInitializer(ScopeBindingData, Package, DataMember))
			{
				return false;
			}
		}
	}
	return true;
}

// A reduced variant of PopulateClassDataMemberInitializers, only add accessor functions to data members 
bool FSolClassGenerator::PopulateInterfaceDataMemberInitializers(const uLang::CClass* SemanticInterface)
{
	FSolarisScopeBindingData* ScopeBindingData = FindBindingDataForScope(SemanticInterface);
	ULANG_ASSERTF(ScopeBindingData, "Missing expected interface binding data!");

	if (ScopeBindingData->ImportType != ESolarisImportType::Verse &&
		ScopeBindingData->ImportType != ESolarisImportType::UHT)
	{
		return true;
	}

	const uLang::CAstPackage* Package = SemanticInterface->GetPackage();

	for (const uLang::CDataDefinition* DataMember : SemanticInterface->GetDefinitionsOfKind<uLang::CDataDefinition>())
	{
		// Skip data definitions not part of the package (part of a partial module definition)
		if (DataMember->_EnclosingScope.GetPackage() != Package)
		{
			continue;
		}

		if (DataMember->_OptionalAccessors)
		{
			ProcessOptionalAccessors(ScopeBindingData, DataMember);
		}
	}
	return true;
}

bool FSolClassGenerator::PopulateClassDataMemberInitializers(const uLang::CClass* SemanticClass)
{
	FSolarisScopeBindingData* ScopeBindingData = FindBindingDataForScope(SemanticClass);
	ULANG_ASSERTF(ScopeBindingData, "Missing expected binding data!");

	if (ScopeBindingData->ImportType != ESolarisImportType::Verse &&
		ScopeBindingData->ImportType != ESolarisImportType::UHT)
	{
		return true;
	}

	const uLang::CAstPackage* Package = SemanticClass->GetPackage();

	// Scan interfaces for any data members that must be added to this class,
	// ignore those that are defined in any superclass
	uLang::TArray<uLang::CClass*> InheritedInterfaces;
	if (SemanticClass->_Superclass)
	{
		InheritedInterfaces = SemanticClass->_Superclass->GetImplementedInterfaces();
	}

	uLang::TArray<const uLang::CDataDefinition*> ImmediateOverrides;
	for (const uLang::CDataDefinition* DataMember : SemanticClass->GetDefinitionsOfKind<uLang::CDataDefinition>())
	{
		if (const uLang::CDataDefinition* OverriddenDefinition = DataMember->GetOverriddenDefinition())
		{
			if (uLang::CClass* Interface = OverriddenDefinition->_EnclosingScope.AsClass(uLang::EClassKind::Interface))
			{
				if (!InheritedInterfaces.Contains(Interface))
				{
					ImmediateOverrides.Add(OverriddenDefinition);
				}
			}
		}
	}

	for (uLang::CClass* Interface : SemanticClass->_SuperInterfaces)
	{
		if (!PopulateDataMembersFromInterfaceInitializer(ScopeBindingData, Package, SemanticClass, ImmediateOverrides, InheritedInterfaces, Interface))
		{
			return false;
		}
	}
	// Fix the one define in the class itself.
	return PopulateDataMemberInitializers(SemanticClass);
}

bool FSolClassGenerator::PopulateDataMemberInitializers(const uLang::CScope* Scope)
{
	FSolarisScopeBindingData* ScopeBindingData = FindBindingDataForScope(Scope);
	ULANG_ASSERTF(ScopeBindingData, "Missing expected binding data!");

	if (ScopeBindingData->ImportType != ESolarisImportType::Verse &&
		ScopeBindingData->ImportType != ESolarisImportType::UHT)
	{
		return true;
	}

	const uLang::CAstPackage* Package = Scope->GetPackage();

	for (const uLang::CDataDefinition* DataMember : Scope->GetLogicalScope().GetDefinitionsOfKind<uLang::CDataDefinition>())
	{
		// Skip data definitions not part of the package (part of a partial module definition)
		if (DataMember->_EnclosingScope.GetPackage() != Package)
		{
			continue;
		}
		if (!PopulateDataMemberInitializer(ScopeBindingData, Package, DataMember))
		{
			return false;
		}
	}
	return true;
}

bool FSolClassGenerator::PopulateInterfaceMembers(const uLang::CClass* SemanticInterface, const uint32_t PackageRevision)
{
	FSolarisScopeBindingData* InterfaceBindingData = FindBindingDataForScope(SemanticInterface);
	ULANG_ASSERTF(InterfaceBindingData, "Missing expected interface binding data!");
	if (IsReflectedBinding(InterfaceBindingData))
	{
		// A reflected UInterface has no generated members: bind the declared functions to the UFunctions it already has.
		return BindReflectedFunctions(*SemanticInterface, InterfaceBindingData, SemanticInterface->GetPackage());
	}

	FFunctionMap UHTNativeFunctionMap = CollectUHTNativeFunctions(InterfaceBindingData);
	for (const uLang::CFunction* SemFunction : GetSortedFunctionsFromScope(*SemanticInterface))
	{
		UFunction* Function = FindOrGenerateFunctionForClass(SemFunction, SemanticInterface, InterfaceBindingData, PackageRevision, UHTNativeFunctionMap);
		if (!bCurrentCompilationUnitIsExternal)
		{
			if (!Function)
			{
				return false;
			}

			// For interface functions that don't override a function, check and record the display name.
			if (SemFunction == &SemFunction->GetBaseCoercedOverriddenFunction())
			{
				UVerseClass* GeneratedClass = CastChecked<UVerseClass>(InterfaceBindingData->UEObject);
				GeneratedClass->DisplayNameToUENameFunctionMap.Add(SemFunction->GetName().AsCString(), Function->GetFName());
			}

			// Process custom attributes with handlers, if any
			GetUObjectGenerator().AddCustomAttributes(InterfaceBindingData->UEObject, Function, Verse::CustomAttributes::Collect(SemanticProgram, SemFunction, Function));
		}

		ULANG_ASSERTF(
			!SemFunction->IsNative() ||
			SemFunction->HasAttributeClass(SemanticProgram->_nativeCallClass, *SemanticProgram),
			"Unexpected native interface method");

	}

	// We need properties for the data members, although we will never store anything there. 
	FSolPropertyGenerator PropertyGenerator(this, InterfaceBindingData, SemanticInterface);
	if (!bCurrentCompilationUnitIsExternal)
	{
		for (const uLang::CDataDefinition* DataMember : SemanticInterface->GetDefinitionsOfKind<uLang::CDataDefinition>())
		{
			// No override of data members in interfaces, due to semantics
			if (DataMember->GetOverriddenDefinition() != nullptr)
			{
				return false;
			}

			// don't generate a property for data members that have getters/setters
			if (DataMember->_OptionalAccessors)
			{
				continue;
			}

			CreateDataProperty(InterfaceBindingData, SemanticInterface->Definition(), PropertyGenerator, DataMember, true /*isVirtual*/);
		}
	}

	return true;
}

AUTORTFM_DISABLE static void GetMangledNamesForFunction(FName& OldMangledName,
									   FName& NewMangledName,
									   const uLang::CFunction* SemanticFunction,
									   FSolarisScopeBindingData* OwningClassBindingData,
									   const uLang::TSRef<uLang::CDiagnostics>& Diagnostics)

{
	// @HACK: SOL-953, parameters should be expressions so loci can reference them.
	const uLang::CAstNode* FunctionLocusExpr = SemanticFunction->GetIrNode();

	UVerseClass* OwningClass = CastChecked<UVerseClass>(OwningClassBindingData->UEObject);

	OldMangledName = Verse::Names::VerseFuncToUEFName(
		Diagnostics,
		FunctionLocusExpr,
		SemanticFunction->GetDecoratedName(static_cast<uint16_t>(uLang::EFunctionStringFlag::QualifiedVersion1)));

	FString NewMangledString = Verse::Names::VerseFuncToUEName(
		FULangConversionUtils::ULangStrToFString(
			SemanticFunction->GetDecoratedName(static_cast<uint16_t>(uLang::EFunctionStringFlag::QualifiedVersion2))));

	// This can't be based on UploadedAtFnVersion because cooked Epic-internal
	// Verse code uses the latest and user code at an earlier UploadedAtFnVersion
	// would fail to find Epic-internal functions.  Note that UploadedAtFnVersion
	// is not really per package, but per build.
	if (NewMangledString.Len() >= NAME_SIZE)
	{
		NewMangledName = OldMangledName;
	}
	else
	{
		NewMangledName = Verse::Names::GetTruncatedFName(
			Diagnostics,
			FunctionLocusExpr,
			NewMangledString);

		if (OwningClassBindingData->ImportType == ESolarisImportType::Verse)
		{
			OwningClass->AddFunctionMangledNames(OldMangledName, NewMangledName);
		}
	}
}

bool FSolClassGenerator::PopulateModuleMembers(const uLang::CModulePart* SemanticModule, const uint32_t PackageRevision)
{
	FSolarisScopeBindingData* ModuleBindingData = FindBindingDataForScope(SemanticModule);
	ULANG_ASSERTF(ModuleBindingData, "Missing expected module binding data!");

	const uLang::CAstPackage* Package = SemanticModule->GetPackage();

	if (IsReflectedBinding(ModuleBindingData))
	{
		// A module bound to a reflected class (typically a UBlueprintFunctionLibrary) exposes that class's static UFunctions.
		return BindReflectedFunctions(*SemanticModule->GetModule(), ModuleBindingData, Package);
	}

	FFunctionMap UHTNativeFunctionMap = CollectUHTNativeFunctions(ModuleBindingData);
	for (const uLang::CFunction* SemFunction : GetSortedFunctionsFromScope(*SemanticModule->GetModule()))
	{
		// @HACK: SOL-972, skip functions that return a class derived from attribute
		const uLang::CTypeBase* ReturnType = SemFunction->_Signature.GetReturnType();
		if (ReturnType && uLang::SemanticTypeUtils::IsAttributeType(ReturnType))
		{
			continue;
		}

		// Skip built-in functions.
		if (SemFunction->IsBuiltIn())
		{
			continue;
		}

		// Skip module functions not part of the package (part of a partial module definition)
		if (SemFunction->GetPackage() != Package)
		{
			continue;
		}

		// Some attribute usages look like type declarations in the AST, but they're not so we don't want to do any codegen for them.
		if (const uLang::CExprClassDefinition* classBodyDef = SemFunction->GetBodyClassDefinitionIr())
		{
			const uLang::CClass& TypeClass = classBodyDef->_Class;
			if (uLang::SemanticTypeUtils::IsAttributeType(&TypeClass))
			{
				continue;
			}
		}

		UFunction* Function = FindOrGenerateFunctionForClass(SemFunction, &SemFunction->_EnclosingScope, ModuleBindingData, PackageRevision, UHTNativeFunctionMap);
		if (!Function)
		{
			// Digest doesn't tell if a data field has accessors or not, and if they do then there won't be any *_defun_XXXXXX function.
			// This is ok since it will never be called anyway.
			if (bCurrentCompilationUnitIsExternal && SemFunction->GetTrackLinkDependecies())
			{
				SemFunction->SetDontCall(true);
				continue;
			}
			else
			{
				Diagnostics->AppendGlitch(
					{
						uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("FindOrGenerateFunctionForClass failed for function %s in %s.", SemFunction->AsNameCString(), SemFunction->_EnclosingScope.GetScopePath().AsCString())
					},
					{ SemFunction->GetIrNode() });
				return false;
			}
		}

		if (!bCurrentCompilationUnitIsExternal)
		{
			// Module methods cannot be overridden (FUNC_Final) and operate on the CDO (FUNC_Static)
			Function->FunctionFlags |= (FUNC_Final | FUNC_Static);
		}
	}

	if (!bCurrentCompilationUnitIsExternal)
	{
		// Populate with data members
		FSolPropertyGenerator PropertyGenerator(this, ModuleBindingData, SemanticModule->GetModule());
		for (const uLang::CDataDefinition* DataDefinition : SemanticModule->GetModule()->GetDefinitionsOfKind<uLang::CDataDefinition>())
		{
			// Skip data definitions not part of the package (part of a partial module definition)
			if (DataDefinition->_EnclosingScope.GetPackage() != Package)
			{
				continue;
			}

			CreateDataProperty(ModuleBindingData, SemanticModule->GetModule(), PropertyGenerator, DataDefinition);
		}
	}

	return true;
}

namespace SolarisReflected
{
	// Number of values a Verse type stands for, as the UE side sees them: none for void, one per tuple element, else one.
	AUTORTFM_DISABLE static int32 CountElements(const uLang::CTypeBase* Type)
	{
		if (Type == nullptr)
		{
			return 0;
		}
		const uLang::CNormalType& NormalType = uLang::SemanticTypeUtils::Canonicalize(*Type).GetNormalType();
		if (NormalType.IsA<uLang::CVoidType>())
		{
			return 0;
		}
		if (const uLang::CTupleType* TupleType = NormalType.AsNullable<uLang::CTupleType>())
		{
			return TupleType->GetElements().Num();
		}
		return 1;
	}
}

bool FSolClassGenerator::BindReflectedFunctions(const uLang::CLogicalScope& Scope, FSolarisScopeBindingData* ScopeBindingData, const uLang::CAstPackage* Package)
{
	UClass* ReflectedClass = Cast<UClass>(ScopeBindingData->UEObject);
	const uLang::CUTF8String ImportName = FULangConversionUtils::FStringToULangStr(ScopeBindingData->ImportName);
	const bool bScopeIsModule = Scope.GetKind() == uLang::CScope::EKind::Module;

	for (const uLang::CFunction* SemanticFunction : GetSortedFunctionsFromScope(Scope))
	{
		if (SemanticFunction->IsBuiltIn() || SemanticFunction->GetPackage() != Package)
		{
			continue;
		}
		const uLang::CTypeBase* ReturnType = SemanticFunction->_Signature.GetReturnType();
		if (ReturnType && uLang::SemanticTypeUtils::IsAttributeType(ReturnType))
		{
			continue;
		}

		FSolarisFunctionBindingData& FuncBindingData = FunctionBindingDatas.FindOrAdd(FFunctionBindingKey{SemanticFunction, &SemanticFunction->_EnclosingScope});
		if (FuncBindingData.GetUEFunctionNullable() != nullptr)
		{
			// Already bound by a previous (incremental) build.
			continue;
		}

		const uLang::CAstNode* Locus = SemanticFunction->GetIrNode();
		const char* ScopeName = SemanticFunction->_EnclosingScope.GetScopeName().AsCString();

		if (!SemanticFunction->IsNative())
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The reflected type `%s` (`%s`) can only declare `<native>` functions, but `%s` has a Verse body.", ScopeName, ImportName.AsCString(), SemanticFunction->AsNameCString()) },
				{ Locus });
			return false;
		}
		if (ReflectedClass == nullptr)
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The reflected type `%s` (`%s`) is not a class and cannot declare the function `%s`.", ScopeName, ImportName.AsCString(), SemanticFunction->AsNameCString()) },
				{ Locus });
			return false;
		}

		const FName FunctionName(UTF8_TO_TCHAR(SemanticFunction->AsNameCString()));
		UFunction* Function = ReflectedClass->FindFunctionByName(FunctionName, EIncludeSuperFlag::IncludeSuper);
		if (Function == nullptr)
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The reflected type `%s` (`%s`) has no UFunction named `%s`.", ScopeName, ImportName.AsCString(), SemanticFunction->AsNameCString()) },
				{ Locus });
			return false;
		}
		// Only a Blueprint latent function is `<suspends>`: the call runs as a latent call task (SolarisLatentTask.h). Any
		// other UFunction returns when it returns.
		if (SemanticFunction->_Signature.GetEffects()[uLang::EEffect::suspends] != Verse::BPVerseInterop::IsLatentFunction(*Function))
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					SemanticFunction->_Signature.GetEffects()[uLang::EEffect::suspends]
						? uLang::CUTF8String("The reflected function `%s.%s` cannot be `<suspends>`: the UFunction is not latent.", ScopeName, SemanticFunction->AsNameCString())
						: uLang::CUTF8String("The reflected function `%s.%s` must be `<suspends>`: the UFunction is latent.", ScopeName, SemanticFunction->AsNameCString()) },
				{ Locus });
			return false;
		}
		if (bScopeIsModule != Function->HasAnyFunctionFlags(FUNC_Static))
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The reflected function `%s.%s` is declared %s, but the UFunction is %s.", ScopeName, SemanticFunction->AsNameCString(),
						bScopeIsModule ? "in a module (static)" : "as a class member", Function->HasAnyFunctionFlags(FUNC_Static) ? "static" : "an instance function") },
				{ Locus });
			return false;
		}
		const int32 NumVerseInputs = SolarisReflected::CountElements(SemanticFunction->_Signature.GetParamsType());
		const int32 NumVerseResults = SolarisReflected::CountElements(SemanticFunction->_Signature.GetReturnType());
		// Inputs and results (return value plus output parameters) of the UFunction, the split Verse::ScriptReflection
		// declares. A hidden parameter and a latent function's FLatentActionInfo parameter are not declared: the call
		// supplies them.
		const Verse::BPVerseInterop::FReflectedCallPlan Plan = Verse::BPVerseInterop::FReflectedCallPlan::Make(*Function);
		const int32 NumUEInputs = Plan.NumArguments;
		int32 NumUEResults = (Plan.ReturnProperty ? 1 : 0) + Plan.NumOutputs;
		if (SemanticFunction->_Signature.GetEffects()[uLang::EEffect::decides])
		{
			// The bool return value is the success flag of a `<decides>` function, not one of its results.
			const FProperty* ReturnProperty = Function->GetReturnProperty();
			if (ReturnProperty == nullptr || !ReturnProperty->IsA<FBoolProperty>())
			{
				Diagnostics->AppendGlitch(
					{ uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("The reflected function `%s.%s` is `<decides>` but the UFunction does not return bool.", ScopeName, SemanticFunction->AsNameCString()) },
					{ Locus });
				return false;
			}
			--NumUEResults;
		}
		if (NumVerseInputs != NumUEInputs || NumVerseResults != NumUEResults)
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The reflected function `%s.%s` declares %d parameter(s) and %d result(s) but the UFunction has %d input(s) and %d result(s) (return value and output parameters).",
						ScopeName, SemanticFunction->AsNameCString(), NumVerseInputs, NumVerseResults, NumUEInputs, NumUEResults) },
				{ Locus });
			return false;
		}

		FuncBindingData.bIsNative = true;
		FuncBindingData.bIsReflected = true;
		BindUEFunction(SemanticFunction, FuncBindingData, Function);
	}
	return true;
}

UFunction* FSolClassGenerator::FindReflectedOverriddenFunction(const uLang::CFunction* SemanticFunction) const
{
	const uLang::CDefinition& BaseDefinition = SemanticFunction->GetBaseOverriddenDefinition();
	if (&BaseDefinition == SemanticFunction || BaseDefinition.GetKind() != uLang::CDefinition::EKind::Function)
	{
		return nullptr;
	}
	const uLang::CFunction& BaseFunction = static_cast<const uLang::CFunction&>(BaseDefinition);
	const FSolarisFunctionBindingData* BaseBinding = FindBindingDataForFunction(&BaseFunction, &BaseFunction._EnclosingScope);
	return (BaseBinding && BaseBinding->bIsReflected) ? BaseBinding->GetUEFunctionNullable() : nullptr;
}

UFunction* FSolClassGenerator::FindOrCreateReflectedOverrideUFunction(const uLang::CFunction* SemanticFunction, FSolarisScopeBindingData* OwningClassBindingData, UFunction* ParentFunction)
{
	UVerseClass* OwningClass = CastChecked<UVerseClass>(OwningClassBindingData->UEObject);
	const uLang::CAstNode* FunctionLocusExpr = SemanticFunction->GetIrNode();
	const Verse::BPVerseInterop::FReflectedOverridePlan Plan = Verse::BPVerseInterop::FReflectedOverridePlan::Make(*ParentFunction);
	const FName FunctionName = Plan.Name;

	// An override that already exists (external unit, or a re-run over the same class) is simply reused.
	if (UFunction* ExistingFunction = OwningClass->FindFunctionByName(FunctionName, EIncludeSuperFlag::ExcludeSuper))
	{
		return ExistingFunction;
	}
	if (bCurrentCompilationUnitIsExternal)
	{
		AppendLinkerGlitch(SemanticFunction->AsNameCString(), "reflected override function", FunctionLocusExpr);
		return nullptr;
	}
	if (SemanticFunction->_Signature.GetEffects()[uLang::EEffect::suspends])
	{
		// A `<suspends>` override runs as a spawned task (see FindOrGenerateFunctionFromFunction): the engine's synchronous
		// call hands it its parameters but nothing could read a result. The semantic analyzer reports this first
		// (IsSuspendingOverrideOfHostProvidedFunction); this is the backstop.
		if (!Plan.CanBeSuspendsOverride())
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Unsupported,
					uLang::CUTF8String("Overriding the reflected function `%s` with a `<suspends>` function is not supported: `%s` has a return value or output parameters, and only a `void` UFunction without output parameters can be overridden with `<suspends>`.", SemanticFunction->AsNameCString(), SemanticFunction->AsNameCString()) },
				{ FunctionLocusExpr });
			return nullptr;
		}
	}

	return CreateFunctionWithParentShape(OwningClass, Plan, FunctionLocusExpr, SemanticFunction->_EnclosingScope.CanAccessEpicInternal());
}

UFunction* FSolClassGenerator::CreateFunctionWithParentShape(UVerseClass* OwningClass, const Verse::BPVerseInterop::FReflectedOverridePlan& Plan, const uLang::CAstNode* Locus, bool bCanAccessEpicInternal)
{
	UFunction* ParentFunction = Plan.Parent;
	UVerseFunction* NewFunction = NewObject<UVerseFunction>(OwningClass, Plan.Name, RF_Public);
	if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(NewFunction->GetOutermost()->GetFName()))
	{
		// Synthesized function with no semantic definition, so there's no Verse path to record
		NewFunction->SetVersePathRegistryPayloadAndPath(Payload, {});
	}
	GetUObjectGenerator().AddBindAndLinkTask(NewFunction, Verse::MakeDiagnosticLocus(Locus));

	// Mirror the parent's shape exactly, as the override plan describes it (FReflectedOverridePlan): the engine invokes
	// this by name through ProcessEvent with the parent's parameter buffer. The parameters are the parent's, in order and
	// with their flags; the link task lays them out (UFunction::InitializeDerivedMembers). The flags are the plan's: the
	// parent's event, Blueprint and net flags, and FUNC_HasOutParms from the parameters.
	NewFunction->SetSuperStruct(ParentFunction);
	NewFunction->ReturnValueOffset = MAX_uint16;
	NewFunction->FirstPropertyToInit = nullptr;
	{
		FSolPropertyGenerator PropertyGenerator(this, NewFunction, Locus);
		for (TFieldIterator<FProperty> ParamIt(ParentFunction, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			PropertyGenerator.Add(CastFieldChecked<FProperty>(FField::Duplicate(*ParamIt, NewFunction, ParamIt->GetFName())));
		}
	}
	NewFunction->FunctionFlags |= Plan.FunctionFlags;
	if (bCanAccessEpicInternal)
	{
		NewFunction->VerseFunctionFlags |= EVerseFunctionFlags::CanAccessEpicInternal;
	}
#if WITH_EDITOR
	NewFunction->SetMetaData(TEXT("ScriptNoExport"), TEXT("true"));  // Don't export to other scripting languages
#endif

	NewFunction->Next = OwningClass->Children;
	OwningClass->Children = NewFunction;
	OwningClass->AddFunctionToFunctionMap(NewFunction, NewFunction->GetFName());
	return NewFunction;
}

void FSolClassGenerator::StubUnimplementedReflectedInterfaceFunctions(const uLang::CClass* SemanticClass, FSolarisScopeBindingData* ClassBindingData)
{
	// A reflected interface the class adds is implemented by Verse code alone, so a native interface function the class
	// leaves unimplemented must not be reached: the engine would run the native thunk through a null interface pointer
	// (UFunction::Invoke, UObject::GetInterfaceAddress). As the Blueprint compiler does for the events a Blueprint leaves
	// out, each gets a function with the parent's shape and no bytecode, which ProcessEvent treats as doing nothing, so
	// the outputs keep what the caller initialized them to. An interface the superclass implements is its business.
	UVerseClass* OwningClass = CastChecked<UVerseClass>(ClassBindingData->UEObject);
	const uLang::TArray<uLang::CClass*> Inherited = SemanticClass->_Superclass ? SemanticClass->_Superclass->GetImplementedInterfaces() : uLang::TArray<uLang::CClass*>();
	for (const uLang::CClass* Interface : SemanticClass->_SuperInterfaces)
	{
		const FSolarisScopeBindingData* InterfaceBindingData = FindBindingDataForScope(Interface->_Generalized);
		const bool bInherited = Inherited.ContainsByPredicate([Interface](const uLang::CClass* Implemented) { return Implemented->_Generalized == Interface->_Generalized; });
		if (!IsReflectedBinding(InterfaceBindingData) || bInherited)
		{
			continue;
		}
		for (TFieldIterator<UFunction> FunctionIt(CastChecked<UClass>(InterfaceBindingData->UEObject), EFieldIterationFlags::IncludeSuper); FunctionIt; ++FunctionIt)
		{
			if (FunctionIt->HasAnyFunctionFlags(FUNC_Native) && OwningClass->FindFunctionByName(FunctionIt->GetFName(), EIncludeSuperFlag::ExcludeSuper) == nullptr)
			{
				CreateFunctionWithParentShape(OwningClass, Verse::BPVerseInterop::FReflectedOverridePlan::Make(**FunctionIt), ClassBindingData->DefinitionAstNode, SemanticClass->CanAccessEpicInternal());
			}
		}
	}
}

UFunction* FSolClassGenerator::FindOrGenerateFunctionForClass(const uLang::CFunction* SemanticFunction, const uLang::CScope* Scope, FSolarisScopeBindingData* OwningClassBindingData, const uint32_t PackageRevision, const FFunctionMap& UHTNativeFunctionMap)
{
	check(!SemanticFunction->HasAttributeClass(SemanticProgram->_intrinsicClass, *SemanticProgram));

	FSolarisFunctionBindingData& FuncBindingData = FunctionBindingDatas.FindOrAdd(FFunctionBindingKey{SemanticFunction, Scope});

	if (SemanticFunction->GetSignatureRevision() == PackageRevision)
	{
		if (ULANG_ENSURE(FuncBindingData.GetUEFunctionNullable()))
		{
			return FuncBindingData.GetCallTargetChecked();
		}
	}

	FuncBindingData.bIsNative = SemanticFunction->IsNative();

	UFunction* NewUEFunction = FindOrGenerateFunctionFromFunction(SemanticFunction, FuncBindingData, OwningClassBindingData, UHTNativeFunctionMap);
	if (!NewUEFunction)
	{
		return nullptr;
	}

	if (!bCurrentCompilationUnitIsExternal && OwningClassBindingData->ImportType == ESolarisImportType::Verse)
	{
		bNewFunctionsGenerated = true;

		if (const uLang::CFunction* PredictsFunc = SemanticFunction->GetPredictsCoercedOriginalFunction())
		{
			if (UVerseClass* Class = Cast<UVerseClass>(OwningClassBindingData->UEObject))
			{
				Class->PredictsFunctionNames.Add(NewUEFunction->GetFName());
			}
			else
			{
				Diagnostics->AppendGlitch(
					{
						uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("Class binding data contains a non-UVerseClass UE object.")
					},
					{ SemanticFunction->GetIrNode() }
				);
			}
		}

		// Make the function blueprintcallable but for internal use only. This is to support the VUI prototype without exposing Solaris directly to blueprint users.
		// A longer term solution may be needed. It may be possible fo the VUI "blueprint" to customize some aspect of FKCHandler_CallFunction::CheckIfFunctionIsCallable
		// to allow non FUNC_BlueprintCallable to be called from the VUI system.
		NewUEFunction->FunctionFlags |= FUNC_BlueprintCallable;
#if WITH_METADATA
		NewUEFunction->SetMetaData("BlueprintInternalUseOnly", TEXT("true"));
#endif
	}

	return NewUEFunction;
}

UFunction* FSolClassGenerator::FindOrGenerateFunctionFromFunction(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, FSolarisScopeBindingData* OwningClassBindingData, const FFunctionMap& UHTNativeFunctionMap)
{
	// Validation of input parameters
	check(OwningClassBindingData && OwningClassBindingData->UEObject);

	// Two kinds of function are reached through an entry stub in front of the Verse function (FSolarisFunctionBindingData::EEntryStubKind):
	//
	// A Verse override of a reflected UFunction is reached two ways: by the engine's name-based dispatch (ProcessEvent,
	// FindFunction), which expects the parent's name and parameter layout, and by Verse code through the binding, which
	// expects a Verse function (its argument tuple, its result). So it is two UFunctions: the Verse function, generated
	// like any other under a name of its own, and the override UFunction with the parent's name and shape, whose bytecode converts
	// the parameters, calls the Verse function and converts the results back (FCodeGenerator::EmitReflectedOverride).
	// For a `<suspends>` override the Verse function is the coroutine's task-init function and the override UFunction's body is
	// `spawn{ Body(Argument) }`, which the semantic analyzer admits only for a `void` parent (IsSuspendingOverrideOfHostProvidedFunction).
	//
	// A `<suspends>` RPC (CSemanticProgram::IsRpcCoroutine) is called like a plain function (the analyzer types the call synchronous)
	// and the engine routes it by the `@rpc_*` flags, which need a plain `void` UFunction. So the Verse function is the coroutine's
	// task-init function `$Task`, and the stub under the method's ordinary mangled name takes the plain calling convention (one
	// `Argument` parameter, no result), carries the `@rpc_*` flags, and spawns the task (FCodeGenerator::EmitRpcEntryStub). The stub
	// is what the class-level consumers get (the display-name map, the attribute handlers), while the binding's `UEFunction` stays the
	// task-init function so the coroutine's codegen is unchanged.
	UFunction* ReflectedParent = FindReflectedOverriddenFunction(SemanticFunction);
	const bool bRpcCoroutine = ReflectedParent == nullptr && SemanticProgram->IsRpcCoroutine(*SemanticFunction);
	if (ReflectedParent == nullptr && !bRpcCoroutine)
	{
		return FindOrGenerateVerseFunction(SemanticFunction, FuncBindingData, OwningClassBindingData, UHTNativeFunctionMap);
	}
	UFunction* VerseFunction = FindOrGenerateVerseFunction(SemanticFunction, FuncBindingData, OwningClassBindingData, UHTNativeFunctionMap, /*bHasEntryStub*/ true);
	if (VerseFunction == nullptr || (SemanticFunction->_Signature.GetEffects()[uLang::EEffect::suspends] && !FuncBindingData.TaskClass.IsSet()))
	{
		return nullptr;
	}
	if (bRpcCoroutine)
	{
		FuncBindingData.EntryStubFunction = FindOrCreateRpcEntryStub(SemanticFunction, FuncBindingData, OwningClassBindingData);
		if (FuncBindingData.EntryStubFunction == nullptr)
		{
			return nullptr;
		}
		FuncBindingData.EntryStubKind = FSolarisFunctionBindingData::EEntryStubKind::RpcCoroutine;
		return FuncBindingData.EntryStubFunction;
	}
	FuncBindingData.EntryStubFunction = FindOrCreateReflectedOverrideUFunction(SemanticFunction, OwningClassBindingData, ReflectedParent);
	if (FuncBindingData.EntryStubFunction == nullptr)
	{
		return nullptr;
	}
	FuncBindingData.EntryStubKind = FSolarisFunctionBindingData::EEntryStubKind::ReflectedOverride;
	return VerseFunction;
}

UFunction* FSolClassGenerator::FindOrCreateRpcEntryStub(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, FSolarisScopeBindingData* OwningClassBindingData)
{
	UVerseClass* OwningClass = CastChecked<UVerseClass>(OwningClassBindingData->UEObject);
	const uLang::CAstNode* FunctionLocusExpr = SemanticFunction->GetIrNode();

	FName OldMangledName, NewMangledName;
	GetMangledNamesForFunction(OldMangledName, NewMangledName, SemanticFunction, OwningClassBindingData, Diagnostics);

	// A stub that already exists (external unit, or a re-run over the same class) is simply reused.
	UFunction* ExistingFunction = OwningClass->FindFunctionByName(NewMangledName, EIncludeSuperFlag::ExcludeSuper);
	if (!ExistingFunction && bCurrentCompilationUnitIsExternal)
	{
		ExistingFunction = OwningClass->FindFunctionByName(OldMangledName, EIncludeSuperFlag::ExcludeSuper);
	}
	if (ExistingFunction)
	{
		return ExistingFunction;
	}
	if (bCurrentCompilationUnitIsExternal)
	{
		AppendLinkerGlitch(SemanticFunction->AsNameCString(), "rpc entry stub function", FunctionLocusExpr);
		return nullptr;
	}

	// The shape of an ordinary non-suspending `void` Verse method (FindOrGenerateVerseFunction): one `Argument` parameter, no
	// result, so Verse call sites and the `@rpc_*` attribute handler see a plain function. An override in a subclass gets the
	// same name, so by-name dispatch stays virtual.
	UVerseFunction* NewFunction = NewObject<UVerseFunction>(OwningClass, NewMangledName, RF_Public);
	ULANG_ASSERTF(NewFunction->GetOwnerClass()->GetClass()->IsChildOf<UVerseClass>(), "Only UVerseClass types should contain UFunctions from Verse code.");
	if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(NewFunction->GetOutermost()->GetFName()))
	{
		// Synthesized function with no semantic definition, so there's no Verse path to record
		NewFunction->SetVersePathRegistryPayloadAndPath(Payload, {});
	}
	GetUObjectGenerator().AddBindAndLinkTask(NewFunction, Verse::MakeDiagnosticLocus(FunctionLocusExpr));
	NewFunction->SetSuperStruct(nullptr);
	NewFunction->ReturnValueOffset = MAX_uint16;
	NewFunction->FirstPropertyToInit = nullptr;
	NewFunction->FunctionFlags |= FUNC_Public;
	if (SemanticFunction->DerivedAccessLevel()._Kind == uLang::SAccessLevel::EKind::Public)
	{
		NewFunction->VerseFunctionFlags |= EVerseFunctionFlags::AccessibleFromEngineGameplay;
	}
	if (SemanticFunction->_EnclosingScope.CanAccessEpicInternal())
	{
		NewFunction->VerseFunctionFlags |= EVerseFunctionFlags::CanAccessEpicInternal;
	}
	{
		FSolPropertyGenerator PropertyGenerator(this, NewFunction, FunctionLocusExpr);
		PropertyGenerator.Add("Argument", SemanticFunction->_Signature.GetParamsType(), CPF_Parm);
	}
#if WITH_EDITOR
	NewFunction->SetMetaData(TEXT("ScriptNoExport"), TEXT("true"));  // Don't export to other scripting languages
#endif

	NewFunction->Next = OwningClass->Children;
	OwningClass->Children = NewFunction;
	OwningClass->AddFunctionToFunctionMap(NewFunction, NewFunction->GetFName());
	return NewFunction;
}

UFunction* FSolClassGenerator::FindOrGenerateVerseFunction(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, FSolarisScopeBindingData* OwningClassBindingData, const FFunctionMap& UHTNativeFunctionMap, bool bHasEntryStub)
{
	UVerseClass* OwningClass = CastChecked<UVerseClass>(OwningClassBindingData->UEObject);
	const uLang::CAstNode* FunctionLocusExpr = SemanticFunction->GetIrNode();

	FName OldMangledName, NewMangledName;
	GetMangledNamesForFunction(OldMangledName, NewMangledName, SemanticFunction, OwningClassBindingData, Diagnostics);
	if (bHasEntryStub)
	{
		// The looked-up name belongs to the entry stub: the reflected parent's name for the override UFunction the engine dispatches
		// to (FindOrCreateReflectedOverrideUFunction), which for a parameterless function is the bare mangled name itself, or the
		// mangled name for a `<suspends>` RPC's stub (FindOrCreateRpcEntryStub). So the Verse function takes a name no encoded Verse
		// identifier can produce (Verse::Names::VerseFuncToUEName only emits letters, digits and `_`): `$Impl`, or `$Task` for
		// a coroutine's task-init function. Verse callers reach it by this name through the binding (EmitIdentifierFunction;
		// an RPC's callers go to the stub instead), and a further override in a subclass gets the same name, so by-name
		// dispatch stays virtual.
		NewMangledName = FName(*(NewMangledName.ToString() + (SemanticFunction->_Signature.GetEffects()[uLang::EEffect::suspends] ? TEXT("$Task") : TEXT("$Impl"))));
		OldMangledName = NewMangledName;
	}

	// Native methods are required to implement the prototype of the base
	// overridden definition - i.e., the type-erased form of the root-most
	// method signature.
	const uLang::SSignature& Signature = FuncBindingData.bIsNative?
		SemanticFunction->GetBaseOverriddenDefinition().GetPrototypeDefinition()->_Signature :
		SemanticFunction->_Signature;

	FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(FunctionLocusExpr);

	const uLang::CTypeBase* ReturnType = SemanticFunction->HasAttributeClass(SemanticProgram->_constructorClass, *SemanticProgram)?
		&SemanticProgram->_voidType :
		Signature.GetReturnType();

	const uLang::CTypeBase* FallibleResultType = Signature.GetEffects()[uLang::EEffect::decides]
		? &SemanticProgram->GetOrCreateOptionType(ReturnType)
		: ReturnType;

	// Is this function on _the_ `task` class itself?
	const uLang::CClass* SemanticTaskClass = SemanticProgram->GetTaskClass();
	bool bFunctionIsOnTaskClass = SemanticTaskClass && SemanticFunction->IsSameOrChildOf(SemanticTaskClass);

	// Do any validation that the function is proper based on the import status
	if (!ValidateFunction(SemanticFunction, NewMangledName, FunctionLocusExpr, Signature, FallibleResultType, OwningClassBindingData, UHTNativeFunctionMap))
	{
		return nullptr;
	}

	// Construct the UFunction(s)
	if (Signature.GetEffects()[uLang::EEffect::suspends])
	{
		// Create class for the task of this coroutine
		TCHAR NameString[NAME_SIZE];
		NewMangledName.GetPlainNameString(NameString);
		FString TaskUClassStr = Verse::FPackageName::GetTaskUClassName(*OwningClass, NameString);
		FVerseTaskClassBinding TaskClassBinding;
		TaskClassBinding.DefinitionAstNode = FunctionLocusExpr;
		UVerseClass* TaskClass = nullptr;
		FindOrCreateType(&TaskClassBinding, (void*)nullptr, OwningClass->GetOutermost(), *TaskUClassStr, TaskClass);
		if (!TaskClass)
		{
			return nullptr;
		}
		TaskClass->SolClassFlags |= VCLASS_InternalCodegen;
		UVerseFunction* UpdateFunction;
		if (!bCurrentCompilationUnitIsExternal)
		{
			if (!bFunctionIsOnTaskClass)
			{
				OwningClass->TaskClasses.Add(TaskClass);
			}

			// Note!!! - The order of these must match the context structure generated by VNI at
			// FNativeInterfaceWriter::WriteCoroutineTask() in VerseNativeInterfaceGen\Private\NativeInterfaceWriter.cpp
			{
				FSolPropertyGenerator PropertyGenerator(this, TaskClass, FunctionLocusExpr);

				// Append implicit "_Self" parameter if it is an instance coroutine
				if (SemanticFunction->IsInstanceMember())
				{
					FObjectProperty* ContextProperty = PropertyGenerator.Add(new FObjectProperty(TaskClass, ContextSelfName));
					ContextProperty->PropertyFlags |= CPF_Parm;
					ContextProperty->SetPropertyClass(OwningClass);
				}

				// Reflect the coroutine's Verse parameters
				TaskClassBinding.ParmProperty = PropertyGenerator.Add("Argument", Signature.GetParamsType(), CPF_Parm);

				// Reflect return value if present
				if (!FallibleResultType->GetNormalType().IsA<uLang::CVoidType>())
				{
					PropertyGenerator.Add("_RetVal", FallibleResultType, CPF_Parm | CPF_ReturnParm | CPF_OutParm);
				}
			}

			{
				UField::FLinkedListBuilder FunctionListBuilder(ToRawPtr(MutableView(TaskClass->Children)));

				// Create Update function
				UpdateFunction = NewObject<UVerseFunction>(TaskClass, "Update", RF_Public);
				ULANG_ASSERTF(UpdateFunction->GetOwnerClass()->GetClass()->IsChildOf<UVerseClass>(), "Only UVerseClass types should contain UFunctions from Verse code.");
				// Store a reference to the payload so the package's paths are unregistered when this function is collected
				if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(UpdateFunction->GetOutermost()->GetFName()))
				{
					// The task's Update method represents the coroutine's body, so give it the coroutine's Verse path.
					CastChecked<UVerseFunction>(UpdateFunction)->SetVersePathRegistryPayloadAndPath(Payload, SemanticFunction->GetVersePath());
				}

				GetUObjectGenerator().AddBindAndLinkTask(UpdateFunction, Locus);
				UpdateFunction->SetSuperStruct(nullptr);
				UpdateFunction->ReturnValueOffset = MAX_uint16;
				UpdateFunction->FirstPropertyToInit = nullptr;
				UpdateFunction->FunctionFlags |= FUNC_Public | FUNC_HasOutParms;

				if (SemanticFunction->_EnclosingScope.CanAccessEpicInternal())
				{
					UpdateFunction->VerseFunctionFlags |= EVerseFunctionFlags::CanAccessEpicInternal;
				}
#if WITH_EDITOR
				UpdateFunction->SetMetaData(TEXT("ScriptNoExport"), TEXT("true"));  // Don't export to other scripting languages
#endif

				// If the function is an async native, the update function is native but the init function is not.
				if (FuncBindingData.bIsNative)
				{
					if (OwningClassBindingData->ImportType != ESolarisImportType::UHT)
					{
						// The `FUNC_Native` flag cannot be set before binding. `UFunction::Bind` is sensitive to this flag.
						GetUObjectGenerator().AddMarkFunctionNativeTask(UpdateFunction);
					}
					else
					{
						UpdateFunction->FunctionFlags |= FUNC_Native;
						UpdateFunction->VerseFunctionFlags |= EVerseFunctionFlags::UHTTaskUpdate;
					}
				}

				// Create function's signature (no parameters, only return value)
				FSolPropertyGenerator PropertyGenerator(this, UpdateFunction, FunctionLocusExpr);
				PropertyGenerator.Add("RetVal", SemanticProgram->_intType, CPF_Parm | CPF_ReturnParm | CPF_OutParm);

				// Add the function to the class's field list and function map
				FunctionListBuilder.AppendNoTerminate(*UpdateFunction);				
				TaskClass->AddFunctionToFunctionMap(UpdateFunction, UpdateFunction->GetFName());
			}
		}
		else
		{
			UpdateFunction = FindObject<UVerseFunction>(TaskClass, TEXT("Update"));
			if (!UpdateFunction)
			{
				// Report error if not found, then create new function
				AppendLinkerGlitch("Update", "function", SemanticFunction->GetIrNode());
				return nullptr;
			}
		}

		// Set up the binding data for the task class.
		TaskClassBinding.UEObject = TaskClass;
		TaskClassBinding.TaskUpdateFunction = UpdateFunction;
		FuncBindingData.TaskClass.Emplace(MoveTemp(TaskClassBinding));
	}

	// Does this function already exist?
	UFunction* ExistingFunction = OwningClass->FindFunctionByName(NewMangledName, EIncludeSuperFlag::ExcludeSuper);

	if (bCurrentCompilationUnitIsExternal)
	{
		if (!ExistingFunction)
		{
			ExistingFunction = OwningClass->FindFunctionByName(OldMangledName, EIncludeSuperFlag::ExcludeSuper);
		}

		BindUEFunction(SemanticFunction, FuncBindingData, ExistingFunction);
		return ExistingFunction;
	}

	if (ExistingFunction != nullptr)
	{
		// we can validly hit this case in a situation where the static analyzer determined
		// that an extra function of the same name is needed for coercion purposes. for example,
		// when a child class overrides a base class function, but the effects differ, there are
		// semantically two functions, but on the backend we can use the same function definition
		// to execute both cases, and we don't currently include the effects in the mangled name
		// of the function, so if we hit this case then it is totally correct to just return the
		// function we just found

		BindUEFunction(SemanticFunction, FuncBindingData, ExistingFunction);
		return ExistingFunction;
	}

	UVerseFunction* NewFunction = NewObject<UVerseFunction>(OwningClass, NewMangledName, RF_Public);
	ULANG_ASSERTF(NewFunction->GetOwnerClass()->GetClass()->IsChildOf<UVerseClass>(), "Only UVerseClass types should contain UFunctions from Verse code.");

	// Store reference to VersePathPayload so that we may tie the payload lifetime to this object, as well as lookup this object's registry data at runtime
	if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(NewFunction->GetOutermost()->GetFName()))
	{
		NewFunction->SetVersePathRegistryPayloadAndPath(Payload, SemanticFunction->GetVersePath());
	}

	GetUObjectGenerator().AddBindAndLinkTask(NewFunction, Locus);

	// UFunction property initialization to the defaults
	NewFunction->SetSuperStruct(nullptr);
	NewFunction->ReturnValueOffset = MAX_uint16;
	NewFunction->FirstPropertyToInit = nullptr;

	// Handle function flags.  For right now, make it callable
	NewFunction->FunctionFlags |= FUNC_Public;
	if (!SemanticFunction->IsInstanceMember())
	{
		NewFunction->FunctionFlags |= FUNC_Static;
	}

	// This function can be called from gameplay systems if it's public.
	if (SemanticFunction->DerivedAccessLevel()._Kind == uLang::SAccessLevel::EKind::Public)
	{
		NewFunction->VerseFunctionFlags |= EVerseFunctionFlags::AccessibleFromEngineGameplay;
	}

	if (SemanticFunction->_EnclosingScope.CanAccessEpicInternal())
	{
		NewFunction->VerseFunctionFlags |= EVerseFunctionFlags::CanAccessEpicInternal;
	}

	if (const uLang::CFunction* OriginalFunction = SemanticFunction->GetCoercedOriginalFunction())
	{
		FName OriginalOldName{};
		FName OriginalNewName{};
		GetMangledNamesForFunction(
			OriginalOldName, OriginalNewName, OriginalFunction, OwningClassBindingData, Diagnostics);
		NewFunction->CoercedOriginalName = OriginalNewName;
	}

	// If it's an async function, prepend parameters for the caller resume state.
	// Note: these parameters need to be kept in sync with the signature UFunction generated for the FDelegateProperty of an async function type.
	{
		FSolPropertyGenerator PropertyGenerator(this, NewFunction, FunctionLocusExpr);
		if (Signature.GetEffects()[uLang::EEffect::suspends])
		{
			ULANG_ASSERTF(SemanticTaskClass, "Missing task type");
			PropertyGenerator.Add("CallingTask", SemanticTaskClass, CPF_Parm);
			PropertyGenerator.Add("CallerResumeState", SemanticProgram->_intType, CPF_Parm);
			PropertyGenerator.Add("CallerCancelState", SemanticProgram->_intType, CPF_Parm);
			FuncBindingData.ParmProperty = PropertyGenerator.Add("Argument", Signature.GetParamsType(), CPF_Parm);
			PropertyGenerator.Add("RetVal", SemanticProgram->InstantiateTaskType(FallibleResultType), CPF_Parm | CPF_ReturnParm | CPF_OutParm);
			NewFunction->FunctionFlags |= FUNC_HasOutParms;
		}
		else
		{
			FuncBindingData.ParmProperty = PropertyGenerator.Add("Argument", Signature.GetParamsType(), CPF_Parm);
			// Append argument properties required by constructor functions
			if (SemanticFunction->HasAttributeClass(SemanticProgram->_constructorClass, *SemanticProgram))
			{
				check(!Signature.GetEffects()[uLang::EEffect::suspends]);
				FProperty* InstancingGraphParmProperty = PropertyGenerator.Add(new FUInt64Property(
					NewFunction,
					"InstancingGraph"));
				InstancingGraphParmProperty->PropertyFlags = CPF_Parm;
				FuncBindingData.InstancingGraphParmProperty = InstancingGraphParmProperty;
				FuncBindingData.CurrentlyInstantiatedObjectParmProperty = PropertyGenerator.Add("CurrentlyInstantiatedObject", Signature.GetReturnType(), CPF_Parm);
			}
			// Return the function's return type, wrapped in a TOptional if the function is fallible.
			if (!FallibleResultType->GetNormalType().IsA<uLang::CVoidType>())
			{
				PropertyGenerator.Add("RetVal", FallibleResultType, CPF_Parm | CPF_ReturnParm | CPF_OutParm);
				NewFunction->FunctionFlags |= FUNC_HasOutParms;
			}
		}
	}

#if WITH_EDITOR
	NewFunction->SetMetaData(TEXT("ScriptNoExport"), TEXT("true"));  // Don't export to other scripting languages
#endif

	// If we are a UHT function, then we need to set native now so that we link the function address
	bool bMarkAsNative = !Signature.GetEffects()[uLang::EEffect::suspends] && FuncBindingData.bIsNative;
	if (bMarkAsNative && OwningClassBindingData->ImportType == ESolarisImportType::UHT)
	{
		NewFunction->FunctionFlags |= FUNC_Native;
	}

	// Add the function to the class's field list and function map
	NewFunction->Next = OwningClass->Children;
	OwningClass->Children = NewFunction;
	OwningClass->AddFunctionToFunctionMap(NewFunction, NewFunction->GetFName());
	// Don't need to link the class (yet), that's done at the very end, by FSolClassGenerator()

	// Mark non-async functions native; the equivalent for async functions is done above.
	if (!Signature.GetEffects()[uLang::EEffect::suspends] && FuncBindingData.bIsNative && OwningClassBindingData->ImportType != ESolarisImportType::UHT)
	{
		// The `FUNC_Native` flag cannot be set before binding. `UFunction::Bind` is sensitive to this flag.
		GetUObjectGenerator().AddMarkFunctionNativeTask(NewFunction);
	}

	BindUEFunction(SemanticFunction, FuncBindingData, NewFunction);
	return NewFunction;
}

void FSolClassGenerator::BindUEFunction(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, UFunction* NewUEFunction)
{
	UFunction* OldUEFunction = FuncBindingData.GetUEFunctionNullable();
	if (OldUEFunction == NewUEFunction)
	{
		return;
	}

	if (OldUEFunction)
	{
		if (FBoundFunctionInfo* OldInfo = FunctionsByUEFunction.Find(OldUEFunction))
		{
			OldInfo->Functions.RemoveSingle(SemanticFunction);
			OldInfo->FirstRoot = nullptr;
		}
	}

	FuncBindingData.SetUEFunction(NewUEFunction);

	if (NewUEFunction)
	{
		FunctionsByUEFunction.FindOrAdd(NewUEFunction).Functions.Add(SemanticFunction);
	}
}

bool FSolClassGenerator::ValidateFunction(const uLang::CFunction* SemanticFunction, FName MangledName, const uLang::CAstNode* FunctionLocusExpr, const uLang::SSignature& Signature,
	const uLang::CTypeBase* FallibleResultType, FSolarisScopeBindingData* OwningClassBindingData, const FFunctionMap& UHTNativeFunctionMap)
{
	// Do any validation that the function is proper based on the import status
	switch (OwningClassBindingData->ImportType)
	{
	case ESolarisImportType::Verse:
		break;

	case ESolarisImportType::UHT:
	{
		if (!SemanticFunction->IsNative() && !SemanticFunction->HasAttributeClass(SemanticProgram->_nativeCallClass, *SemanticProgram))
		{
			return true;
		}

		if (SemanticFunction->HasAttributeClass(SemanticProgram->_constructorClass, *SemanticProgram))
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The native type: `%s(%s)` defines a constructor which isn't allowed. Place all construction needs in the native implementation", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
						FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString()) },
				{ FunctionLocusExpr });
			return false;
		}

		UVerseFunction* const* NativeFunction = UHTNativeFunctionMap.Find(MangledName);
		if (NativeFunction == nullptr)
		{
			uLang::CUTF8String VerseName = SemanticFunction->GetDecoratedName(static_cast<uint16_t>(uLang::EFunctionStringFlag::QualifiedVersion2));
			FString NewMangledString2 = Verse::Names::VerseFuncToUEName(FULangConversionUtils::ULangStrToFString(VerseName));
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The native type: `%s(%s)` defines a function `%s(%s)` which isn't present in the native class", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
						FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString(), VerseName.AsCString()) },
				{ FunctionLocusExpr });
			return false;
		}

		const FProperty* ReturnProperty = (*NativeFunction)->GetReturnProperty();
		bool bIsIncompleteReturn = false;
		if (ReturnProperty != nullptr)
		{
			if (const FEnumProperty* AsEnumProperty = CastField<FEnumProperty>(ReturnProperty))
			{
				bIsIncompleteReturn = AsEnumProperty->GetEnum() == StaticEnum<EVerseNativeCallResult>();
			}
		}

		// Like VNI (FNativeInterfaceWriter) and UHT, the native function has one argument per parameter definition.  The definitions
		// flatten tuple patterns and the argument group of extension methods, so they don't match the elements of the params type
		// (for example, (Rotation:rotation).GetAngleRadians() has the params type tuple(rotation, tuple()) but one argument).
		const FProperty* FunctionProperty = CastField<const FProperty>((*NativeFunction)->PropertyLink);
		const int ParamCount = Signature.NumParams();
		for (const uLang::CDataDefinition* ParamDefinition : Signature.GetParams())
		{
			// Like VNI (FNativeInterfaceWriter::WriteParamStr), an implicit type parameter has its positive type, and a parameter with a
			// default value is optional
			const uLang::CTypeBase* ParamType = ParamDefinition->_ImplicitParam ? ParamDefinition->_ImplicitParam->GetPositiveType() : ParamDefinition->GetType();
			auto* ParamNode = ParamDefinition->GetIrNode();
			if (ParamNode && ParamNode->Value())
			{
				ParamType = &SemanticProgram->GetOrCreateOptionType(ParamType);
			}
			const uLang::CTypeBase& ParamCanonicalType = uLang::SemanticTypeUtils::Canonicalize(*ParamType);
			if (!ValidateFunctionParameter(SemanticFunction, OwningClassBindingData, &ParamCanonicalType, FunctionProperty, ParamCount))
			{
				return false;
			}
			FunctionProperty = CastField<const FProperty>(FunctionProperty->Next);
		}

		// Like VNI and UHT (UhtFunction.VerseIncompleteResultArgument), a verse_callable function with an incomplete result (a structure
		// or a container of structures) can also return void and take the result as its last argument, by non-const reference.  The
		// argument is an output parameter (the functions UHT generates for modules don't mark it as a reference parameter).
		const bool bIsIncompleteResultArgument = !bIsIncompleteReturn
			&& ReturnProperty == nullptr
			&& SemanticFunction->IsNative()
			&& FallibleResultType != nullptr
			&& !FallibleResultType->GetNormalType().IsA<uLang::CVoidType>()
			&& FunctionProperty != nullptr
			&& FunctionProperty->Next == nullptr
			&& FunctionProperty->HasAnyPropertyFlags(CPF_OutParm)
			&& !FunctionProperty->HasAnyPropertyFlags(CPF_ConstParm | CPF_ReturnParm);

		// Verify we have validated all the expected properties
		if ((!bIsIncompleteReturn && !bIsIncompleteResultArgument && FunctionProperty != ReturnProperty) || (bIsIncompleteReturn && (FunctionProperty == nullptr || FunctionProperty->Next != ReturnProperty)))
		{
			Diagnostics->AppendGlitch(
				{ uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("The native type: `%s(%s)` defines a function `%s` which doesn't have the required %d parameters", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
						FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString(), ParamCount) },
				{ FunctionLocusExpr });
			return false;
		}

		// Validate the return value.  If we are working with an incomplete return, then the FunctionProperty will not be the same as ReturnProperty
		if (FallibleResultType != nullptr && !FallibleResultType->GetNormalType().IsA<uLang::CVoidType>())
		{
			if (FunctionProperty == nullptr)
			{
				Diagnostics->AppendGlitch(
					{ uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("The native type: `%s(%s)` defines a function `%s` which doesn't have the required return value", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
							FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString()) },
					{ FunctionLocusExpr });
				return false;
			}

			Verse::FPropertyGenerator Generator(this, &GetBuildParams(), FunctionLocusExpr);
			if (!Generator.ValidateProperty(FunctionProperty->GetFName(), FallibleResultType, FunctionProperty, true))
			{
				Diagnostics->AppendGlitch(
					{ uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("The native type: `%s(%s)` defines a function `%s` where the return value isn't the expected type", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
							FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString()) },
					{ FunctionLocusExpr });
				return false;
			}
		}
		else
		{
			if (FunctionProperty != nullptr)
			{
				Diagnostics->AppendGlitch(
					{ uLang::EDiagnostic::ErrAssembler_Internal,
						uLang::CUTF8String("The native type: `%s(%s)` defines a function `%s` which has an unexpected return value", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
							FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString()) },
					{ FunctionLocusExpr });
				return false;
			}
		}
	}
	break;

	case ESolarisImportType::Script:
		Diagnostics->AppendGlitch(
			{ uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The imported type: `%s(%s)` contains the function `%s` which isn't allowed", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
					FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString()) },
			{ FunctionLocusExpr });
		return false;

	default:
		check(false);
	}
	return true;
}

bool FSolClassGenerator::ValidateFunctionParameter(const uLang::CFunction* SemanticFunction, FSolarisScopeBindingData* OwningClassBindingData, const uLang::CTypeBase* ArgType, const FProperty* FunctionProperty, int ArgCount) const
{
	if (FunctionProperty == nullptr || FunctionProperty->HasAnyPropertyFlags(CPF_ReturnParm))
	{
		Diagnostics->AppendGlitch(
			{ uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The native type: `%s(%s)` defines a function `%s` which doesn't have the required %d parameters", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
					FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString(), ArgCount) },
			{ SemanticFunction->GetIrNode() });
		return false;
	}

	// FIX GetFName
	Verse::FPropertyGenerator Generator(this, &GetBuildParams(), SemanticFunction->GetIrNode());
	if (!Generator.ValidateProperty(FunctionProperty->GetFName(), ArgType, FunctionProperty, true))
	{
		Diagnostics->AppendGlitch(
			{ uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The native type: `%s(%s)` defines a function `%s` where the '%s' parameter isn't the expected type", SemanticFunction->_EnclosingScope.GetScopeName().AsCString(),
					FULangConversionUtils::FStringToULangStr(OwningClassBindingData->ImportName).AsCString(), SemanticFunction->AsNameCString(), *FunctionProperty->GetName()) },//FIXNAME
			{ SemanticFunction->GetIrNode() });
		return false;
	}
	return true;
}

UFunction* FSolClassGenerator::FindOrCreateClassFunction(UClass* UeClass, FName ClassFunctionName)
{
	if (bCurrentCompilationUnitIsExternal)
	{
		return FindObjectFast<UFunction>(UeClass, ClassFunctionName);
	}
	UFunction* ClassFunction = NewObject<UVerseFunction>(UeClass, ClassFunctionName, RF_Public);
	ULANG_ASSERTF(ClassFunction->GetOwnerClass()->GetClass()->IsChildOf<UVerseClass>(), "Only UVerseClass types should contain UFunctions from Verse code.");

	// Store a reference to the payload so the package's paths are unregistered when this function is collected
	if (UE::VersePathRegistry::UVersePathRegistryPayload* Payload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(ClassFunction->GetOutermost()->GetFName()))
	{
		// There's no semantic definition here, so there's no Verse path to record 
		CastChecked<UVerseFunction>(ClassFunction)->SetVersePathRegistryPayloadAndPath(Payload, {});
	}

	ClassFunction->Next = UeClass->Children;
	UeClass->Children = ClassFunction;
	UeClass->AddFunctionToFunctionMap(ClassFunction, ClassFunctionName);
	return ClassFunction;
}

bool FSolClassGenerator::FindOrCreateInitFunctionForCDO(FSolarisScopeBindingData* ScopeBindingData)
{
	UClass* UeClass = CastChecked<UClass>(ScopeBindingData->UEObject);
	check(!ScopeBindingData->InitCDOOrStructFactoryFunction);
	
	// Create a CDO init function.
	UFunction* InitCDOOrStructFactoryFunction = FindOrCreateClassFunction(UeClass, UVerseClass::InitCDOFunctionName);
	if (!InitCDOOrStructFactoryFunction)
	{
		AppendLinkerGlitch(*FULangConversionUtils::FNameToULangStr(UVerseClass::InitCDOFunctionName), "function", ScopeBindingData->DefinitionAstNode);
		return false;
	}

	ScopeBindingData->InitCDOOrStructFactoryFunction = InitCDOOrStructFactoryFunction;
	if (bCurrentCompilationUnitIsExternal)
	{
		return true;
	}
	FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(ScopeBindingData->DefinitionAstNode);
	GetUObjectGenerator().AddBindAndLinkTask(InitCDOOrStructFactoryFunction, Locus);

	// Register the CDO init function
	UObjectGenerator.SetInitCDOFunction(ScopeBindingData->UEObject, ScopeBindingData->InitCDOOrStructFactoryFunction);
	return true;
}

bool FSolClassGenerator::FindOrCreateBlockFunctionForInstance(FSolarisScopeBindingData* ScopeBindingData)
{
	UVerseClass* Class = CastChecked<UVerseClass>(ScopeBindingData->UEObject);
	check(!ScopeBindingData->BlockFunction);

	// Create an instance `block` function.
	static const char* BlockNameStr = "$Block";
	static const FName BlockName(BlockNameStr);
	UFunction* BlockFunction = FindOrCreateClassFunction(Class, BlockName);
	if (!BlockFunction)
	{
		AppendLinkerGlitch(BlockNameStr, "function", ScopeBindingData->DefinitionAstNode);
		return false;
	}
	ScopeBindingData->BlockFunction = BlockFunction;
	if (bCurrentCompilationUnitIsExternal)
	{
		return true;
	}
	FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(ScopeBindingData->DefinitionAstNode);
	GetUObjectGenerator().AddBindAndLinkTask(BlockFunction, Locus);
	return true;
}

bool FSolClassGenerator::FindOrCreateInitFunctionForInstance(FSolarisScopeBindingData* ScopeBindingData)
{
	UVerseClass* UeClass = CastChecked<UVerseClass>(ScopeBindingData->UEObject);
	check (!ScopeBindingData->InitInstanceFunction);

	// Create an instance init function.
	static const char* InitInstanceNameStr = "$InitInstance";
	static const FName InitInstanceName(InitInstanceNameStr);
	UFunction* InitInstanceFunction = FindOrCreateClassFunction(UeClass, InitInstanceName);
	if (!InitInstanceFunction)
	{
		AppendLinkerGlitch(InitInstanceNameStr, "function", ScopeBindingData->DefinitionAstNode);
		return false;
	}
	ScopeBindingData->InitInstanceFunction = InitInstanceFunction;
	if (bCurrentCompilationUnitIsExternal)
	{
		return true;
	}
	FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(ScopeBindingData->DefinitionAstNode);
	GetUObjectGenerator().AddBindAndLinkTask(InitInstanceFunction, Locus);
	// Store the reference to the InitFunction on a class so that we can use it when instancing
	UeClass->InitInstanceFunction = InitInstanceFunction;
	return true;
}

bool FSolClassGenerator::FindOrCreateFactoryFunctionsForStruct(FSolarisScopeBindingData* ScopeBindingData, UClass* ModuleClass)
{
	check(ModuleClass && ScopeBindingData->UEObject);
	if (ScopeBindingData->InitCDOOrStructFactoryFunction)
	{
		return true;
	}
	// Create a factory function that generates a default initialized struct of this type.
	const FString FactoryFunctionNameStr(FString::Printf(TEXT("%s$Factory"), *ScopeBindingData->UEObject->GetName()));
	UFunction* InitCDOOrStructFactoryFunction = FindOrCreateClassFunction(ModuleClass, FName(FactoryFunctionNameStr));
	if (!InitCDOOrStructFactoryFunction)
	{
		AppendLinkerGlitch(*FULangConversionUtils::FStringToULangStr(FactoryFunctionNameStr), "function", ScopeBindingData->DefinitionAstNode);
		return false;
	}
	ScopeBindingData->InitCDOOrStructFactoryFunction = InitCDOOrStructFactoryFunction;

	const FString OverrideFactoryFunctionNameStr(FString::Printf(TEXT("%s$OverrideFactory"), *ScopeBindingData->UEObject->GetName()));
	UFunction* StructOverrideFactoryFunction = FindOrCreateClassFunction(ModuleClass, FName(OverrideFactoryFunctionNameStr));
	if (!StructOverrideFactoryFunction)
	{
		AppendLinkerGlitch(*FULangConversionUtils::FStringToULangStr(OverrideFactoryFunctionNameStr), "function", ScopeBindingData->DefinitionAstNode);
		return false;
	}
	ScopeBindingData->StructOverrideFactoryFunction = StructOverrideFactoryFunction;

	if (bCurrentCompilationUnitIsExternal)
	{
		return true;
	}

	static const FName RetValName("RetVal");

	FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(ScopeBindingData->DefinitionAstNode);

	{
		GetUObjectGenerator().AddBindAndLinkTask(InitCDOOrStructFactoryFunction, Locus);
		GetUObjectGenerator().AddStructureFunction(ScopeBindingData->UEObject, InitCDOOrStructFactoryFunction);
		InitCDOOrStructFactoryFunction->FunctionFlags |= FUNC_Static | FUNC_HasOutParms;

		FSolPropertyGenerator PropertyGenerator(this, InitCDOOrStructFactoryFunction, ScopeBindingData->DefinitionAstNode);

		// Add the return property.
		FStructProperty* RetVal = PropertyGenerator.Add(new FStructProperty(InitCDOOrStructFactoryFunction, RetValName));
		RetVal->PropertyFlags |= CPF_Parm | CPF_ReturnParm | CPF_OutParm;
		RetVal->Struct = CastChecked<UScriptStruct>(ScopeBindingData->UEObject);

	}

	{
		GetUObjectGenerator().AddBindAndLinkTask(StructOverrideFactoryFunction, Locus);
		GetUObjectGenerator().AddStructureFunction(ScopeBindingData->UEObject, StructOverrideFactoryFunction);
		StructOverrideFactoryFunction->FunctionFlags |= FUNC_Static | FUNC_HasOutParms;

		FSolPropertyGenerator PropertyGenerator(this, StructOverrideFactoryFunction, ScopeBindingData->DefinitionAstNode);

		// Add the return property.
		FStructProperty* OverrideRetVal = PropertyGenerator.Add(new FStructProperty(StructOverrideFactoryFunction, RetValName));
		OverrideRetVal->PropertyFlags |= CPF_Parm | CPF_ReturnParm | CPF_OutParm;
		OverrideRetVal->Struct = CastChecked<UScriptStruct>(ScopeBindingData->UEObject);

		// The override version of the function also takes a map of values to exclude from the init assignments
		FProperty* InitOverrideMapProperty = PropertyGenerator.Add(
			"$InitOverrideMap",
			&SemanticProgram->GetOrCreateMapType(SemanticProgram->_stringAlias->GetType(), SemanticProgram->_logicAlias->GetType()),
			CPF_Parm | CPF_ConstParm);
	}

	UVerseStruct* VerseStruct = CastChecked<UVerseStruct>(ScopeBindingData->UEObject);
	VerseStruct->FactoryFunction = InitCDOOrStructFactoryFunction;
	VerseStruct->OverrideFactoryFunction = StructOverrideFactoryFunction;
	VerseStruct->ModuleClass = CastChecked<UVerseClass>(ModuleClass);

	return true;
}
		
bool FSolClassGenerator::FindOrCreateInitFunctionForStruct(FSolarisScopeBindingData* ScopeBindingData, UClass* ModuleClass)
{
	check(ModuleClass && ScopeBindingData->UEObject);
	check(!ScopeBindingData->InitInstanceFunction);

	// Create an init instance function that evaluates the struct 'do' clauses.
	const FString FactoryFunctionNameStr(FString::Printf(TEXT("%s$Init"), *ScopeBindingData->UEObject->GetName()));
	UFunction* InitInstanceFunction = FindOrCreateClassFunction(ModuleClass, FName(FactoryFunctionNameStr));
	if (!InitInstanceFunction)
	{
		AppendLinkerGlitch(*FULangConversionUtils::FStringToULangStr(FactoryFunctionNameStr), "function", ScopeBindingData->DefinitionAstNode);
		return false;
	}
	ScopeBindingData->InitInstanceFunction = InitInstanceFunction;
	if (bCurrentCompilationUnitIsExternal)
	{
		return true;
	}
	FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(ScopeBindingData->DefinitionAstNode);
	GetUObjectGenerator().AddBindAndLinkTask(InitInstanceFunction, Locus);
	ScopeBindingData->InitInstanceFunction->FunctionFlags |= FUNC_Static;

	// Add the struct parameter.
	FStructProperty* Parameter = new FStructProperty(ScopeBindingData->InitInstanceFunction, ContextSelfName);
	Parameter->PropertyFlags |= CPF_Parm;
	Parameter->Struct = CastChecked<UScriptStruct>(ScopeBindingData->UEObject);
	ScopeBindingData->InitInstanceFunction->ChildProperties = Parameter;

	GetUObjectGenerator().AddStructureFunction(ScopeBindingData->UEObject, ScopeBindingData->InitInstanceFunction);

	// Keep track of struct init functions so that we can call them when instancing classes
	UVerseStruct* SolarisStruct = CastChecked<UVerseStruct>(ScopeBindingData->UEObject);
	SolarisStruct->InitFunction = ScopeBindingData->InitInstanceFunction;
	SolarisStruct->ModuleClass = CastChecked<UVerseClass>(ModuleClass);
	return true;
}

FProperty* FSolClassGenerator::FindPropertyForDataDef(const uLang::CDataDefinition& DataDef) const
{
	// Get the most base class that contains this data definition
	// It may be necessary to search up the inheritance hierarchy starting from BaseClassDataDef,
	// in case a superclass inherited the definition from an interface without overriding it.
	const uLang::CDataDefinition& BaseClassDataDef = *DataDef.GetBaseClassOverriddenDefinition().GetPrototypeDefinition();
	uLang::CScope* Scope = &BaseClassDataDef._EnclosingScope;
	while (true)
	{
		const FSolarisScopeBindingData* ClassBindingData = FindBindingDataForScope(Scope);
		if (!ClassBindingData || !ClassBindingData->UEObject)
		{
			return nullptr;
		}
		if (FProperty* Property = FindPropertyForDataDef(DataDef, ClassBindingData))
		{
			return Property;
		}

		if (uLang::CClass* Class = Scope->AsClass(uLang::EClassKind::Class))
		{
			if (uLang::CClass* Superclass = Class->_Superclass)
			{
				Scope = Superclass->_Generalized;
				continue;
			}
		}

		return nullptr;
	}
}

FProperty* FSolClassGenerator::FindPropertyForDataDef(const uLang::CDataDefinition& DataDef, const FSolarisScopeBindingData* ClassBindingData) const
{
	if (IsReflectedBinding(ClassBindingData))
	{
		// A reflected member's Verse name is its authored name, which for a struct asset differs from the property's name. The
		// search covers the whole UE hierarchy: the Verse view of it may be partial.
		const FString VerseName(UTF8_TO_TCHAR(DataDef.AsNameCString()));
		return Verse::BPVerseInterop::FindReflectedProperty(*ClassBindingData->UEObject, *VerseName);
	}

	uLang::CUTF8StringView PropertyName = DataDef.AsNameStringView();
	// The extra code below is explained in CreateDataProperty above.
	const uLang::CDataDefinition& BaseDataDef = *DataDef.GetBaseOverriddenDefinition().GetPrototypeDefinition();
	uLang::CUTF8String CrcPropertyName = uLang::GetCrcNameString(BaseDataDef);
	FName UEVerseName = Verse::Names::VersePropToUEFName(Diagnostics, DataDef.GetIrNode(), PropertyName, CrcPropertyName);

	// Find property by name
	// Can't use PropertyLink here since we don't link until we are done assembling the byte code
	for (FField* Field = ClassBindingData->UEObject->ChildProperties; Field; Field = Field->Next)
	{
		if (Field->GetFName() == UEVerseName)
		{
			return CastField<FProperty>(Field);
		}
	}

	return nullptr;
}

void FSolClassGenerator::LinkClassHierarchy(const uLang::CClass* SemanticClass)
{
	CA_ASSUME(SemanticClass); // Suppress Code Analyzer warning C6011: Dereferencing NULL pointer 'SemanticClass'.
	
	check(SemanticClass == SemanticClass->_Generalized);
	FSolarisScopeBindingData* ClassBindingData = FindBindingDataForScope(SemanticClass);
	ULANG_ASSERTF(ClassBindingData, "Missing expected class data!");

	switch (ClassBindingData->ImportType)
	{
	case ESolarisImportType::Verse:
	case ESolarisImportType::UHT:
	{
		FSolarisInitOrValidate<UVerseClass> InitOrValidate(Diagnostics, ClassBindingData);

		ClassBindingData->SuperClassBindingData = SemanticClass->_Superclass
			? FindBindingDataForScope(SemanticClass->_Superclass->_Generalized)
			: nullptr;
		LinkSuperClass(InitOrValidate, ClassBindingData->SuperClassBindingData);

		// Link the class's interfaces. A reflected UInterface is implemented by Verse code alone, so it is recorded the way
		// the Blueprint compiler records one on a Blueprint (FKismetCompilerContext::AddInterfacesFromBlueprint), with no
		// native interface pointer; the validator tracks Verse interfaces only, so it does not go through AddInterface.
		for (const uLang::CClass* Interface : SemanticClass->_SuperInterfaces)
		{
			const FSolarisScopeBindingData* InterfaceBindingData = FindBindingDataForScope(Interface->_Generalized);
			if (!IsReflectedBinding(InterfaceBindingData))
			{
				LinkSuperInterface(InitOrValidate, Interface->_Generalized, Verse::EAddInterfaceType::Direct);
				continue;
			}
			UClass* InterfaceClass = CastChecked<UClass>(InterfaceBindingData->UEObject);
			if (!Verse::BPVerseInterop::CanImplementInterface(*InterfaceClass))
			{
				Diagnostics->AppendGlitch(
					{ uLang::EDiagnostic::ErrAssembler_Unsupported,
						uLang::CUTF8String("A Verse class cannot implement `%s`: a Blueprint cannot either (NotBlueprintable, or CannotImplementInterfaceInBlueprint).", Interface->AsNameCString()) },
					{ ClassBindingData->DefinitionAstNode });
				continue;
			}
			UVerseClass* VerseClass = CastChecked<UVerseClass>(ClassBindingData->UEObject);
			if (!VerseClass->ImplementsInterface(InterfaceClass))
			{
				VerseClass->Interfaces.Emplace(InterfaceClass, 0, /*bImplementedByK2*/ true);
			}
		}
		InitOrValidate.ValidateInterfaces();
		break;
	}

	case ESolarisImportType::Script:
		break;

	default:
		check(false);
	}
}

void FSolClassGenerator::LinkSuperClass(Verse::FInitOrValidateUVerseClass& InitOrValidate, const FSolarisScopeBindingDataSimple* SuperBindingData)
{
	UClass* ParentClass = SuperBindingData ? CastChecked<UClass>(SuperBindingData->UEObject, ECastCheckedType::NullAllowed) : UObject::StaticClass();

	if (SuperBindingData)
	{
		if (SuperBindingData->DelayedImportAsIndex != INDEX_NONE)
		{
			GetUObjectGenerator().AddSuperClassPatch(SuperBindingData->DelayedImportAsIndex, InitOrValidate.GetUVerseClass());
		}
		ULANG_ASSERTF(ParentClass, "Superclass must have been previously mapped!");
	}

	InitOrValidate.SetSuperStruct(ParentClass); // also sets property link
}

void FSolClassGenerator::LinkInterfaceHierarchy(const uLang::CClass* Interface)
{
	check(Interface == Interface->_Generalized);
	FSolarisScopeBindingData* InterfaceBindingData = FindBindingDataForScope(Interface);
	ULANG_ASSERTF(InterfaceBindingData, "Missing expected interface data!");

	switch (InterfaceBindingData->ImportType)
	{
	case ESolarisImportType::Verse:
	case ESolarisImportType::UHT:
	{
		// Add all the interface's direct and indirect super interfaces to the UClass's Interfaces array.
		FSolarisInitOrValidate<UVerseClass> InitOrValidate(Diagnostics, InterfaceBindingData);

		// Add super interfaces to this interface's implemented interfaces.
		// We don't add this interface itself because otherwise invoking functions on this interface will lead to infinite recursion
		// Important: That also means MyInterface->ImplementsInterface(MyInterface) == false,
		// and depending on your needs you might have to check for equality separately
		for (const uLang::CClass* SuperInterface : Interface->_SuperInterfaces)
		{
			LinkSuperInterface(InitOrValidate, SuperInterface->_Generalized, Verse::EAddInterfaceType::Direct);
		}
		InitOrValidate.ValidateInterfaces();
		break;
	}

	case ESolarisImportType::Script:
		break;

	default:
		check(false);
	}
}

void FSolClassGenerator::LinkSuperInterface(Verse::FInitOrValidateUVerseClass& InitOrValidate, const uLang::CClass* SuperInterface, Verse::EAddInterfaceType InterfaceType)
{
	check(SuperInterface == SuperInterface->_Generalized);

	FSolarisScopeBindingData* SuperInterfaceBindingData = FindBindingDataForScope(SuperInterface);
	ULANG_ASSERTF(SuperInterfaceBindingData, "Missing expected interface data!");
	UVerseClass* SuperInterfaceClass = CastChecked<UVerseClass>(SuperInterfaceBindingData->UEObject);

	if (InitOrValidate.AddInterface(SuperInterfaceClass, InterfaceType))
	{
		// Flatten all interfaces into the interfaces
		for (const uLang::CClass* SuperSuperInterface : SuperInterface->_SuperInterfaces)
		{
			LinkSuperInterface(InitOrValidate, SuperSuperInterface->_Generalized, Verse::EAddInterfaceType::Indirect);
		}
	}
}

void FSolClassGenerator::LinkFunction(FSolarisFunctionBindingData& FunctionBindingData)
{
	if (FunctionBindingData.TaskClass)
	{
		FSolarisInitOrValidate<UVerseClass> InitOrValidate(Diagnostics, &*FunctionBindingData.TaskClass);
		LinkSuperClass(InitOrValidate, GenericTaskClassBinding);
	}
}

bool FSolClassGenerator::ValidateUniqueScopeFNames(
	const TArray<const uLang::CClass*>& ClassesProcessed,
	const TArray<const uLang::CClass*>& InterfacesProcessed,
	const TArray<const uLang::CModulePart*>& ModulesProcessed)
{
	struct FScopeToValidate
	{
		const uLang::CScope* SemanticScope;
		const FSolarisScopeBindingData* BindingData;
	};

	TArray<FScopeToValidate> ScopesToValidate;
	auto&& CollectScope = [this, &ScopesToValidate](const uLang::CScope* SemanticScope)
	{
		const uLang::CAstPackage* Package = SemanticScope->GetPackage();
		if (!Package || !VerseFN::UploadedAtFNVersion::EnforceBPVMUniqueFNames(Package->_UploadedAtFNVersion))
		{
			return;
		}
		const FSolarisScopeBindingData* ScopeBindingData = FindBindingDataForScope(SemanticScope);
		if (!ScopeBindingData || ScopeBindingData->ImportType != ESolarisImportType::Verse)
		{
			return;
		}
		ScopesToValidate.Add({ SemanticScope, ScopeBindingData });
	};

	for (const uLang::CClass* SemanticInterface : InterfacesProcessed)
	{
		CollectScope(SemanticInterface);
	}
	for (const uLang::CClass* SemanticClass : ClassesProcessed)
	{
		CollectScope(SemanticClass);
	}
	for (const uLang::CModulePart* SemanticModule : ModulesProcessed)
	{
		CollectScope(SemanticModule);
	}
	if (ScopesToValidate.IsEmpty())
	{
		return true;
	}

	auto&& GetBaseOverriddenPrototype = [](const uLang::CFunction* Function) -> const uLang::CFunction*
	{
		while (const uLang::CFunction* Original = Function->GetCoercedOriginalFunction())
		{
			Function = Original;
		}
		return Function->GetBaseOverriddenDefinition().GetPrototypeDefinition();
	};

	auto&& FindOrCacheRoot = [this, &GetBaseOverriddenPrototype](const UFunction* Function) -> const uLang::CFunction*
	{
		FBoundFunctionInfo* Info = FunctionsByUEFunction.Find(Function);
		if (!Info || Info->Functions.IsEmpty())
		{
			return nullptr;
		}
		if (!Info->FirstRoot)
		{
			Info->FirstRoot = GetBaseOverriddenPrototype(Info->Functions[0]);
		}
		return Info->FirstRoot;
	};

	static const FName BlockFunctionName(TEXT("$Block"));
	static const FName InitInstanceFunctionName(TEXT("$InitInstance"));

	TSet<FName> SeenPropertyNames;
	TSet<const uLang::CFunction*> SeenRoots;
	TMap<FName, const uLang::CFunction*> RootByFName;
	TSet<FName> ReportedFNames;
	TSet<const UClass*> ScannedInterfaces;
	bool bValid = true;

	auto&& ValidateDataProperties = [this, &SeenPropertyNames, &bValid](const uLang::CScope* SemanticScope, const FSolarisScopeBindingData* ScopeBindingData)
	{
		UStruct* Struct = ScopeBindingData->UEObject;
		if (!Struct || !Struct->ChildProperties)
		{
			return;
		}

		SeenPropertyNames.Reset();
		for (FField* Field = Struct->ChildProperties; Field != nullptr; Field = Field->Next)
		{
			const FName FieldName = Field->GetFName();
			if (FieldName == UVerseClass::StructPaddingDummyName)
			{
				continue;
			}
			bool bAlreadyInSet = false;
			SeenPropertyNames.Add(FieldName, &bAlreadyInSet);
			if (bAlreadyInSet)
			{
				const uLang::CUTF8String ScopePath = SemanticScope->GetScopePath('/');
				const uLang::CUTF8String FieldNameStr = FULangConversionUtils::FNameToULangStr(FieldName);
				Diagnostics->AppendGlitch(
					uLang::SGlitchResult(
						uLang::EDiagnostic::ErrToolchain_Internal,
						uLang::CUTF8String("Found multiple properties in `%s` that map to the same UE property name `%s`.",
							ScopePath.AsCString(),
							FieldNameStr.AsCString())),
					uLang::SGlitchLocus(ScopeBindingData->DefinitionAstNode));
				bValid = false;
			}
		}

		if (!Struct->GetSuperStruct() || SeenPropertyNames.IsEmpty())
		{
			return;
		}

		for (UStruct* SuperStruct = Struct->GetSuperStruct(); SuperStruct != nullptr; SuperStruct = SuperStruct->GetSuperStruct())
		{
			for (FField* Field = SuperStruct->ChildProperties; Field != nullptr; Field = Field->Next)
			{
				const FName FieldName = Field->GetFName();
				if (FieldName != UVerseClass::StructPaddingDummyName && SeenPropertyNames.Remove(FieldName) > 0)
				{
					const uLang::CUTF8String ScopePath = SemanticScope->GetScopePath('/');
					const uLang::CUTF8String FieldNameStr = FULangConversionUtils::FNameToULangStr(FieldName);
					Diagnostics->AppendGlitch(
						uLang::SGlitchResult(
							uLang::EDiagnostic::ErrToolchain_Internal,
							uLang::CUTF8String("Property in `%s` maps to the same UE property name `%s` as an inherited property.",
								ScopePath.AsCString(),
								FieldNameStr.AsCString())),
						uLang::SGlitchLocus(ScopeBindingData->DefinitionAstNode));
					bValid = false;
				}
			}
		}
	};

	auto&& ValidateFunctionLookupSpace = [this, &FindOrCacheRoot, &GetBaseOverriddenPrototype, &SeenRoots, &RootByFName, &ReportedFNames, &ScannedInterfaces, &bValid](
		const uLang::CScope* SemanticScope,
		const FSolarisScopeBindingData* ScopeBindingData)
	{
		UVerseClass* VerseClass = Cast<UVerseClass>(ScopeBindingData->UEObject);
		if (!VerseClass)
		{
			return;
		}

		const bool bCheckCrossHierarchy = !VerseClass->Interfaces.IsEmpty() || Cast<UVerseClass>(VerseClass->GetSuperClass()) != nullptr;
		if (bCheckCrossHierarchy)
		{
			RootByFName.Reset();
			ReportedFNames.Reset();
			ScannedInterfaces.Reset();
		}

		auto&& CheckFunction = [this, SemanticScope, ScopeBindingData, VerseClass, &FindOrCacheRoot, &RootByFName, &ReportedFNames, &bValid](
			const UFunction* Function,
			const uLang::CFunction* KnownRoot)
		{
			const FName FunctionFName = Function->GetFName();
			if (FunctionFName == UVerseClass::InitCDOFunctionName
				|| FunctionFName == BlockFunctionName
				|| FunctionFName == InitInstanceFunctionName)
			{
				return;
			}

			const uLang::CFunction* Root = KnownRoot ? KnownRoot : FindOrCacheRoot(Function);
			if (!Root)
			{
				return;
			}

			if (const uLang::CFunction* const* ExistingRoot = RootByFName.Find(FunctionFName))
			{
				if (*ExistingRoot != Root && !ReportedFNames.Contains(FunctionFName))
				{
					ReportedFNames.Add(FunctionFName);
					const uLang::CAstNode* ReportLocus = ScopeBindingData->DefinitionAstNode;
					if (Function->GetOuterUClass() == VerseClass)
					{
						if (const FBoundFunctionInfo* BoundInfo = FunctionsByUEFunction.Find(Function); BoundInfo && !BoundInfo->Functions.IsEmpty())
						{
							ReportLocus = BoundInfo->Functions[0]->GetIrNode();
						}
					}
					else if (const UFunction* OwnFunction = VerseClass->FindFunctionByName(FunctionFName, EIncludeSuperFlag::ExcludeSuper))
					{
						if (const FBoundFunctionInfo* OwnBoundInfo = FunctionsByUEFunction.Find(OwnFunction); OwnBoundInfo && !OwnBoundInfo->Functions.IsEmpty())
						{
							ReportLocus = OwnBoundInfo->Functions[0]->GetIrNode();
						}
					}

					const uLang::CUTF8String ScopePath = SemanticScope->GetScopePath('/');
					const uLang::CUTF8String FunctionNameStr = FULangConversionUtils::FNameToULangStr(FunctionFName);
					Diagnostics->AppendGlitch(
						uLang::SGlitchResult(
							uLang::EDiagnostic::ErrToolchain_Internal,
							uLang::CUTF8String("Multiple unrelated functions in `%s` map to the same UE function name `%s`.",
								ScopePath.AsCString(),
								FunctionNameStr.AsCString())),
						uLang::SGlitchLocus(ReportLocus));
					bValid = false;
				}
			}
			else
			{
				RootByFName.Add(FunctionFName, Root);
			}
		};

		// 1. Own functions on this class: check same-UFunction collisions and seed RootByFName for Step 2.
		for (UField* Field = VerseClass->Children; Field != nullptr; Field = Field->Next)
		{
			const UFunction* UEFunction = Cast<UFunction>(Field);
			if (!UEFunction)
			{
				continue;
			}
			FBoundFunctionInfo* BoundInfo = FunctionsByUEFunction.Find(UEFunction);
			if (!BoundInfo || BoundInfo->Functions.IsEmpty())
			{
				continue;
			}

			if (BoundInfo->Functions.Num() > 1)
			{
				if (!BoundInfo->FirstRoot)
				{
					BoundInfo->FirstRoot = GetBaseOverriddenPrototype(BoundInfo->Functions[0]);
				}

				SeenRoots.Reset();
				SeenRoots.Add(BoundInfo->FirstRoot);
				for (int32 Index = 1; Index < BoundInfo->Functions.Num(); ++Index)
				{
					const uLang::CFunction* OtherSemanticFunction = BoundInfo->Functions[Index];
					const uLang::CFunction* OtherRoot = GetBaseOverriddenPrototype(OtherSemanticFunction);
					bool bRootAlreadySeen = false;
					SeenRoots.Add(OtherRoot, &bRootAlreadySeen);
					if (bRootAlreadySeen)
					{
						continue;
					}
					const uLang::CUTF8String UEFunctionNameStr = FULangConversionUtils::FNameToULangStr(UEFunction->GetFName());
					Diagnostics->AppendGlitch(
						uLang::SGlitchResult(
							uLang::EDiagnostic::ErrToolchain_Internal,
							uLang::CUTF8String("Found multiple functions that map to the same target function `%s`.",
								UEFunctionNameStr.AsCString())),
						uLang::SGlitchLocus(OtherSemanticFunction->GetIrNode()));
					bValid = false;
				}
			}

			if (bCheckCrossHierarchy)
			{
				if (!BoundInfo->FirstRoot)
				{
					BoundInfo->FirstRoot = GetBaseOverriddenPrototype(BoundInfo->Functions[0]);
				}
				CheckFunction(UEFunction, BoundInfo->FirstRoot);
			}
		}

		if (!bCheckCrossHierarchy)
		{
			return;
		}

		// 2. Cross-hierarchy UClass::FindFunctionByName lookup-space collisions (implemented interfaces and superclasses).
		auto&& ScanInterfaces = [&CheckFunction, &ScannedInterfaces](const UClass* ClassToScan)
		{
			for (const FImplementedInterface& ImplementedInterface : ClassToScan->Interfaces)
			{
				if (const UClass* InterfaceClass = ImplementedInterface.Class)
				{
					bool bAlreadyScanned = false;
					ScannedInterfaces.Add(InterfaceClass, &bAlreadyScanned);
					if (bAlreadyScanned)
					{
						continue;
					}
					for (UField* Field = InterfaceClass->Children; Field != nullptr; Field = Field->Next)
					{
						if (const UFunction* Function = Cast<UFunction>(Field))
						{
							CheckFunction(Function, nullptr);
						}
					}
				}
			}
		};

		ScanInterfaces(VerseClass);
		for (const UClass* SuperClass = VerseClass->GetSuperClass(); SuperClass != nullptr; SuperClass = SuperClass->GetSuperClass())
		{
			if (!Cast<UVerseClass>(SuperClass))
			{
				continue;
			}
			for (UField* Field = SuperClass->Children; Field != nullptr; Field = Field->Next)
			{
				if (const UFunction* Function = Cast<UFunction>(Field))
				{
					CheckFunction(Function, nullptr);
				}
			}
			ScanInterfaces(SuperClass);
		}
	};

	for (const FScopeToValidate& Scope : ScopesToValidate)
	{
		ValidateDataProperties(Scope.SemanticScope, Scope.BindingData);
		ValidateFunctionLookupSpace(Scope.SemanticScope, Scope.BindingData);
	}

	return bValid;
}

void FSolClassGenerator::AppendLinkerGlitch(const char* SymbolName, const char* TypeName, const uLang::CAstNode* DefinitionAstNode) const
{
	Diagnostics->AppendGlitch(
		{
			uLang::EDiagnostic::ErrAssembler_UnresolvedLinking,
			uLang::CUTF8String("Cannot find %s: `%s`.", TypeName, SymbolName)
		},
		{ DefinitionAstNode });
}

FSolClassGenerator::FFunctionMap FSolClassGenerator::CollectUHTNativeFunctions(const FSolarisScopeBindingData* BindingData)
{
	FFunctionMap FunctionMap;
	if (BindingData->ImportType == ESolarisImportType::UHT)
	{
		UClass* UeClass = CastChecked<UClass>(BindingData->UEObject);
		for (UField* Field = UeClass->Children; Field; Field = Field->Next)
		{
			if (UVerseFunction* Function = Cast<UVerseFunction>(Field))
			{
				if (Function->AlternateName != NAME_None)
				{
					FunctionMap.Add(Function->AlternateName, Function);
				}
			}
		}
	}
	return FunctionMap;
}

#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
