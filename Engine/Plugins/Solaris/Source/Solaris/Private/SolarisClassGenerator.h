// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "CoreMinimal.h"
#include "Templates/SharedPointer.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "SolarisAssemblerTypes.h" // for FSolarisScopeBindingData
#include "UObject/Field.h"
#include "UObject/GCObject.h"

#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Containers/SharedPointerArray.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Diagnostics/Glitch.h"

class UPackage;
class UClass;
namespace uLang { class CClass; class CFunction; class CEnumeration; class CScope; class CLogicalScope; class CModule; class CDataDefinition; class CAstNode; class CAstPackage; struct SBuildParams; }
class FSolarisRuntime;
class UStruct;
class UVerseClass;
class UVerseEnum;
class UVerseFunction;
class UVerseStruct;
namespace Verse::BPVerseInterop { struct FReflectedOverridePlan; }
enum class EVersePackageType : uint8;
struct FSolPropertyGenerator;

namespace Verse
{
enum class EAddInterfaceType : uint8;
struct FInitOrValidateUVerseEnum;
struct FInitOrValidateUVerseStruct;
struct FInitOrValidateUVerseClass;
class FPropertyGenerator;
struct FUObjectGenerator;
namespace Private::VersePropertyTypeTraits
{
struct FClassTraits;
struct FEnumerationTraits;
struct FFunctionTraits;
}
}

/**
 * Helper for generating UClasses from semantic classes -- handled in passes,
 * to account for out-of-order dependencies.
 */
class AUTORTFM_DISABLE FSolClassGenerator : public FGCObject
{
public:
	
	/** The name used for the self member of task classes, or the self parameter of struct init functions. */
	static const FName ContextSelfName;

	FSolClassGenerator(
		const uLang::TSRef<uLang::CSemanticProgram>& InProgram, 
		const TSharedPtr<FSolarisRuntime>& InRuntime, 
		const uLang::SBuildParams& InBuildParams,
		const uLang::TSRef<uLang::CDiagnostics>& OutDiagnostics, 
		Verse::FUObjectGenerator& OutUObjectGenerator);

	void AddReferencedObjects(FReferenceCollector&) override;

	virtual FString GetReferencerName() const override { return "SolClassGenerator"; }

	// Generate (or, for external packages, find) UClasses, UStructs, UEnums etc. for a given compilation unit
	// Return an unset optional to indicate failure (usually when a UClass/UStruct/UEnum is not found during link of an external package)
	TOptional<TArray<const uLang::CScope*>> GenerateUClassesForCompilationUnit(const uLang::CAstCompilationUnit* CompilationUnit, const uint32_t PackageRevision);

	const FSolarisScopeBindingData* FindBindingDataForScope(const uLang::CScope* Scope) const;
	FSolarisScopeBindingData* FindBindingDataForScope(const uLang::CScope* Scope)
	{
		return const_cast<FSolarisScopeBindingData*>(const_cast<const FSolClassGenerator*>(this)->FindBindingDataForScope(Scope));
	}

	FSolarisScopeBindingDataSimple* FindBindingDataForTuple(UPackage* Package, const uLang::CTupleType* SemanticTupleType) const;

	/**
	 * The wrapper coroutine through which a function of SpawningClass spawns the reflected latent LatentFunction
	 * (FSolarisLatentSpawnWrapper), created on first use: a static task-init function on SpawningClass and a task class
	 * next to the class's own. Null, with a glitch reported, if it could not be made.
	 */
	FSolarisLatentSpawnWrapper* FindOrCreateLatentSpawnWrapper(UVerseClass* SpawningClass, UFunction* LatentFunction, const uLang::CFunction* SemanticFunction, const uLang::CTypeBase* ResultType, FName WorldContextParameterName, const uLang::CAstPackage* Package, const uLang::CAstNode* Locus);
	/** The wrappers created since the last call, whose task-init and `Update` bytecode the assembler still has to generate. */
	TArray<FSolarisLatentSpawnWrapper*> TakeLatentSpawnWrappersPendingCode();

