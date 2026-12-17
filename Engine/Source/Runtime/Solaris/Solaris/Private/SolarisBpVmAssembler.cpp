// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM

// Must include its own header first
#include "SolarisBpVmAssembler.h"
#include "SolarisCodeGenerator.h"
#include "SolarisUtilLibrary.h"
#include "SolarisRuntime.h"
#include "SolarisAssemblerTypes.h"
#include "SolarisClassGenerator.h"
#include "SolarisDebugDatabase.h"
#include "VerseDigest.h"
#include "ULangUEUtils.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMPackageTypes.h"

#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/CoreMisc.h"
#include "Misc/App.h"
#include "Interfaces/IPluginManager.h"
#if WITH_EDITOR
	#include "Interfaces/ITargetPlatform.h"
	#include "Interfaces/ITargetPlatformManagerModule.h"
#endif

#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Common/Text/Unicode.h"
#include "uLang/CompilerPasses/CompilerTypes.h" // for SBuildContext
#include "uLang/Toolchain/Toolchain.h"
#include "uLang/SemanticAnalyzer/DigestGenerator.h"
#include "uLang/SourceProject/PackageRole.h"
#include "uLang/SourceProject/VerseVersion.h"
#include "uLang/SourceProject/UploadedAtFNVersion.h"
#include "uLang/Common/Text/TextRange.h"

// Whether the code of Package (the package a function, wrapper or class belongs to) gets AutoRTFM bytecode: the build's
// switch, and for a BPVerse package the host's choice too (SBuildParams::_bGenerateAutoRTFMBytecodeForBPVerse).
static bool ShouldGenerateAutoRTFMBytecode(const uLang::SBuildContext& BuildContext, const uLang::CAstPackage* Package)
{
	const uLang::SBuildParams& Params = BuildContext._Params;
	return Params._bGenerateAutoRTFMBytecode && (Params._bGenerateAutoRTFMBytecodeForBPVerse || !Package || Package->_Dialect != uLang::EVerseDialect::BPVerse);
}

DEFINE_LOG_CATEGORY_STATIC(LogSolarisAssembler, Log, All);

// This CVar controls whether or not debug data should be generated for `epic_internal` functions.
static int32 AlwaysGenerateVerseDebugData = 0;
static FAutoConsoleVariableRef CVarAlwaysGenerateVerseDebugData(
	TEXT("Verse.Diagnostics.AlwaysGenerateVerseDebugData"),
	AlwaysGenerateVerseDebugData,
	TEXT("(Debug only) If nonzero, this forces generation of debug data for all Verse code. Do not set to `true` in production."));

//====================================================================================
// FSolarisBlueprintAssembler Implementation
//====================================================================================

FSolarisBlueprintAssembler::FSolarisBlueprintAssembler(TSharedPtr<FSolarisRuntime> InTargetRuntime)
	: TargetRuntime(::MoveTemp(InTargetRuntime))
{
}

AUTORTFM_DISABLE static void ReportFunctionAlreadyGeneratedGlitch(
	const uLang::CFunction* const Function,
	const UFunction* UEFunction,
	const uLang::SBuildContext& BuildContext,
	const FSolClassGenerator& ClassGenerator)
{
	ULANG_ASSERTF(Function != nullptr, "Verse function is null during BPVM binding");

	const bool bReportAsErrors = VerseFN::UploadedAtFNVersion::EnforceUECaseInsensitiveNames(Function->GetPackage()->_UploadedAtFNVersion);

	TArray<const uLang::CFunction*> VerseFunctions = ClassGenerator.GatherBoundFunctionsForUEFunction(UEFunction);
	if (VerseFunctions.Num() > 1)
	{
		bool bFoundCaseInsensitiveAlias = false;
		uLang::CUTF8StringBuilder FunctionNames;

		bool bFirst = true;
		for (const uLang::CFunction* VerseFunction : VerseFunctions)
		{
			if (!bFirst) {
				FunctionNames.Append('\n');
			}
			bFirst = false;

			FunctionNames.Append('\t');
			FunctionNames.Append(VerseFunction->GetDecoratedName());

			if (VerseFunction != Function)
			{
				bFoundCaseInsensitiveAlias = bFoundCaseInsensitiveAlias || VerseFunction->AsNameStringView().IsEqualCaseIndependent(Function->AsNameStringView());
			}
		}

		if (bFoundCaseInsensitiveAlias)
		{
			if (bReportAsErrors)
			{
				BuildContext._Diagnostics->AppendGlitch(
					uLang::SGlitchResult(uLang::EDiagnostic::ErrToolchain_Internal, uLang::CUTF8String("Found multiple functions that map to the same target function. Please rename the function to be case insensitive unique. See:\n%s", FunctionNames.AsCString())),
					uLang::SGlitchLocus(Function->GetIrNode()));
			}
			else
			{
				BuildContext._Diagnostics->AppendGlitch(
					uLang::SGlitchResult(uLang::EDiagnostic::WarnSemantic_CaseInsensitiveNames, uLang::CUTF8String("Multiple functions were found to be named the same; differing only in casing; this will not be supported in a future version. Please rename the functions to have unique names. See:\n%s", FunctionNames.AsCString())),
					uLang::SGlitchLocus(Function->GetIrNode()));
			}
		}
		else
		{
			if (bReportAsErrors)
			{
				BuildContext._Diagnostics->AppendGlitch(
					uLang::SGlitchResult(uLang::EDiagnostic::ErrToolchain_Internal, uLang::CUTF8String("Found multiple functions that map to the same target function. See:\n%s", FunctionNames.AsCString())),
					uLang::SGlitchLocus(Function->GetIrNode()));
			}
			else
			{
				BuildContext._Diagnostics->AppendGlitch(
					uLang::SGlitchResult(uLang::EDiagnostic::WarnSemantic_CaseInsensitiveNames, uLang::CUTF8String("Found multiple functions that map to the same target function; this will not be supported in a future version. See:\n%s", FunctionNames.AsCString())),
					uLang::SGlitchLocus(Function->GetIrNode()));
			}
		}
	}
	else
	{
		if (bReportAsErrors)
		{
			const uLang::CUTF8String FunctionName = Function->GetDecoratedName();
			BuildContext._Diagnostics->AppendGlitch(
				uLang::SGlitchResult(uLang::EDiagnostic::ErrToolchain_Internal, uLang::CUTF8String("Code generation for function `%s` is happening multiple times.", FunctionName.AsCString())),
				uLang::SGlitchLocus(Function->GetIrNode()));
		}
		else
		{
			const uLang::CUTF8String FunctionName = Function->GetDecoratedName();
			BuildContext._Diagnostics->AppendGlitch(
				uLang::SGlitchResult(uLang::EDiagnostic::WarnSemantic_CaseInsensitiveNames, uLang::CUTF8String("Code generation for function `%s` is happening multiple times; this will not be supported in a future version.", FunctionName.AsCString())),
				uLang::SGlitchLocus(Function->GetIrNode()));
		}
	}
}

