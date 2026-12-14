// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VVMAssembler.h"

#include "AutoRTFM/Defines.h"
#include "CoreGlobals.h"
#include "Delegates/Delegate.h"
#include "Logging/LogMacros.h"
#include "Misc/StringBuilder.h"
#include "ULangUEUtils.h"
#include "UObject/CoreRedirects.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "VVMCodeGenerator.h"
#include "VVMLocationUtil.h"
#include "VVMULangNames.h"
#include "VVMULangUtils.h"
#include "VerseVM/Inline/VVMEnterVMInline.h"
#include "VerseVM/Inline/VVMEnumerationInline.h"
#include "VerseVM/Inline/VVMNativeStructInline.h"
#include "VerseVM/Inline/VVMPackageInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMAccessor.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMBytecodePrinting.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMEngineEnvironment.h"
#include "VerseVM/VVMEnsureStillAlive.h"
#include "VerseVM/VVMExecutionBlock.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMInstantiationContext.h"
#include "VerseVM/VVMMutableArray.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMTask.h"
#include "VerseVM/VVMVerse.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseStruct.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/SemanticAnalyzer/DigestGenerator.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticProgram.h"
#if DO_GUARD_SLOW
#include "Serialization/FindObjectReferencers.h"
#endif

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

DEFINE_LOG_CATEGORY_STATIC(LogSolarisAssembler, Log, All);

namespace Verse
{
template <typename TContext>
AUTORTFM_DISABLE static VUniqueString& ToUniqueString(TContext&& Context, const uLang::CUTF8String& Arg)
{
	return VUniqueString::New(::Forward<TContext>(Context), FULangConversionUtils::ULangStrToFUtf8StringView(Arg));
}

namespace Private
{
struct PackageState
{
	VPackage* OldPackage;
	VPackage* NewPackage;
};

AUTORTFM_DISABLE void BeginPackageCompile(TArray<PackageState>& CompiledPackages, VPackage* NewPackage, VPackage* OldPackage)
{
	CompiledPackages.Add(Verse::Private::PackageState{OldPackage, NewPackage});
}

AUTORTFM_DISABLE void EndPackageCompile(TArray<PackageState>& CompiledPackages)
{
	for (PackageState& State : CompiledPackages)
	{
		// If this check fires, then someone has created UObjects prior to the old UObjects getting renamed.  If this behavior is required,
		// then the rename needs to happen prior to those objects being created.  This can probably be done when the new entry is added
		// to the package state array in BeginPackageCompile
		check(State.NewPackage->GetUPackage() == nullptr);
		if (State.OldPackage != nullptr)
		{
			State.OldPackage->ResetUETypes();
		}
	}
}

} // namespace Private

} // namespace Verse

//====================================================================================
// FVerseVmAssembler Implementation
//====================================================================================