	const FSolarisFunctionBindingData* FindBindingDataForFunction(const uLang::CFunction* SemanticFunction, const uLang::CScope* Scope) const
	{
		return FunctionBindingDatas.Find(FFunctionBindingKey{SemanticFunction, Scope});
	}
	FSolarisFunctionBindingData* FindBindingDataForFunction(const uLang::CFunction* SemanticFunction, const uLang::CScope* Scope)
	{
		return FunctionBindingDatas.Find(FFunctionBindingKey{SemanticFunction, Scope});
	}

	// Return any Verse function that has been mapped to a given UEFunction. Useful when we have a symbol ambiguity in code-gen.
	TArray<const uLang::CFunction*> GatherBoundFunctionsForUEFunction(const UFunction* UEFunction) const
	{
		TArray<const uLang::CFunction*> Result;
		if (const FBoundFunctionInfo* BoundInfo = FunctionsByUEFunction.Find(UEFunction))
		{
			Result.Append(BoundInfo->Functions);
		}
		return Result;
	}
	const FSolarisEnumerationBindingData* FindBindingDataForEnum(const uLang::CEnumeration* SemanticEnum) const
	{
		return EnumBindingDatas.Find(SemanticEnum);
	}
	FSolarisEnumerationBindingData* FindBindingDataForEnum(const uLang::CEnumeration* SemanticEnum)
	{
		return EnumBindingDatas.Find(SemanticEnum);
	}

	bool AnyNewFunctionsGenerated() const { return bNewFunctionsGenerated; }

	UFunction* MakeSignatureFunction(UPackage*, const uLang::CAstNode* LocusExpr) const;

	FProperty* GeneratePropertyFromType(
		const FName& Name,
		const uLang::CTypeBase* Type,
		EPropertyFlags PropertyFlags,
		FFieldVariant Outer,
		const uLang::CAstNode* LocusExpr) const;

	FProperty* GeneratePropertyFromType(
		const uLang::CUTF8String& Name,
		const uLang::CUTF8String& CrcName,
		const uLang::CTypeBase* Type,
		EPropertyFlags PropertyFlags,
		FFieldVariant Outer,
		const uLang::CAstNode* LocusExpr) const;

	FProperty* FindPropertyForDataDef(const uLang::CDataDefinition& DataDef) const;
	FProperty* FindPropertyForDataDef(const uLang::CDataDefinition& DataDef, const FSolarisScopeBindingData* ClassBindingData) const;

	Verse::FUObjectGenerator& GetUObjectGenerator() const { return UObjectGenerator; }
	const uLang::TSRef<uLang::CDiagnostics>& GetDiagnostics() const { return Diagnostics; }
	const uLang::SBuildParams& GetBuildParams() const { return BuildParams; }

	void AddLinkDependencyOnFunction(const uLang::CDefinition* Function, UObject* Object) { LinkDependencyOnFunction.FindOrAdd(Function).Add(Object); }

	/**
	 * True if the binding refers to an existing, non-Verse UE type that Verse::ScriptReflection exposed.
	 * Members of such "reflected" types are not generated: they resolve by name to the UFunctions/FProperties
	 * the type already has, and calls use the standard UE calling convention. Hand-written digests that bind to
	 * `/Script/` types through `@import_as` are not reflected bindings.
	 */
	static bool IsReflectedBinding(const FSolarisScopeBindingDataSimple* BindingData)
	{
		return BindingData != nullptr && BindingData->bIsReflected;
	}
	// The returned pointer is only valid until the next call to AddLinkDependencyOnFunction
	TSet<UObject*>* GetLinkDependencyOnFunction(const uLang::CDefinition* Function) { return LinkDependencyOnFunction.Find(Function); }
private:
	enum class EEnsure { Failure, Processed };

	using FFunctionMap = TMap<FName, UVerseFunction*>;