AUTORTFM_DISABLE static void MaybeReportCaseInsensitiveOverrideGlitch(
	const uLang::CFunction* Function,
	const UFunction* UEFunction,
	const uLang::SBuildContext& BuildContext,
	const FSolClassGenerator& ClassGenerator)
{
	if (Function->IsCoercion())
	{
		// This will be checked on the original function.
		return;
	}

	UFunction* OverriddenUEFunction = nullptr;
	if (!Function->IsCoercedOverride())
	{
		if (const uLang::CFunction* OverriddenFunction = Function->GetOverriddenDefinition())
		{
			OverriddenFunction = OverriddenFunction->GetPrototypeDefinition();
			if (const FSolarisFunctionBindingData* OverriddenBindingData = ClassGenerator.FindBindingDataForFunction(OverriddenFunction, &OverriddenFunction->_EnclosingScope))
			{
				OverriddenUEFunction = OverriddenBindingData->GetUEFunctionNullable();
			}
		}
	}

	UFunction* FoundUEFunction = nullptr;
	UClass* Class = UEFunction->GetOuterUClass();
	if (UClass* SuperClass = Class->GetSuperClass())
	{
		FoundUEFunction = SuperClass->FindFunctionByName(UEFunction->GetFName());
	}
	if (!FoundUEFunction)
	{
		for (const FImplementedInterface& Interface : Class->Interfaces)
		{
			FoundUEFunction = Interface.Class->FindFunctionByName(UEFunction->GetFName());
			if (FoundUEFunction)
			{
				break;
			}
		}
	}

	if (OverriddenUEFunction != FoundUEFunction)
	{
		if (VerseFN::UploadedAtFNVersion::RejectCaseInsensitiveOverrides(Function->GetPackage()->_UploadedAtFNVersion))
		{
			BuildContext._Diagnostics->AppendGlitch(
				uLang::SGlitchResult(uLang::EDiagnostic::ErrToolchain_Internal, uLang::CUTF8String("Function `%s` maps to an unrelated function in a superclass. Please rename the function to be case insensitive unique.", *Function->GetDecoratedName())),
				uLang::SGlitchLocus(Function->GetIrNode()));
		}
	}
}

/**
 * The task-init and `Update` bytecode of the wrapper coroutines that `spawn` of a reflected latent function needed
 * (FSolarisLatentSpawnWrapper): the same two bodies a Verse coroutine gets, with the `Update` body emitted from the
 * UFunction's shape rather than an AST.
 */
AUTORTFM_DISABLE static void GenerateByteCodeForLatentSpawnWrappers(
	const uLang::SBuildContext& BuildContext,
	const uLang::TSRef<uLang::CSemanticProgram>& SemanticProgram,
	const SolarisIntrinsicMappings::FSemanticFunctionMap& IntrinsicFunctionMap,
	FSolClassGenerator& ClassGenerator)
{
	for (const FSolarisLatentSpawnWrapper* Wrapper : ClassGenerator.TakeLatentSpawnWrappersPendingCode())
	{
		UClass* TaskClass = CastChecked<UClass>(Wrapper->TaskClass.UEObject);
		const bool bGenerateAutoRTFMBytecode = ShouldGenerateAutoRTFMBytecode(BuildContext, Wrapper->Package);
		if (Wrapper->InitFunction->Script.IsEmpty())
		{
			FCodeGenerator InitCodeGenerator(
				*Wrapper->Package,
				Wrapper->InitFunction,
				Wrapper->InitFunction,
				nullptr,
				nullptr,
				nullptr,
				SemanticProgram->InstantiateTaskType(Wrapper->ResultType),
				uLang::EffectSets::Computes,
				Wrapper->SemanticFunction,
				SemanticProgram,
				IntrinsicFunctionMap,
				ClassGenerator,
				BuildContext);

			InitCodeGenerator.CodegenBeginVerseSTM();
			InitCodeGenerator.EmitTaskInitFunction(TaskClass, /*bIsInstanceMethod*/ false);
			InitCodeGenerator.CodegenEndVerseSTM();
			if (bGenerateAutoRTFMBytecode)
			{
				InitCodeGenerator.CodegenBeginAutoRTFM();
				InitCodeGenerator.EmitTaskInitFunction(TaskClass, /*bIsInstanceMethod*/ false);
				InitCodeGenerator.CodegenEndAutoRTFM();
			}
		}
		if (Wrapper->TaskClass.TaskUpdateFunction->Script.IsEmpty())
		{
			FCodeGenerator UpdateCodeGenerator(
				*Wrapper->Package,
				Wrapper->TaskClass.TaskUpdateFunction,
				TaskClass,
				nullptr,
				nullptr,
				nullptr,
				Wrapper->ResultType,
				Wrapper->SemanticFunction->_Signature.GetFunctionType()->GetEffects(),
				Wrapper->SemanticFunction,
				SemanticProgram,
				IntrinsicFunctionMap,
				ClassGenerator,
				BuildContext);

			UpdateCodeGenerator.CodegenBeginVerseSTM();
			UpdateCodeGenerator.EmitLatentSpawnWrapperUpdate(*Wrapper);
			UpdateCodeGenerator.CodegenEndVerseSTM();
			if (bGenerateAutoRTFMBytecode)
			{
				UpdateCodeGenerator.CodegenBeginAutoRTFM();
				UpdateCodeGenerator.EmitLatentSpawnWrapperUpdate(*Wrapper);
				UpdateCodeGenerator.CodegenEndAutoRTFM();
			}
		}
	}
}