void FVerseVmAssembler::TranslateExpressions(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult,
	const uLang::SBuildContext& BuildContext,
	const uLang::SProgramContext& ProgramContext) const
{
	using namespace Verse;

	IEngineEnvironment* Engine = VerseVM::GetEngineEnvironment();

	FRunningContext RunningContext = FRunningContextPromise{};
	int32 NumPackages = SemanticResult->GetIrProject()->GetNumPackages();
	VMutableArray& InitFunctions = VMutableArray::New(RunningContext, 0, NumPackages, EArrayType::VValue);
	VMutableArray& AllProcedures = VMutableArray::New(RunningContext, 0, 128, EArrayType::VValue);

	// We hold onto a context for the entirety of bytecode generation because we store pointers in evil places while
	// generating bytecode. So:
	// - We can't handshake while we're in bytecode generation. Therefore, we use an FAllocationContext, not an FRunningContext.
	// - We need to keep the context alive during the entirety of bytecode generation, since if we released it
	//   in the middle of bytecode generation, the GC could handshake with the context.
	FAllocationContext Context = RunningContext;

	TMap<const uLang::CAstPackage*, TArray<const uLang::CDefinition*>> DefinitionsPerPackage;
	DefinitionsPerPackage.Reserve(NumPackages);

	// Gather all definitions to compile, grouped by package.
	SemanticResult->IterateRecurseLogicalScopes([&SemanticResult, &DefinitionsPerPackage](const uLang::CLogicalScope& LogicalScope) {
		if (LogicalScope.GetKind() == uLang::CScope::EKind::Module)
		{
			const uLang::CModule& Module = static_cast<const uLang::CModule&>(LogicalScope);
			for (const uLang::TSRef<uLang::CDefinition>& DefinitionRef : Module.GetDefinitions())
			{
				const uLang::CDefinition* Definition = DefinitionRef.Get();
				const uLang::CAstPackage* Package = Definition->_EnclosingScope.GetPackage();
				if (FVmCodeGenerator::ShouldCompileDefinition(*SemanticResult, *Definition) && Package->_Role == uLang::EPackageRole::Source)
				{
					// Unwrap functions representing parametric type definitions to compile the types themselves.
					if (Definition->GetKind() == uLang::CDefinition::EKind::Function)
					{
						const uLang::CFunction& SemanticFunction = static_cast<const uLang::CFunction&>(*Definition);
						if (const uLang::CExprClassDefinition* SemanticClass = SemanticFunction.GetBodyClassDefinitionIr())
						{
							DefinitionsPerPackage.FindOrAdd(Package).Add(Definition);
							Definition = &SemanticClass->_Class;
						}
						else if (const uLang::CExprUnionDefinition* SemanticUnion = SemanticFunction.GetBodyUnionDefinitionIr())
						{
							DefinitionsPerPackage.FindOrAdd(Package).Add(Definition);
							Definition = &SemanticUnion->_Union;
						}
					}

					DefinitionsPerPackage.FindOrAdd(Package).Add(Definition);
				}
			}
		}
		return uLang::EVisitResult::Continue;
	});

	VProgram& NewProgram = VProgram::New(Context, 32);
	NewProgram.AddIntrinsics(Context, GlobalProgram->GetIntrinsics());

	FVmCodeGeneratorConfig Config{Context, *SemanticResult, NewProgram, BuildContext._Params, BuildContext._Diagnostics, TMap<const uLang::CTupleType*, VTupleType*>()};
	FVmCodeGenerator CodeGenerator(Config);

	// Lists of newly created packages and the packages being replaced by new packages
	TArray<Verse::Private::PackageState> CompiledPackages;
	CompiledPackages.Reserve(GlobalProgram->NumPackages());
	TSet<VPackage*> ProcessedExistingPackages;
	ProcessedExistingPackages.Reserve(GlobalProgram->NumPackages());

	// Generate bytecode for compilation units (SCCs of packages) in dependency order.
	TMap<const uLang::CScope*, Verse::FGlobalInitializer> GlobalInitializers;
	TArray<TPair<const uLang::CAstPackage*, VPackage*>> SourcePackagesInUnit;
	for (const uLang::CAstCompilationUnit* CompilationUnit : SemanticResult->GetIrProject()->OrderedCompilationUnits())
	{
		const uLang::EPackageRole Role = CompilationUnit->GetRole();

		// Packages in the same unit may reference each other in either direction, so bind placeholders for all of them
		// before compiling any bodies. Otherwise a reference into a not-yet-compiled sibling misses the symbol table.
		SourcePackagesInUnit.Reset();
		for (const uLang::CAstPackage* AstPackage : CompilationUnit->Packages())
		{
			const FUtf8StringView VersePackageName = FULangConversionUtils::ULangStringViewToFUtf8StringView(AstPackage->_Name.ToStringView());
			VPackage* ExistingPackage = GlobalProgram->LookupPackage(VersePackageName);
			if (ExistingPackage)
			{
				ProcessedExistingPackages.Add(ExistingPackage);
			}

			check(AstPackage->_Role == Role); // Semantic analyzer must enforce this
			if (Role == uLang::EPackageRole::External && ensure(ExistingPackage))
			{
				NewProgram.AddPackage(Context, ExistingPackage->GetName(), *ExistingPackage);

				// Note: We don't bind external definitions here, because we only expect to use a few of them.
				// Instead, we look them up on demand in the code generator, and cache them for recurring use.
			}
			else if (Role == uLang::EPackageRole::Source)
			{
				// This package is source - create a new package for it

				const FUtf8StringView PackagePath = FULangConversionUtils::ULangStringViewToFUtf8StringView(AstPackage->_VersePath.ToStringView());
				VPackage& NewPackage = VPackage::New(Context, VUniqueString::New(Context, VersePackageName), VUniqueString::New(Context, PackagePath), 32);
				NewProgram.AddPackage(Context, NewPackage.GetName(), NewPackage);

				Verse::Private::BeginPackageCompile(CompiledPackages, &NewPackage, ExistingPackage);

				if (BuildContext._Params._bGenerateDigests)
				{
					GenerateDigestForPackage(Config, *AstPackage, NewPackage);
				}

				FPackageScope PackageScope = Context.SetCurrentPackage(&NewPackage);
				NewPackage.RecordCells(Context);

				TArray<const uLang::CDefinition*>& Definitions = DefinitionsPerPackage.FindOrAdd(AstPackage);
				CodeGenerator.PreparePackage(Definitions, NewPackage);
				SourcePackagesInUnit.Emplace(AstPackage, &NewPackage);
			}
		}

		for (const TPair<const uLang::CAstPackage*, VPackage*>& SourcePackage : SourcePackagesInUnit)
		{
			const uLang::CAstPackage* AstPackage = SourcePackage.Key;
			VPackage& NewPackage = *SourcePackage.Value;

			FPackageScope PackageScope = Context.SetCurrentPackage(&NewPackage);
			InitFunctions.AddValue(Context, CodeGenerator.CompilePackage(AstPackage, DefinitionsPerPackage.FindOrAdd(AstPackage), GlobalInitializers, NewPackage, AllProcedures));
		}
	}

	// Also transfer all those packages to the new program that were not part of the current build
	// This way, GlobalProgram retains packages forever until specifically told to release them
	if (ProcessedExistingPackages.Num() < GlobalProgram->NumPackages())
	{
		for (uint32 PackageIndex = 0; PackageIndex < GlobalProgram->NumPackages(); ++PackageIndex)
		{
			VPackage& ExistingPackage = GlobalProgram->GetPackage(PackageIndex);
			if (!ProcessedExistingPackages.Contains(&ExistingPackage))
			{
				NewProgram.AddPackage(Context, ExistingPackage.GetName(), ExistingPackage);
			}
		}
	}

	bool bTraceModuleTopLevel = Verse::CVarTrace.GetValueOnAnyThread() && !Verse::CVarTraceSkipModuleTopLevel.GetValueOnAnyThread();
	TGuardConsoleVariable<bool> GuardTrace(Verse::CVarTrace.AsVariable(), bTraceModuleTopLevel);

	// The compiler does not yet support recovering from errors after this point: SOL-9554
	AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState SavedRetry = AutoRTFM::ForTheRuntime::GetRetryTransaction();
	AutoRTFM::ForTheRuntime::SetRetryTransaction(AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState::NoRetry);
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetRetryTransaction(SavedRetry);
	};

	RunningContext.EnterVM([&] {
		Verse::Private::EndPackageCompile(CompiledPackages);

		// Finally, replace global program with new program
		GlobalProgram.Set(Context, &NewProgram);

		// Bind the `task` class early, before running module top levels.
		// This relies on the code generator eagerly allocating VClasses when possible,
		// and on `task` being compiled after its dependencies to take advantage of this.
		const uLang::CClass* SemanticTask = SemanticResult->GetTaskClass();
		if (SemanticTask)
		{
			VClass* TaskClass = CodeGenerator.Lookup(SemanticTask).DynamicCast<VClass>();
			checkf(TaskClass, TEXT("Task class was compiled too early."));
			VTask::BindStruct(Context, *TaskClass);
		}
		else
		{
			VTask::BindStructTrivial(Context);
		}

		uLang::CEnumeration* AccessorEnumDef = SemanticResult->FindDefinitionByVersePath<uLang::CEnumeration>("/Verse.org/Verse/accessor");
		if (AccessorEnumDef)
		{
			VEnumeration* AccessorEnum = CodeGenerator.Lookup(AccessorEnumDef).DynamicCast<VEnumeration>();
			checkf(AccessorEnum, TEXT("Could not find compiled Eaccessor enum."));
			VAccessorRef::AccessorEnum.Set(Context, &AccessorEnum->GetEnumeratorChecked(0));
		}

		// Now initialize the compilation units.
		// Note: Now that we're invoking the interpreter, we may do a handshake.
		int32 InitFunctionIndex = 0;
		for (const uLang::CAstCompilationUnit* CompilationUnit : SemanticResult->GetIrProject()->OrderedCompilationUnits())
		{
			if (CompilationUnit->GetRole() != uLang::EPackageRole::Source)
			{
				continue;
			}

			// Bind any native definitions in the compilation unit, of kinds which do not depend on other definitions.
			// The code generator added these values to the new VProgram, which was written to GlobalProgram above.
			for (const uLang::CAstPackage* AstPackage : CompilationUnit->Packages())
			{
				const FUtf8StringView VersePackageName = FULangConversionUtils::ULangStringViewToFUtf8StringView(AstPackage->_Name.ToStringView());
				VPackage* CurrentPackage = GlobalProgram->LookupPackage(VersePackageName);
				FPackageScope PackageScope = RunningContext.SetCurrentPackage(CurrentPackage);

				TSet<const uLang::CModulePart*> NativeParts;
				for (const uLang::CDefinition* Definition : *DefinitionsPerPackage.Find(AstPackage))
				{
					if (Definition->IsNative())
					{
						switch (Definition->GetKind())
						{
							case uLang::CDefinition::EKind::Data:
							case uLang::CDefinition::EKind::Function:
								NativeParts.Add(Definition->_EnclosingScope.GetModulePart());
								break;
							case uLang::CDefinition::EKind::Enumeration:
								CodeGenerator.Lookup(Definition).StaticCast<VEnumeration>().GetOrCreateUEType<UEnum>(RunningContext);
								break;
						}
					}
				}
				for (const uLang::CModulePart* Scope : NativeParts)
				{
					EVersePackageType PackageType;
					FUtf8String PackageName = FUtf8String(Verse::Names::GetUPackagePath(VersePackageName, &PackageType));

					Verse::uLangUtils::TImportAs<UVerseClass> ImportAs(Config.Diagnostics.Get(), &Config.InProgram, Scope->GetModule(), Scope, Scope);
					if (ImportAs.Type != nullptr)
					{
						uLang::CUTF8String AssetName = Scope->GetScopePath('/', uLang::CScope::EPathMode::PackageRelative);
						TUtf8StringBuilder<Names::DefaultNameLength> Builder;
						Builder << CurrentPackage->GetRootPath().AsStringView();
						if (AssetName.IsFilled())
						{
							Builder << '/' << AssetName.AsCString();
						}
						ImportAs.Type->BindVerseCallableFunctions(CurrentPackage, Builder.ToView());
					}
					else
					{
						uLang::UTF8Char ModuleSeparator = PackageType == EVersePackageType::VNI ? '_' : '-';
						uLang::CUTF8String AssetName = Scope->GetScopePath(ModuleSeparator, uLang::CScope::EPathMode::PackageRelative);
						if (AssetName.IsEmpty())
						{
							AssetName = Verse::FPackageName::RootModuleClassName;
						}

						FTopLevelAssetPath AssetPath(FName(PackageName), FULangConversionUtils::ULangStrToFName(AssetName));
						Engine->TryBindVniModule(CurrentPackage, AssetPath);
					}
				}
			}

			// Run module top levels, constructing the remaining definitions and doing their native binding.
			for (const uLang::CAstPackage* AstPackage : CompilationUnit->Packages())
			{
				const FUtf8StringView VersePackageName = FULangConversionUtils::ULangStringViewToFUtf8StringView(AstPackage->_Name.ToStringView());
				VPackage* Package = GlobalProgram->LookupPackage(VersePackageName);
				FPackageScope PackageContext = RunningContext.SetCurrentPackage(Package);

				UObject* Outer = Package->GetOrCreateUPackage(Context);
				FInstantiationScope InitCtx(FInstantiationContext(Outer, RF_Public));

				VFunction& Function = InitFunctions.GetValue(InitFunctionIndex++).StaticCast<VFunction>();
				FOpResult Result = FOpResult::Error;
				{
					// A build releases its execution block to run the package's definitions, which construct attribute values.
					const verse::FScopedAllowExecutionForBuild AllowExecutionForBuild;
					Result = Function.InvokeWithSelf(RunningContext, Function.Self.Get(), VFunction::Args(), {}, {}, /*bRequireConcreteEffectToken*/ false);
				}
				if (Result.IsError())
				{
					BuildContext._Diagnostics->AppendGlitch(
						{uLang::EDiagnostic::ErrAssembler_RuntimeError, uLang::CUTF8String("Runtime error while evaluating module.")},
						{AstPackage});
					return;
				}
				V_DIE_UNLESS(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 42);

				Package->ApplyRedirects();
			}
		}

		V_DIE_IF(Context.NativeFrame()->EffectToken.IsPlaceholder());
	});
	EnsureStillAliveHere(&InitFunctions);
	if (BuildContext._Diagnostics->HasErrors())
	{
		return;
	}

	VFunction& GlobalInitializerFunction = CodeGenerator.CompileGlobalInitializers(GlobalInitializers, AllProcedures);
	if (BuildContext._Diagnostics->HasErrors())
	{
		return;
	}

	FOpResult LinkResult = FOpResult::Error;
	VTask* LinkTask = nullptr;
	{
		// A build releases its execution block to run the global initializers, here and at each resume below.
		const verse::FScopedAllowExecutionForBuild AllowExecutionForBuild;
		RunningContext.EnterVM([&] {
			LinkResult = GlobalInitializerFunction.Spawn(RunningContext, VFunction::Args());
			if (LinkResult.IsError())
			{
				return;
			}
			V_DIE_UNLESS(LinkResult.Kind == FOpResult::Yield);
			LinkTask = &LinkResult.Value.StaticCast<VTask>();
		});
	}
	while (!LinkResult.IsError() && !LinkTask->Completed())
	{
		FTopLevelAssetPath ImportPath = RunningContext.PopImport();
		UObject* ImportClass = StaticLoadAsset(nullptr, ImportPath);

		const verse::FScopedAllowExecutionForBuild AllowExecutionForBuild;
		RunningContext.EnterVM([&] {
			LinkResult = LinkTask->Resume(RunningContext, CastChecked<UStruct>(ImportClass));
			if (LinkResult.IsError())
			{
				return;
			}
			V_DIE_UNLESS(LinkResult.Kind == FOpResult::Yield);
		});
	}
	if (LinkResult.IsError())
	{
		BuildContext._Diagnostics->AppendGlitch(
			{uLang::EDiagnostic::ErrAssembler_RuntimeError, uLang::CUTF8String("Runtime error while evaluating module.")});
		return;
	}
	V_DIE_UNLESS(LinkTask->Result.Get().IsInt32() && LinkTask->Result.Get().AsInt32() == 42);
	EnsureStillAliveHere(&GlobalInitializerFunction);

	// Resolve placeholders in the constant pools
	for (uint32 I = 0; I < AllProcedures.Num(); ++I)
	{
		VProcedure& Procedure = AllProcedures.GetValue(I).StaticCast<VProcedure>();
		for (uint32 J = 0; J < Procedure.NumConstants; ++J)
		{
			TWriteBarrier<VValue>& Slot = Procedure.GetConstantsBegin()[J];
			if (Slot.Get().IsPlaceholder())
			{
				Slot.Set(Config.Context, Slot.Get().Follow());
			}
		}
	}

	for (Verse::Private::PackageState& PackageState : CompiledPackages)
	{
		VPackage* Package = PackageState.NewPackage;
		Verse::NotifyCompiledPackage(Package, Package->GetOrCreateUPackage(Context), {});
	}
}