	bool ShouldGenerateUClassForModule(const uLang::CModule* Module, const uLang::CAstPackage* Package) const;
	/** Binds a module's reflected delegate operations (VerseScriptReflection.cpp) as reflected functions with no UFunction. */
	void BindDelegateOperations(const uLang::CModule* Module, const uLang::CAstPackage* Package);
	UPackage* FindOrCreateUPackage(const uLang::CAstPackage* Package);
	void CreateDataProperty(FSolarisScopeBindingData* BindingData, const uLang::CDefinition* Definition, FSolPropertyGenerator& PropertyGenerator, const uLang::CDataDefinition* DataDefinition, bool bIsVirtual = false);
	void PopulateDataMembersFromInterfaces(FSolarisScopeBindingData* BindingData, const uLang::CClass* SemanticClass, const uLang::TArray<const uLang::CDataDefinition*>& ImmediateOverrides, FSolPropertyGenerator& PropertyGenerator, uLang::TArray<uLang::CClass*>& InheritedInterfaces, uLang::CClass* Interface);
	bool IsAccessorBackedInterfaceDataMember(const uLang::CDataDefinition& DataMember) const;
	bool PopulateClassMembers(const uLang::CClass* SemanticClass, const uint32_t PackageRevision);
	bool PopulateDataMembersFromInterfaceInitializer(FSolarisScopeBindingData* ScopeBindingData, const uLang::CAstPackage* Package, const uLang::CClass* SemanticClass, const uLang::TArray<const uLang::CDataDefinition*>& ImmediateOverrides, uLang::TArray<uLang::CClass*>& InheritedInterfaces, uLang::CClass* Interface);
	bool PopulateInterfaceDataMemberInitializers(const uLang::CClass* SemanticInterface);
	bool PopulateClassDataMemberInitializers(const uLang::CClass* Class);
	bool PopulateDataMemberInitializers(const uLang::CScope* Scope);
	void ProcessOptionalAccessors(FSolarisScopeBindingData* ScopeBindingData, const uLang::CDataDefinition* DataMember);
	bool PopulateDataMemberInitializer(FSolarisScopeBindingData* ScopeBindingData, const uLang::CAstPackage* Package, const uLang::CDataDefinition* DataMember);
	bool PopulateInterfaceMembers(const uLang::CClass* SemanticInterface, const uint32_t PackageRevision);
	bool PopulateModuleMembers(const uLang::CModulePart* SemanticModule, const uint32_t PackageRevision);
	UFunction* FindOrGenerateFunctionForClass(const uLang::CFunction* SemanticFunction, const uLang::CScope* Scope, FSolarisScopeBindingData* OwningClassBindingData, const uint32_t PackageRevision, const FFunctionMap& UHTNativeFunctionMap);
	UFunction* FindOrGenerateFunctionFromFunction(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, FSolarisScopeBindingData* OwningClassBindingData, const FFunctionMap& UHTNativeFunctionMap);