AUTORTFM_DISABLE static void GenerateByteCodeForFunction(
	const uLang::CFunction* Function,
	const uLang::CScope* Scope,
	const uint32_t PackageRevision,
	const uLang::SBuildContext& BuildContext,
	const uLang::TSRef<uLang::CSemanticProgram>& SemanticProgram,
	const SolarisIntrinsicMappings::FSemanticFunctionMap& IntrinsicFunctionMap,
	FSolClassGenerator& ClassGenerator,
	const TSharedPtr<FSolarisRuntime>& TargetRuntime)
{
	FSolarisFunctionBindingData* BindingData = ClassGenerator.FindBindingDataForFunction(Function, Scope);
	if (!BindingData || !BindingData->GetUEFunctionNullable())
	{
		return;
	}

	// If body didn't change, and no signatures either, no need to regenerate byte code
	if (!ClassGenerator.AnyNewFunctionsGenerated() && Function->GetBodyRevision() == PackageRevision)
	{
		return;
	}

	if (!BindingData->GetUEFunctionChecked()->Script.IsEmpty())
	{
		if (!EnumHasAnyFlags(BindingData->GetUEFunctionChecked()->GetOuterUClass()->ClassFlags, CLASS_Native))
		{
			// UE UFunctions are named by case-insensitive FNames which means two Verse functions that only differ by case
			// can collapse onto the same UFunction during code-gen. This manifests as a function being code-gen'ed twice.
			ReportFunctionAlreadyGeneratedGlitch(Function, BindingData->GetUEFunctionChecked(), BuildContext, ClassGenerator);
		}
		return;
	}

	MaybeReportCaseInsensitiveOverrideGlitch(Function, BindingData->GetUEFunctionChecked(), BuildContext, ClassGenerator);

	UFunction* UEFunction = BindingData->GetUEFunctionChecked();
	FProperty* ParmProperty = BindingData->ParmProperty;
	bool bIsCodeGeneratorOk = true;

	const uLang::CAstPackage& Package = *Function->GetPackage();
	const bool bGenerateAutoRTFMBytecode = ShouldGenerateAutoRTFMBytecode(BuildContext, &Package);

	// If this function is async, generate its body in its task class's update function, and
	// generate the function itself to just initialize the task class.
	if (BindingData->TaskClass)
	{
		UEFunction = BindingData->TaskClass->TaskUpdateFunction;
		ParmProperty = BindingData->TaskClass->ParmProperty;

		// occasionally multiple binding datas point to the same UEFunction so we
		// only want to generate the code if it hasn't already been generated
		if (BindingData->GetUEFunctionChecked()->Script.IsEmpty())
		{
			// Emit bytecode for the body of the function
			FCodeGenerator TaskInitCodeGenerator(
				Package,
				BindingData->GetUEFunctionChecked(),
				BindingData->GetUEFunctionChecked(),
				BindingData->ParmProperty,
				BindingData->InstancingGraphParmProperty,
				BindingData->CurrentlyInstantiatedObjectParmProperty,
				SemanticProgram->InstantiateTaskType(&Function->_Signature.GetFunctionType()->GetReturnType()),
				uLang::EffectSets::Computes,
				Function,
				SemanticProgram,
				IntrinsicFunctionMap,
				ClassGenerator,
				BuildContext);

			UClass* TaskClass = CastChecked<UClass>(BindingData->TaskClass->UEObject);
			const bool bIsInstanceMethod = Function->IsInstanceMember();

			TaskInitCodeGenerator.CodegenBeginVerseSTM();
			TaskInitCodeGenerator.EmitTaskInitFunction(TaskClass, bIsInstanceMethod);
			bIsCodeGeneratorOk = TaskInitCodeGenerator.CodegenEndVerseSTM();
			if (bGenerateAutoRTFMBytecode)
			{
				TaskInitCodeGenerator.CodegenBeginAutoRTFM();
				TaskInitCodeGenerator.EmitTaskInitFunction(TaskClass, bIsInstanceMethod);
				bIsCodeGeneratorOk &= TaskInitCodeGenerator.CodegenEndAutoRTFM();
			}
		}
	}

	// A function reached through an entry stub (FSolarisFunctionBindingData::EEntryStubKind) also has that stub: for a Verse override
	// of a reflected UFunction, the override UFunction with the reflected name and shape the engine's name-based dispatch lands on,
	// which calls the Verse function or spawns the task of a `<suspends>` one; for a `<suspends>` RPC, the plain function under the
	// method's name that callers and the engine's RPC routing go through, which spawns the task.
	if (UFunction* EntryStub = BindingData->EntryStubFunction; EntryStub && EntryStub->Script.IsEmpty())
	{
		FCodeGenerator StubCodeGenerator(
			Package,
			EntryStub,
			EntryStub,
			nullptr,
			nullptr,
			nullptr,
			&SemanticProgram->_voidType,
			uLang::EffectSets::Computes,
			Function,
			SemanticProgram,
			IntrinsicFunctionMap,
			ClassGenerator,
			BuildContext);
		auto EmitEntryStub = [&StubCodeGenerator, BindingData]()
		{
			if (BindingData->EntryStubKind == FSolarisFunctionBindingData::EEntryStubKind::RpcCoroutine)
			{
				StubCodeGenerator.EmitRpcEntryStub(BindingData->GetUEFunctionChecked());
			}
			else
			{
				StubCodeGenerator.EmitReflectedOverride(BindingData->GetUEFunctionChecked());
			}
		};

		StubCodeGenerator.CodegenBeginVerseSTM();
		EmitEntryStub();
		bIsCodeGeneratorOk &= StubCodeGenerator.CodegenEndVerseSTM();
		if (bGenerateAutoRTFMBytecode)
		{
			StubCodeGenerator.CodegenBeginAutoRTFM();
			EmitEntryStub();
			bIsCodeGeneratorOk &= StubCodeGenerator.CodegenEndAutoRTFM();
		}
	}

	if (BindingData->bIsNative)
	{
		// Temporarily binding to a catch-all, asserting function to notify and recover from mis-executing unready/unbound script.
		BindingData->GetUEFunctionChecked()->SetNativeFunc(&USolarisUtilLibrary::execUnboundFunction);
		return;
	}

	// NOTE: (yiliang.siew) We generate debug data all the time now since we want to be able to have debug data on the server,
	// even in cooked data. This is so that we can generate debug callstacks when we encounter Verse runtime errors. The only
	// case where we don't is for `epic_internal` functions, which we will still mask away from end-users.
	const bool bGenerateDebugData = BuildContext._Params._bGenerateDebugData
		&& (AlwaysGenerateVerseDebugData
			|| (TargetRuntime && TargetRuntime->IsDebuggingAllowed() && Package._VerseScope != uLang::EVerseScope::InternalAPI));

	// Keep track of source locations and their byte code offsets if requested
	FDebugMap DebugMap;

	// Run inside local scope so that the code generator finalizes itself before the debug database is updated
	if (Function->GetBodyIr())
	{
		// Emit bytecode for the body of the function
		UStruct* TargetContext;
		if (const TOptional<FVerseTaskClassBinding>& TaskClass = BindingData->TaskClass)
		{
			TargetContext = TaskClass->UEObject;
		}
		else
		{
			TargetContext = UEFunction;
		}
		FCodeGenerator CodeGenerator(
			Package,
			UEFunction,
			TargetContext,
			ParmProperty,
			BindingData->InstancingGraphParmProperty,
			BindingData->CurrentlyInstantiatedObjectParmProperty,
			Function->_Signature.GetReturnType(),
			Function->_Signature.GetFunctionType()->GetEffects(),
			Function,
			SemanticProgram,
			IntrinsicFunctionMap,
			ClassGenerator,
			BuildContext,
			bGenerateDebugData ? &DebugMap : nullptr);

		CodeGenerator.CodegenBeginVerseSTM();
		CodeGenerator.EmitFunctionBody(Function);
		bIsCodeGeneratorOk &= CodeGenerator.CodegenEndVerseSTM();
		if (bGenerateAutoRTFMBytecode)
		{
			CodeGenerator.CodegenBeginAutoRTFM();
			CodeGenerator.EmitFunctionBody(Function);
			bIsCodeGeneratorOk &= CodeGenerator.CodegenEndAutoRTFM();
		}
	}

	// Merge debug map if requested
	if (bIsCodeGeneratorOk && bGenerateDebugData)
	{
		const Verse::Vst::Node* FunctionVstNode = Function->GetIrNode()->GetMappedVstNode();
		if (ULANG_ENSURE(FunctionVstNode))
		{
			const uLang::CUTF8StringView SnippetPath = FunctionVstNode->GetSnippetPath();
			if (ULANG_ENSURE(SnippetPath.IsFilled()))
			{
				const Verse::Vst::Package& VstPackage = Package.GetMappedVstNode()->As<Verse::Vst::Package>();
				// Make the snippet path relative to the containing package and normalize, so it can be generated on one machine and used on another
				uLang::CUTF8String NormalizedSnippetPath = uLang::FilePathUtils::NormalizePath(SnippetPath);
				uLang::CUTF8String RelativeSnippetPath = uLang::FilePathUtils::ConvertFullPathToRelative(NormalizedSnippetPath, VstPackage.GetDirPath());
				// Store the package-relative path so debug data is portable across machines. Synthetic
				// in-memory snippets (e.g. `snippet{}`-macro `SnippetNNNN`) have no file under the dir and
				// stay as their already-relative path. A dir-rooted package should never store an absolute path.
				const uLang::CUTF8String& StoredSnippetPath = RelativeSnippetPath.IsFilled() ? RelativeSnippetPath : NormalizedSnippetPath;
				// A snippet on a different drive from its package (e.g. a writable copy on D: of a package on G:) has no relative form.
				auto HasDriveLetter = [](const uLang::CUTF8StringView Path) { return Path.ByteLen() >= 2 && Path[1] == ':'; };
				const bool bOnDifferentDrive = HasDriveLetter(NormalizedSnippetPath) && HasDriveLetter(VstPackage.GetDirPath())
					&& uLang::CUnicode::ToUpper_ASCII(NormalizedSnippetPath[0]) != uLang::CUnicode::ToUpper_ASCII(VstPackage.GetDirPath()[0]);
				ULANG_ENSUREF(VstPackage.GetDirPath().IsEmpty() || bOnDifferentDrive || uLang::FilePathUtils::IsPathRelative(StoredSnippetPath), "Snippet path `%.*s` is not a subpath of package directory `%.*s`.", SnippetPath.ByteLen(), SnippetPath.Data(), VstPackage.GetDirPath().ByteLen(), VstPackage.GetDirPath().Data());
				FName VersePackageName(*Package._Name);
				TSharedPtr<FSolarisDebugDatabase> DebugDatabase = TargetRuntime->GetOrCreateDebugDatabase();
				FSolarisDebugDatabase::EPackageId PackageId = DebugDatabase->FindOrAddPackage(VersePackageName);
				FSolarisDebugDatabase::ESnippetId SnippetId = DebugDatabase->FindOrAddSnippet(PackageId, StoredSnippetPath);
				FSolarisDebugDatabase::EFunctionId FunctionId = DebugDatabase->FindOrAddFunction(PackageId, UEFunction);
				if (FunctionId != FSolarisDebugDatabase::EFunctionId::Unspecified)
				{
					for (const FTracepoint& Tracepoint : DebugMap.Tracepoints)
					{
						DebugDatabase->AddTracepoint(SnippetId, Tracepoint.TextPosition, FunctionId, Tracepoint.ByteCodeOffset);
					}
				}
			}
		}
	}
}