uLang::ELinkerResult FVerseVmAssembler::Link(const uLang::SBuildContext& BuildContext,
	const uLang::SProgramContext& ProgramContext) const
{
	if (BuildContext._Params._LinkType == uLang::SBuildParams::ELinkParam::Skip)
	{
		return uLang::ELinkerResult::Link_Skipped;
	}

	// Doesn't do anything at the moment. We link in TranslateExpressions for now.
	return uLang::ELinkerResult::Link_Success;
}

void FVerseVmAssembler::GenerateDigestForPackage(const Verse::FVmCodeGeneratorConfig& Config, const uLang::CAstPackage& Package, Verse::VPackage& Scope) const
{
	using namespace Verse;

	// Generate the digest code
	const uLang::CUTF8String* DigestNotes = nullptr; // TODO, asset reflection produces this
	uLang::CUTF8String DigestCode;
	uLang::TArray<const uLang::CAstPackage*> DigestPackageDependencies;
	uLang::DigestGenerator::Generate(Config.InProgram, Package, uLang::DigestGenerator::EDigestGenerationMode::Unfiltered, {}, Config.Diagnostics, DigestNotes, DigestCode, DigestPackageDependencies);

	TArray<FName> DigestPackageDependencyNames;
	for (const uLang::CAstPackage* DependencyPackage : DigestPackageDependencies)
	{
		DigestPackageDependencyNames.Add(FULangConversionUtils::ULangStrToFName(DependencyPackage->_Name));
	}

	// And store it
	Scope.Digest.Emplace(FVersionedDigest{
		.Code = TWriteBarrier<VArray>{Config.Context, VArray::New(Config.Context, FULangConversionUtils::ULangStrToFUtf8StringView(DigestCode))},
		.EffectiveVerseVersion = Package._EffectiveVerseVersion,
		.DependencyPackageNames = MoveTemp(DigestPackageDependencyNames)
    });
}