	// Reflected (`/Script/`-imported) types: bind the scope's `<native>` functions to the UFunctions of the imported type by name.
	bool BindReflectedFunctions(const uLang::CLogicalScope& Scope, FSolarisScopeBindingData* ScopeBindingData, const uLang::CAstPackage* Package);
	// If SemanticFunction (transitively) overrides a function of a reflected type, returns that UFunction, otherwise nullptr.
	UFunction* FindReflectedOverriddenFunction(const uLang::CFunction* SemanticFunction) const;
	// Finds (external unit, re-run) or creates the UFunction the engine dispatches to for a Verse override of a reflected UFunction: the parent's name and parameter
	// layout, whose bytecode forwards to the Verse function (FCodeGenerator::EmitReflectedOverride).
	UFunction* FindOrCreateReflectedOverrideUFunction(const uLang::CFunction* SemanticFunction, FSolarisScopeBindingData* OwningClassBindingData, UFunction* ParentFunction);
	// A UFunction on OwningClass with the plan's parent's name, parameter layout and flags, for the engine's name-based dispatch to find: the override UFunction,
	// or an interface stub, which has no bytecode.
	UFunction* CreateFunctionWithParentShape(UVerseClass* OwningClass, const Verse::BPVerseInterop::FReflectedOverridePlan& Plan, const uLang::CAstNode* Locus, bool bCanAccessEpicInternal);
	// For each native function of a reflected interface the class adds and does not implement, a stub so that the native thunk is never reached through the class.
	void StubUnimplementedReflectedInterfaceFunctions(const uLang::CClass* SemanticClass, FSolarisScopeBindingData* ClassBindingData);
	// The ordinary (non-reflected) path of FindOrGenerateFunctionFromFunction: a Verse UFunction under its mangled name, plus the task class and init function for a coroutine.
	// With bHasEntryStub the function is reached through an entry stub (FSolarisFunctionBindingData::EEntryStubKind) that takes the name callers and the engine look up:
	// the reflected name for an override of a reflected UFunction (which may be the mangled name itself, as a parameterless function's decorated name is bare), the
	// mangled name for a `<suspends>` RPC. The Verse function then gets a `$Impl` suffix, a coroutine's task-init function `$Task`.
	UFunction* FindOrGenerateVerseFunction(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, FSolarisScopeBindingData* OwningClassBindingData, const FFunctionMap& UHTNativeFunctionMap, bool bHasEntryStub = false);
	// Finds (external unit, re-run) or creates the entry stub of a `<suspends>` RPC: a UFunction under the method's mangled name with the plain calling convention (one
	// `Argument` parameter of the Verse parameter type, no result), whose bytecode spawns the task (FCodeGenerator::EmitRpcEntryStub).
	UFunction* FindOrCreateRpcEntryStub(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, FSolarisScopeBindingData* OwningClassBindingData);
	UFunction* FindOrCreateClassFunction(UClass* UeClass, FName InitFunctionName);
	bool FindOrCreateInitFunctionForCDO(FSolarisScopeBindingData* ScopeBindingData);
	bool FindOrCreateBlockFunctionForInstance(FSolarisScopeBindingData* ScopeBindingData);
	bool FindOrCreateInitFunctionForInstance(FSolarisScopeBindingData* ScopeBindingData);
	bool FindOrCreateFactoryFunctionsForStruct(FSolarisScopeBindingData* ScopeBindingData, UClass* ModuleClass);
	bool FindOrCreateInitFunctionForStruct(FSolarisScopeBindingData* ScopeBindingData, UClass* ModuleClass);
	void LinkClassHierarchy(const uLang::CClass* SemanticClass);
	void LinkSuperClass(Verse::FInitOrValidateUVerseClass& InitOrValidate, const FSolarisScopeBindingDataSimple* SuperBindingData);
	void LinkInterfaceHierarchy(const uLang::CClass* Interface);
	void LinkSuperInterface(Verse::FInitOrValidateUVerseClass& InitOrValidate, const uLang::CClass* SuperInterface, Verse::EAddInterfaceType InterfaceType);
	void BindUEFunction(const uLang::CFunction* SemanticFunction, FSolarisFunctionBindingData& FuncBindingData, UFunction* NewUEFunction);
	void LinkFunction(FSolarisFunctionBindingData& FunctionBindingData);
	bool ValidateUniqueScopeFNames(const TArray<const uLang::CClass*>& ClassesProcessed, const TArray<const uLang::CClass*>& InterfacesProcessed, const TArray<const uLang::CModulePart*>& ModulesProcessed);
	void AppendLinkerGlitch(const char* SymbolName, const char* TypeName, const uLang::CAstNode* DefinitionAstNode) const;
	static FFunctionMap CollectUHTNativeFunctions(const FSolarisScopeBindingData* BindingData);
	bool ValidateFunction(const uLang::CFunction* SemanticFunction, FName MangledName, const uLang::CAstNode* FunctionLocusExpr, const uLang::SSignature& Signature, 
		const uLang::CTypeBase* FallibleResultType, FSolarisScopeBindingData* OwningClassBindingData, const FFunctionMap& UHTNativeFunctionMap);
	bool ValidateFunctionParameter(const uLang::CFunction* SemanticFunction, FSolarisScopeBindingData* OwningClassBindingData, const uLang::CTypeBase* ArgType, const FProperty* FunctionProperty, int ArgCount) const;

	// Given a semantic type, go through the process or checking for existing instances, import_as, and finally creating new UE types as needed
	template<typename UEType, typename ULangSemanticType>
	EEnsure FindOrCreateType(const ULangSemanticType* SemanticType);

	// Find an existing type or create a new one.  Such things as external module checks and import_as checks are not done
	template<typename UEType, typename BindingDataType, typename ULangSemanticType>
	EEnsure FindOrCreateType(BindingDataType* BindingData, const ULangSemanticType* SemanticType, UPackage* ClassPackage, const TCHAR* ClassName, UEType*& OutType) const;

	template<typename UEType>
	bool ImportAsResolve(FSolarisScopeBindingDataBase<UEType>& BindingData, const uLang::CDefinition* Definition, const uLang::CScope* Scope, const uLang::CScope* ParametricScope);