void FSolarisBlueprintAssembler::TranslateExpressions(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult, const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const
{
	if (BuildContext._Params._bGenerateDigests && !BuildContext._Params._bGenerateCode)
	{
		TranslateExpressions_JustDigest(SemanticResult,BuildContext,ProgramContext);
	}
	else
	{
	#if  WITH_EDITORONLY_DATA
		// real phase 0: store off identities so we can preserve artifacts and 
		// avoid recreating parts of the object graph that are in use:
		if (TargetRuntime)
		{
			TargetRuntime->StoreIdentities(SemanticResult);
		}
	#endif // WITH_EDITORONLY_DATA
		TranslateExpressions_GenerateCode(SemanticResult, BuildContext, ProgramContext);
	}
}
void FSolarisBlueprintAssembler::GenerateDigestForPackage(uLang::CSemanticProgram& SemanticResult, const uLang::CAstPackage& Package, const uLang::SBuildContext& BuildContext) const
{
	static const struct
	{
		const FString EngineContentDir = FPaths::EngineContentDir();
		const FString EngineRuntimeSourceDir = FPaths::EngineSourceDir() + TEXT("Runtime/");
		const FString EnginePluginsDir = FPaths::EnginePluginsDir();
		const FString EnginePluginsDirRestricted = FPaths::EngineDir() + TEXT("Restricted/NotForLicensees/Plugins/");
		const FString ProjectContentDir = FPaths::ProjectContentDir();
		const FString ProjectPluginsDir = FPaths::ProjectPluginsDir();
	} EngineOrProjectPaths{};

	const Verse::Vst::Package& VstPackage = Package.GetMappedVstNode()->As<Verse::Vst::Package>();
	const Verse::Vst::Project& VstProject = *VstPackage.GetParentOfType<Verse::Vst::Project>();
	const FString SourcePath = FULangConversionUtils::ULangStrToFString(VstPackage.GetDirPath());
	const FString ProjectName = FULangConversionUtils::ULangStrToFString(VstProject.GetName());
	const bool IsEngineOrProjectPackage =
		   FPaths::IsUnderDirectory(SourcePath, EngineOrProjectPaths.EngineContentDir)
		|| FPaths::IsUnderDirectory(SourcePath, EngineOrProjectPaths.EngineRuntimeSourceDir)
		|| FPaths::IsUnderDirectory(SourcePath, EngineOrProjectPaths.EnginePluginsDir)
		|| FPaths::IsUnderDirectory(SourcePath, EngineOrProjectPaths.EnginePluginsDirRestricted)
		|| FPaths::IsUnderDirectory(SourcePath, EngineOrProjectPaths.ProjectContentDir)
		|| FPaths::IsUnderDirectory(SourcePath, EngineOrProjectPaths.ProjectPluginsDir);
	// We distinguish here between the name of the Unreal Project FApp::GetProjectName()
	// and the name of the VstProject which could be different, e.g. the name of a UEFN project
	// TODO: (yiliang.siew) We should just get rid of this and bake in the actual project name for the digest - or
	// just not bake it in at all and write out the digests on-demand always in `SerializeSourceProject`.
	const TCHAR* PackageProjectName = IsEngineOrProjectPackage ? FApp::GetProjectName() : *ProjectName;

	// Generate the digest code
	const uLang::CUTF8String* DigestNotes = TargetRuntime->GetDigestNotes(FName(*Package._Name));
	uLang::CUTF8String DigestCode;
	uLang::TArray<const uLang::CAstPackage*> DigestPackageDependencies;
	uLang::DigestGenerator::Generate(SemanticResult, Package, uLang::DigestGenerator::EDigestGenerationMode::Unfiltered, {}, BuildContext._Diagnostics, DigestNotes, DigestCode, DigestPackageDependencies);

	TArray<FName> DigestPackageDependencyNames;
	for (const uLang::CAstPackage* DependencyPackage : DigestPackageDependencies)
	{
		DigestPackageDependencyNames.Add(FULangConversionUtils::ULangStrToFName(DependencyPackage->_Name));
	}

	// And store it in the runtime
	TargetRuntime->AddDigest(FULangConversionUtils::ULangStrToFName(*Package._Name), DigestCode, PackageProjectName, Package._EffectiveVerseVersion, DigestPackageDependencyNames);
}

void FSolarisBlueprintAssembler::TranslateExpressions_JustDigest(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult, const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const
{
	if (!TargetRuntime)
	{
		return;
	}

	for (const uLang::CAstCompilationUnit* CompilationUnit : SemanticResult->GetIrProject()->OrderedCompilationUnits())
	{
		if (CompilationUnit->GetRole() == uLang::EPackageRole::Source)
		{
			for (const uLang::CAstPackage* Package : CompilationUnit->Packages())
			{
				GenerateDigestForPackage(*SemanticResult, *Package, BuildContext);
			}
		}
	}
}

namespace {
	AUTORTFM_DISABLE bool DontCall(const uLang::CExpressionBase* ValueExpr)
	{
		if (const uLang::CExprInvocation* ExprInvocation = AsNullable<uLang::CExprInvocation>(ValueExpr))
		{
			if (const uLang::CExprIdentifierFunction* ExprIdentifierFunction = AsNullable<uLang::CExprIdentifierFunction>(ExprInvocation->GetCallee().Get()))
			{
				return ExprIdentifierFunction->_Function.GetDontCall();
			}
		}
		return false;
	}
}

void FSolarisBlueprintAssembler::TranslateExpressions_GenerateCode(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult, const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const
{
	if (TargetRuntime)
	{
		TargetRuntime->SetProgramRevision(0);
	}

	// Anything to do?
	const uint32_t PackageRevision = TargetRuntime.IsValid() ? TargetRuntime->GetProgramRevision() : 0;
	if (SemanticResult->GetRevision() == PackageRevision)
	{
		// No, bail
		return;
	}

	TSharedRef<Verse::FUObjectGenerator> UObjectGenerator = MakeShared<Verse::FUObjectGenerator>(TargetRuntime, BuildContext._Diagnostics, BuildContext._Params._UploadedAtFNVersion);

	FSolClassGenerator ClassGenerator(SemanticResult, TargetRuntime, BuildContext._Params, BuildContext._Diagnostics, *UObjectGenerator);
	const SolarisIntrinsicMappings::FSemanticFunctionMap IntrinsicFunctionMap = SolarisIntrinsicMappings::MakeSemanticToUnrealFunctionMap(*SemanticResult);

	// Step 1 - Iterate through compilation units (ordered in sequence of dependency) and generate their backend data
	for (const uLang::CAstCompilationUnit* CompilationUnit : SemanticResult->GetIrProject()->OrderedCompilationUnits())
	{
		// We are beginning a new compilation unit which may or may not be source.  The object generator
		// will handle all the tracking of what is source and/or external
		UObjectGenerator->BeginCompilationUnit(CompilationUnit->GetRole());
		for (const uLang::CAstPackage* Package : CompilationUnit->Packages())
		{
			// BeginPackageCompile has already reported the duplicate name.
			if (!UObjectGenerator->BeginPackageCompile(*Package->_Name))
			{
				UObjectGenerator->RollbackChanges();
				return;
			}
		}

		// Step 1a - Generate classes, functions, data-members, etc.
		const TOptional<TArray<const uLang::CScope*>> ScopesProcessed = ClassGenerator.GenerateUClassesForCompilationUnit(CompilationUnit, PackageRevision);
		if (!ScopesProcessed)
		{
			// Errors occurred, clean up generated types as they may be not fully initialized and bail
			// We limit this to source packages only as well since we don't want external packages to release their types as in a cooked build,
			// those types would not get re-generated.
			UObjectGenerator->RollbackChanges();
			return;
		}

		// Step 1b - Generate byte code
		if (CompilationUnit->GetRole() == uLang::EPackageRole::Source)
		{
			for (const uLang::CScope* SemanticScope : *ScopesProcessed)
			{
				const uLang::CAstPackage* SemanticScopePackage = SemanticScope->GetPackage();
				if (!SemanticScopePackage)
				{
					BuildContext._Diagnostics->AppendGlitch(
						uLang::SGlitchResult(
							uLang::EDiagnostic::ErrAssembler_Internal,
							uLang::CUTF8String{"Unable to find package for semantic scope: `%s`", *SemanticScope->GetScopePath('/')}));
					return;
				}
				const bool bGenerateAutoRTFMBytecode = ShouldGenerateAutoRTFMBytecode(BuildContext, SemanticScopePackage);

				const uLang::CClass* AsClass = SemanticScope->AsClass();

				for (const uLang::CFunction* InstFunction : SemanticScope->GetLogicalScope().GetDefinitionsOfKind<uLang::CFunction>())
				{
					if ((InstFunction->GetCompilationUnit() == CompilationUnit) && (InstFunction->GetPackage() == SemanticScopePackage))
					{
						GenerateByteCodeForFunction(
							InstFunction,
							&InstFunction->_EnclosingScope,
							PackageRevision,
							BuildContext,
							SemanticResult,
							IntrinsicFunctionMap,
							ClassGenerator,
							TargetRuntime);
					}
				}

				FSolarisScopeBindingData* ScopeBindingData = ClassGenerator.FindBindingDataForScope(SemanticScope);
				if (ScopeBindingData)
				{
					// Generate bytecode for the class CDO init function.
					if (ScopeBindingData->InitCDOOrStructFactoryFunction)
					{
						FCodeGenerator CodeGenerator(
							*SemanticScopePackage,
							ScopeBindingData->InitCDOOrStructFactoryFunction,
							ScopeBindingData->InitCDOOrStructFactoryFunction,
							nullptr,
							nullptr,
							nullptr,
							&SemanticResult->_voidType,
							uLang::EffectSets::ClassAndInterfaceDefault,
							SemanticScope->ScopeAsDefinition(),
							SemanticResult,
							IntrinsicFunctionMap,
							ClassGenerator,
							BuildContext,
							nullptr,
							ScopeBindingData);

						auto EmitMemberAssignments = [ScopeBindingData, &CodeGenerator](UVerseClass* VerseClass)
						{
							if (ScopeBindingData->UEObject->IsA<UClass>())
							{
								// It's a class - let's generate the CDO init function
								for (const FSolarisScopeBindingData::FDataMemberInitializer& Initializer : ScopeBindingData->DataMemberInitializers)
								{
									// There is no information in digests if data members have accessors or not. The code for data members in interfaces
									// assumes no accessors and generates initialization code. Here we check if this assumption was wrong and skip the initializer in that case.
									if (DontCall(Initializer.ValueExpr))
									{
										continue;
									}

									bool bResult = false;
									if (Initializer.DataMember->IsNative())
									{
										CodeGenerator.EmitBeginNativeInitializer(Initializer.Property);
										bResult = CodeGenerator.EmitDataMemberAssignment(Initializer.Property, Initializer.ValueExpr);
										CodeGenerator.EmitEndNativeInitializer();
									}
									else
									{
										bResult = CodeGenerator.EmitDataMemberAssignment(Initializer.Property, Initializer.ValueExpr);
									}
									if (!bResult)
									{
										// If this function returns false, we can assume that a specific glitch was also reported.
										break;
									}
									if (VerseClass)
									{
										VerseClass->PropertiesWrittenByInitCDO.Add(Initializer.Property);
									}
								}
							}
							else
							{
								// It's a struct - let's generate the factory function for the struct (which returns a default initialized struct)

								FProperty* ReturnProperty = ScopeBindingData->InitCDOOrStructFactoryFunction->GetReturnProperty();
								if (ULANG_ENSURE(ReturnProperty))
								{
									for (const FSolarisScopeBindingData::FDataMemberInitializer& Initializer : ScopeBindingData->DataMemberInitializers)
									{
										if (!CodeGenerator.EmitStructDataMemberAssignment(Initializer.Property, ReturnProperty, Initializer.ValueExpr))
										{
											// If this function returns false, we can assume that a specific glitch was also reported.
											break;
										}
									}
								}
							}
						};

						CodeGenerator.CodegenBeginVerseSTM();
						EmitMemberAssignments(Cast<UVerseClass>(ScopeBindingData->UEObject));
						CodeGenerator.CodegenEndVerseSTM();
						if (bGenerateAutoRTFMBytecode)
						{
							CodeGenerator.CodegenBeginAutoRTFM();
							EmitMemberAssignments(nullptr);
							CodeGenerator.CodegenEndAutoRTFM();
						}
					}

					if (ScopeBindingData->StructOverrideFactoryFunction)
					{
						FCodeGenerator OverrideFactoryCodeGenerator(
							*SemanticScopePackage,
							ScopeBindingData->StructOverrideFactoryFunction,
							ScopeBindingData->StructOverrideFactoryFunction,
							nullptr,
							nullptr,
							nullptr,
							&SemanticResult->_voidType,
							uLang::EffectSets::ClassAndInterfaceDefault,
							SemanticScope->ScopeAsDefinition(),
							SemanticResult,
							IntrinsicFunctionMap,
							ClassGenerator,
							BuildContext,
							nullptr,
							ScopeBindingData);

						FProperty* InitOverrideMapProperty = FCodeGenerator::FindUnlinkedPropertyByNameCheck(ScopeBindingData->StructOverrideFactoryFunction, "$InitOverrideMap");
						FProperty* OverrideReturnProperty = ScopeBindingData->StructOverrideFactoryFunction->GetReturnProperty();

						auto EmitMemberAssignments = [OverrideReturnProperty, InitOverrideMapProperty, ScopeBindingData, &OverrideFactoryCodeGenerator]()
						{
							if (ULANG_ENSURE(OverrideReturnProperty) && ULANG_ENSURE(InitOverrideMapProperty))
							{
								for (const FSolarisScopeBindingData::FDataMemberInitializer& Initializer : ScopeBindingData->DataMemberInitializers)
								{
									if (!OverrideFactoryCodeGenerator.EmitStructDataMemberInitAssignment(Initializer.Property, OverrideReturnProperty, Initializer.ValueExpr, InitOverrideMapProperty))
									{
										break;
									}
								}
							}
						};

						OverrideFactoryCodeGenerator.CodegenBeginVerseSTM();
						EmitMemberAssignments();
						OverrideFactoryCodeGenerator.CodegenEndVerseSTM();
						if (bGenerateAutoRTFMBytecode)
						{
							OverrideFactoryCodeGenerator.CodegenBeginAutoRTFM();
							EmitMemberAssignments();
							OverrideFactoryCodeGenerator.CodegenEndAutoRTFM();
						}
					}

					if (ScopeBindingData->BlockFunction && ULANG_ENSURE(AsClass))
					{
						FCodeGenerator BlockCodeGenerator(
							*SemanticScopePackage,
							ScopeBindingData->BlockFunction,
							ScopeBindingData->BlockFunction,
							nullptr,
							nullptr,
							nullptr,
							&SemanticResult->_voidType,
							uLang::EffectSets::ClassAndInterfaceDefault,
							AsClass,
							SemanticResult,
							IntrinsicFunctionMap,
							ClassGenerator,
							BuildContext,
							nullptr,
							ScopeBindingData);

						// Lets the runtime skip $InitInstance chains that only run empty $Block functions
						if (UVerseClass* BlockClass = Cast<UVerseClass>(ScopeBindingData->UEObject))
						{
							if (AsClass->_IrBlockClauses.IsEmpty())
							{
								BlockClass->SolClassFlags |= VCLASS_EmptyBlock;
							}
							else
							{
								BlockClass->SolClassFlags &= ~VCLASS_EmptyBlock;
							}
						}

						BlockCodeGenerator.CodegenBeginVerseSTM();
						BlockCodeGenerator.EmitBlockFunction(ScopeBindingData, AsClass);
						BlockCodeGenerator.CodegenEndVerseSTM();
						if (bGenerateAutoRTFMBytecode)
						{
							BlockCodeGenerator.CodegenBeginAutoRTFM();
							BlockCodeGenerator.EmitBlockFunction(ScopeBindingData, AsClass);
							BlockCodeGenerator.CodegenEndAutoRTFM();
						}

						FCodeGenerator InitCodeGenerator(
							*SemanticScopePackage,
							ScopeBindingData->InitInstanceFunction,
							ScopeBindingData->InitInstanceFunction,
							nullptr,
							nullptr,
							nullptr,
							&SemanticResult->_voidType,
							uLang::EffectSets::ClassAndInterfaceDefault,
							AsClass,
							SemanticResult,
							IntrinsicFunctionMap,
							ClassGenerator,
							BuildContext,
							nullptr,
							ScopeBindingData);

						InitCodeGenerator.CodegenBeginVerseSTM();
						InitCodeGenerator.EmitInitInstanceFunction(ScopeBindingData, AsClass);
						InitCodeGenerator.CodegenEndVerseSTM();
						if (bGenerateAutoRTFMBytecode)
						{
							InitCodeGenerator.CodegenBeginAutoRTFM();
							InitCodeGenerator.EmitInitInstanceFunction(ScopeBindingData, AsClass);
							InitCodeGenerator.CodegenEndAutoRTFM();
						}
					}
				}
			}

			// Step 1c - Generate byte code for the latent spawn wrappers the functions above needed (created on demand).
			GenerateByteCodeForLatentSpawnWrappers(BuildContext, SemanticResult, IntrinsicFunctionMap, ClassGenerator);

			// Step 1d - Generate digest for this package
			if (BuildContext._Params._bGenerateDigests && TargetRuntime)
			{
				for (const uLang::CAstPackage* Package : CompilationUnit->Packages())
				{
					GenerateDigestForPackage(*SemanticResult, *Package, BuildContext);
				}
			}

			if (TargetRuntime && BuildContext._Diagnostics->HasErrors())
			{
				UObjectGenerator->RollbackChanges();
				return;
			}
		}
	}

	if (BuildContext._Diagnostics->HasErrors())
	{
		UObjectGenerator->RollbackChanges();
		return;
	}

	if (!TargetRuntime)
	{
		return;
	}

	// Step 2 - Prime for linking (both static and dynamic)
	TArray<TArray<Verse::FUObjectGenerator::FCycle>> Cycles = UObjectGenerator->Plan();
	if (Cycles.IsEmpty())
	{
		// @TODO: We only need to pass along the linker tasks we're unable to resolve in the FSolarisBlueprintAssembler::Link() phase.
		TArray<FSolDiagnostic> Errors;
		TargetRuntime->SetObjectGenerator(UObjectGenerator, Errors);
		for (const FSolDiagnostic& Error : Errors)
		{
			uLang::CUTF8StringBuilder Builder("SolarisRuntime is provided with a set of new link tasks, but a previous link task did not complete successfully: ");
			Builder.Append(FULangConversionUtils::FStringToULangStr(Error.Info.Message));
			AppendGlitch(
				BuildContext,
				{
					uLang::EDiagnostic::ErrAssembler_Internal,
					Builder.MoveToString()
				},
				Error);
		}
	}
	else
	{
		for (const TArray<Verse::FUObjectGenerator::FCycle>& Cycle : Cycles)
		{
			uLang::CUTF8StringBuilder CycleErrorMessage;
			uLang::SGlitchLocus CycleLocus;
			CycleErrorMessage.Append("Linker task graph contains a cycle:\n");

			for (const Verse::FUObjectGenerator::FCycle& Node : Cycle)
			{
				const uLang::CUTF8String NodeFilePath = FULangConversionUtils::FStringToULangStr(Node.Locus.FilePath); // FULangConversionUtils::FStringToULangStr(CycleTaskDiagnostic.Location.FilePath);
				const uLang::STextRange NodeTextRange = uLang::STextRange(
					Node.Locus.RowSpan.X,
					Node.Locus.ColSpan.X,
					Node.Locus.RowSpan.Y,
					Node.Locus.ColSpan.Y);
				CycleLocus = uLang::SGlitchLocus(NodeFilePath, NodeTextRange, 0);

				FString Message = FString::Printf(TEXT("Linking object '%s'"), *Node.Object->GetName());
				CycleErrorMessage.Append("    ");
				CycleErrorMessage.Append(uLang::SGlitch::FormattedString(
					FULangConversionUtils::FStringToULangStr(Message).AsCString(),
					NodeFilePath.AsCString(),
					NodeTextRange,
					uLang::EDiagnosticSeverity::Info));
				CycleErrorMessage.Append('\n');
			}

			BuildContext._Diagnostics->AppendGlitch(
				uLang::SGlitchResult(uLang::EDiagnostic::ErrAssembler_Internal, CycleErrorMessage.MoveToString()),
				Move(CycleLocus));
		}
	}

	// If something went wrong preparing for the linking, we undo the types
	if (BuildContext._Diagnostics->HasErrors())
	{
		UObjectGenerator->RollbackChanges();
		return;
	}

	TargetRuntime->SetProgramRevision(SemanticResult->GetRevision());
}

uLang::ELinkerResult FSolarisBlueprintAssembler::Link(const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const
{
	if (!BuildContext._Params._bGenerateCode || BuildContext._Params._LinkType == uLang::SBuildParams::ELinkParam::Skip)
	{
		return uLang::ELinkerResult::Link_Skipped;
	}

	if (!ULANG_ENSURE(TargetRuntime))
	{
		// Let's consider a missing runtime a failure here
		return uLang::ELinkerResult::Link_Failure;
	}

	TArray<FSolDiagnostic> LinkErrors;

	// NOTE: This may not finish ALL linker tasks, there may be dynamic-linking 
	//       tasks which remain (and are dependent on the state of the host environment)	
	TargetRuntime->TryLink(LinkErrors, BuildContext._Params._LinkType == uLang::SBuildParams::ELinkParam::RequireComplete);

	for (FSolDiagnostic& Error : LinkErrors)
	{
		AppendGlitch(BuildContext, Error);
	}

	return LinkErrors.Num() ? uLang::ELinkerResult::Link_Failure : uLang::ELinkerResult::Link_Success;
}

void FSolarisBlueprintAssembler::AppendGlitch(
	const uLang::SBuildContext& BuildContext,
	const FSolDiagnostic& Diagnostic) const
{
	AppendGlitch(
		BuildContext,
		{
			uLang::GetDiagnosticFromReferenceCode(Diagnostic.Info.ReferenceCode),
			FULangConversionUtils::FStringToULangStr(Diagnostic.Info.Message)
		},
		Diagnostic);
}

void FSolarisBlueprintAssembler::AppendGlitch(
	const uLang::SBuildContext& BuildContext,
	uLang::SGlitchResult&& GlitchResult,
	const FSolDiagnostic& Diagnostic) const
{
	BuildContext._Diagnostics->AppendGlitch(Move(GlitchResult),
		{
			FULangConversionUtils::FStringToULangStr(Diagnostic.Location.FilePath),
			uLang::STextRange{
				static_cast<uint32_t>(Diagnostic.Location.RowSpan.X), static_cast<uint32_t>(Diagnostic.Location.ColSpan.X),
				static_cast<uint32_t>(Diagnostic.Location.RowSpan.Y), static_cast<uint32_t>(Diagnostic.Location.ColSpan.Y)
			},
			0
		});
}

#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