#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)

namespace
{
struct AUTORTFM_DISABLE FExportFinder : public FReferenceCollector
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	, public Verse::FAbstractVisitor
#endif
{
	FExportFinder(Verse::VPackage* VersePackage, UPackage* InPackage, TArrayView<TObjectPtr<UObject>> Roots)
		: Package(InPackage)
	{
		for (UObject* Root : Roots)
		{
			MarkObject(Root);
		}
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		for (int32 Index = 0; Index < VersePackage->NumDefinitions(); Index++)
		{
			if (Verse::VCell* Cell = VersePackage->GetDefinition(Index).ExtractCell())
			{
				if (Verse::VNamedType* Type = Cell->DynamicCast<Verse::VNamedType>())
				{
					MarkObject(Type->GetUEType<UField>());
				}
				else
				{
					MarkCell(Cell);
				}
			}
			else if (UObject* Object = VersePackage->GetDefinition(Index).ExtractUObject())
			{
				MarkObject(Object);
			}
		}
#endif

		while (Stack.Num() + CellStack.Num() > 0)
		{
			while (!Stack.IsEmpty())
			{
				UObject* Object = Stack.Pop(EAllowShrinking::No);
				// Match GC: an object keeps its class and outer alive, and struct AROs can hold references.
				MarkObject(Object->GetClass());
				MarkObject(Object->GetOuter());
				if (!Object->GetClass()->IsChildOf(UClass::StaticClass()))
				{
					AddPropertyReferencesWithStructARO(Object->GetClass(), Object);
				}
				Object->CallAddReferencedObjects(*this);
			}

			while (!CellStack.IsEmpty())
			{
				Verse::VCell* Cell = CellStack.Pop(EAllowShrinking::No);
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
				Cell->VisitReferences(*this);
#endif
			}
		}
	}

	void MarkObject(UObject* Object)
	{
		if (Object != nullptr && Object->IsIn(Package))
		{
			bool bIsAlreadyInSet;
			Visited.Add(Object, &bIsAlreadyInSet);
			if (!bIsAlreadyInSet)
			{
				Stack.Push(Object);
			}
		}
	}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	void MarkCell(Verse::VCell* Cell)
	{
		if (Cell != nullptr && Cell->GetCppClassInfo()->InstancedCell)
		{
			bool bIsAlreadyInSet;
			CellVisited.Add(Cell, &bIsAlreadyInSet);
			if (!bIsAlreadyInSet)
			{
				CellStack.Add(Cell);
			}
		}
	}
#endif

	// FReferenceCollector interface
	virtual void HandleObjectReference(UObject*& Object, const UObject*, const FProperty*) override { MarkObject(Object); }
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	virtual void HandleVCellReference(Verse::VCell* InCell, const UObject*, const FProperty*) override
	{
		MarkCell(InCell);
	}
#endif
	virtual bool IsIgnoringArchetypeRef() const override
	{
		return false;
	}
	virtual bool IsIgnoringTransient() const override
	{
		return false;
	}
	// End FReferenceCollector interface

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	// Verse::FAbstractVisitor interface
	virtual void VisitNonNull(Verse::VCell* InCell, const TCHAR*) override { MarkCell(InCell); }
	virtual void VisitNonNull(UObject* InObject, const TCHAR*) override { MarkObject(InObject); }
	virtual void VisitAuxNonNull(void*, const TCHAR*) override {}
	virtual bool IsMarked(Verse::VCell*, const TCHAR*) override { return true; }
	virtual void ReportNativeBytes(size_t) override {}
	virtual void MarkNativeStructAsReachable(Verse::VNativeStruct* NativeStruct) override
	{
		AddPropertyReferencesWithStructARO(Verse::VNativeStruct::GetUScriptStruct(*NativeStruct->GetEmergentType()), NativeStruct->GetStruct());
	}
	// End Verse::FAbstractVisitor interface
#endif

	UPackage* Package;
	TArray<UObject*> Stack;
	TSet<UObject*> Visited;
	TArray<Verse::VCell*> CellStack;
	TSet<Verse::VCell*> CellVisited;
};

bool IsNestedInClassDefaultObject(const UObject* Object)
{
	for (const UObject* Outer = Object->GetOuter(); Outer && !Outer->IsA<UPackage>(); Outer = Outer->GetOuter())
	{
		if (Outer->HasAnyFlags(RF_ClassDefaultObject))
		{
			return true;
		}
	}
	return false;
}

/**
 * Verse class default initializers can replace default subobjects. The replaced objects stay RF_Public in the package
 * until GC collects them, so the package's exports, and the imports of packages using its classes, would depend on when
 * GC runs. Marks every public object nested under a CDO that is not reachable from the package's types as transient, so
 * every save of the package and of its importers excludes it.
 */
AUTORTFM_DISABLE void ExcludeUnreachableDefaultSubobjects(const FExportFinder& ExportFinder, UPackage* Package)
{
	TArray<UObject*> Objects;
	GetObjectsWithPackage(Package, Objects, EGetObjectsFlags::IncludeNestedObjects, RF_Transient | RF_Standalone);

	TSet<UObject*> Unreachable;
	for (UObject* Object : Objects)
	{
		if (Object->HasAnyFlags(RF_Public) && !ExportFinder.Visited.Contains(Object) && IsNestedInClassDefaultObject(Object))
		{
			Unreachable.Add(Object);
		}
	}

	for (UObject* Object : Unreachable)
	{
		Object->SetFlags(RF_Transient);
		if (!Unreachable.Contains(Object->GetOuter()))
		{
			Verse::RenameExcludedDefaultSubobject(Object);
		}
	}
}
} // namespace