	// For the three UE types (enum, struct, class), do initialization, verification, and binding data population
	template<typename ULangSemanticType>
	void Prepare(const Verse::FInitOrValidateUVerseClass& InitOrValidate, const ULangSemanticType* SemanticType, const uLang::CAstNode* AstNode);
	template<typename ULangSemanticType>
	void Prepare(const Verse::FInitOrValidateUVerseStruct& InitOrValidate, const ULangSemanticType* SemanticType, const uLang::CAstNode* AstNode);
	template<typename ULangSemanticType>
	void Prepare(const Verse::FInitOrValidateUVerseEnum& InitOrValidate, const ULangSemanticType* SemanticType, const uLang::CAstNode* AstNode);

	// Common operation for all three types such as name redirects and native bound checks.
	template<typename UEType, typename BindingDataType, typename ULangSemanticType>
	EEnsure CommonPrepare(BindingDataType* BindingData, const ULangSemanticType* SemanticType, UEType* VerseType);

	// Create new binding for the given semantic types.  Same name to allow for generic algorithms
	FSolarisScopeBindingData& CreateBindingData(const uLang::CModulePart* SemanticModule);
	FSolarisScopeBindingData& CreateBindingData(const uLang::CClass* SemanticType);
	FSolarisEnumerationBindingData& CreateBindingData(const uLang::CEnumeration* SemanticEnum);

	TObjectPtr<UScriptStruct> DummyStruct;

	const uLang::TSRef<uLang::CSemanticProgram> SemanticProgram;
	const TSharedPtr<FSolarisRuntime>& TargetRuntime;
	const uLang::SBuildParams& BuildParams;
	const uLang::TSRef<uLang::CDiagnostics>& Diagnostics;
	Verse::FUObjectGenerator& UObjectGenerator;

	using FFunctionBindingKey = TPair<const uLang::CFunction*, const uLang::CScope*>;

	struct FSolarisTupleBindingData
	{
		FSolarisScopeBindingDataSimple* BindingData = nullptr;
		TUniquePtr<FSolarisScopeBindingDataSimple> OwnedBindingData; // Only used with version 32 and below
	};

	struct FPackageInfo
	{
		UClass* SignatureFunctionOuter{nullptr};
		TMap<const uLang::CTupleType*, FSolarisTupleBindingData> TuplePtrBindingDatas;
		TMap<FString, TUniquePtr<FSolarisScopeBindingDataSimple>> TupleNameBindingDatas;
	};
	mutable TMap<const UPackage*, FPackageInfo> PackageInfoMap;

	/** Spawn wrappers by (spawning class, latent UFunction), and those whose bytecode is not generated yet. */
	TMap<TPair<UVerseClass*, UFunction*>, TUniquePtr<FSolarisLatentSpawnWrapper>> LatentSpawnWrappers;
	TArray<FSolarisLatentSpawnWrapper*> LatentSpawnWrappersPendingCode;

	struct FBoundFunctionInfo
	{
		TArray<const uLang::CFunction*, TInlineAllocator<1>> Functions;
		const uLang::CFunction* FirstRoot = nullptr;
	};

	TMap<const uLang::CScope*, FSolarisScopeBindingData> ScopeBindingDatas;
	TMap<FFunctionBindingKey, FSolarisFunctionBindingData> FunctionBindingDatas;
	TMap<const UFunction*, FBoundFunctionInfo> FunctionsByUEFunction;
	TMap<const uLang::CEnumeration*, FSolarisEnumerationBindingData> EnumBindingDatas;
	
	TMap<const uLang::CDefinition*, TSet<UObject*>> LinkDependencyOnFunction;

	const uLang::CClass* GenericTaskClass = nullptr;
	FSolarisScopeBindingData* GenericTaskClassBinding = nullptr;
	bool bNewFunctionsGenerated = false;
	bool bCurrentCompilationUnitIsExternal = false;
	bool bCurrentCompilationUnitAllowsNative = false;
	bool bCurrentPackageCreated = false;

	friend class Verse::FPropertyGenerator;
	friend struct Verse::Private::VersePropertyTypeTraits::FClassTraits;
	friend struct Verse::Private::VersePropertyTypeTraits::FEnumerationTraits;
	friend struct Verse::Private::VersePropertyTypeTraits::FFunctionTraits;
};