void Verse::RenameExcludedDefaultSubobject(UObject* Object)
{
	// A class-based unique name (<Class>_N) can match an instance subobject's name, which would make the lookup resolve to
	// this object.
	const FName TrashName = MakeUniqueObjectName(Object->GetOuter(), Object->GetClass(), *FString::Printf(TEXT("TRASH_%s"), *Object->GetName()));
	Object->Rename(*TrashName.ToString(), nullptr, REN_DoNotDirty | REN_DontCreateRedirectors | REN_NonTransactional);
}

extern COREUOBJECT_API TDelegate<void(Verse::VPackage*, UPackage*, TArrayView<UObject*>)> NotifyCompiledVersePackageDelegate;
extern COREUOBJECT_API TMulticastDelegate<void(UPackage*)> OnVersePackageCompiledDelegate;

void Verse::NotifyCompiledPackage(Verse::VPackage* VersePackage, UPackage* Package, TArrayView<TObjectPtr<UObject>> Roots)
{
	const bool bForceCompileFramework = Verse::CVarForceCompileFramework.GetValueOnAnyThread();
	// All class default initializers of the package have run at this point; decide what the cook saves before any save.
	const bool bExcludeUnreachable = Package != nullptr && IsRunningCookCommandlet();
	if (bForceCompileFramework || bExcludeUnreachable)
	{
		FExportFinder ExportFinder(VersePackage, Package, Roots);

		if (bForceCompileFramework)
		{
			// Collect reachable exports, excluding objects which are unreachable but still RF_Public.
			// Verse programs can produce garbage when compiled, and if this garbage were added to the
			// global import store, freeing it would mark the package as not fully loaded, which would
			// cause future imports to incorrectly read its cooked version from disk.
			TArray<UObject*> Exports;
			Exports.Reserve(ExportFinder.Visited.Num());
			for (UObject* Export : ExportFinder.Visited)
			{
				if (Export->HasAllFlags(RF_Public))
				{
					Exports.Add(Export);
				}
			}

			// Let subsequent cooked loads use this package, rather than the corresponding cooked package.
			NotifyCompiledVersePackageDelegate.ExecuteIfBound(VersePackage, Package, Exports);
		}

		if (bExcludeUnreachable)
		{
			ExcludeUnreachableDefaultSubobjects(ExportFinder, Package);
		}
	}

	// Announce the package only now that compilation has succeeded. Doing this at UPackage creation
	// would also announce packages whose compilation later failed, which the cook-on-the-fly server
	// would then accept requests for and be unable to cook.
	if (Package != nullptr)
	{
		OnVersePackageCompiledDelegate.Broadcast(Package);
	}
}
