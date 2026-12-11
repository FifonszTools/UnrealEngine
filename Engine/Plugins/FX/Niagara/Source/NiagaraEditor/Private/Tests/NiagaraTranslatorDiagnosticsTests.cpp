// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraphPin.h"
#include "HAL/IConsoleManager.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Regex.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/ScopeExit.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectIterator.h"
#include "EdGraphSchema_Niagara.h"
#include "NiagaraCompilationTestUtilities.h"
#include "NiagaraCompilationTypes.h"
#include "NiagaraEditorCommon.h"
#include "NiagaraEditorSettings.h"
#include "NiagaraEmitter.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraSettings.h"
#include "NiagaraSystem.h"
#include "UObject/StrongObjectPtr.h"
#include "ViewModels/Stack/NiagaraParameterHandle.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"

namespace NiagaraTranslatorDiagnosticsTests
{
	/** A particle attribute: attributes are the parameter map members the translator declares for every script that writes them. */
	static const FName ConflictingParameterName(TEXT("Particles.DiagnosticsConflict"));

	/** A module script from the Niagara plugin; its body is irrelevant, the tests only need a function call that once had a script. */
	static const TCHAR* ModuleScriptPath = TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor");

	/** Names that only differ by whitespace, which sanitizing must keep apart. */
	static const FName SpacedUserName(TEXT("User.A B"));
	static const FName UnspacedUserName(TEXT("User.AB"));

	/** Distinct names whose uniforms collapse to the same symbol, User_A_B, once namespaces are joined with underscores. */
	static const FName NestedUserName(TEXT("User.A.B"));
	static const FName UnderscoredUserName(TEXT("User.A_B"));

	bool ContainsAll(const FString& Text, std::initializer_list<const TCHAR*> Fragments)
	{
		for (const TCHAR* Fragment : Fragments)
		{
			if (!Text.Contains(Fragment))
			{
				return false;
			}
		}
		return true;
	}
}

BEGIN_DEFINE_SPEC(FNiagaraTranslatorDiagnosticsSpec, "Niagara.Editor.Compilation.Translator.Diagnostics", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraSystem> System;
	bool bFixtureReady = false;
	FInternationalization::FCultureStateSnapshot SavedCulture;
	TUniquePtr<FNiagaraTestScopedUndoBuffer> UndoBuffer;
	ENiagaraCompileErrorSeverity SavedConflictSeverity = ENiagaraCompileErrorSeverity::Warning;

	UNiagaraGraph* EmitterGraph() const;
	UNiagaraScript* ParticleUpdateScript() const;
	UNiagaraNodeOutput* ParticleUpdateOutput() const;
	bool AddConflictingWrites();
	bool AddParticleWrites(std::initializer_list<FNiagaraVariable> Writes);
	bool TranslateParticleUpdate(FNiagaraTranslateResults& OutResults, FString* OutHlsl = nullptr);
	bool AddLinkedUserRead(FName TargetName, FName UserName);
	void TestUserReadsShareSymbol(FName FirstRead, FName SecondRead);
END_DEFINE_SPEC(FNiagaraTranslatorDiagnosticsSpec)

UNiagaraGraph* FNiagaraTranslatorDiagnosticsSpec::EmitterGraph() const
{
	return System.IsValid() ? FNiagaraCompilationTestUtilities::GetFirstEmitterGraph(*System) : nullptr;
}

UNiagaraScript* FNiagaraTranslatorDiagnosticsSpec::ParticleUpdateScript() const
{
	FVersionedNiagaraEmitterData* EmitterData = System.IsValid() ? FNiagaraCompilationTestUtilities::GetFirstEmitterData(*System) : nullptr;
	return EmitterData ? EmitterData->UpdateScriptProps.Script : nullptr;
}

UNiagaraNodeOutput* FNiagaraTranslatorDiagnosticsSpec::ParticleUpdateOutput() const
{
	UNiagaraGraph* Graph = EmitterGraph();
	return Graph ? Graph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript) : nullptr;
}

bool FNiagaraTranslatorDiagnosticsSpec::AddConflictingWrites()
{
	UNiagaraNodeOutput* Output = ParticleUpdateOutput();
	if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output))
	{
		return false;
	}
	const FNiagaraVariable FloatWrite(FNiagaraTypeDefinition::GetFloatDef(), NiagaraTranslatorDiagnosticsTests::ConflictingParameterName);
	const FNiagaraVariable VectorWrite(FNiagaraTypeDefinition::GetVec3Def(), NiagaraTranslatorDiagnosticsTests::ConflictingParameterName);
	const bool bFloatAdded = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ FloatWrite }, *Output, INDEX_NONE, { FString() }) != nullptr;
	const bool bVectorAdded = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ VectorWrite }, *Output, INDEX_NONE, { FString() }) != nullptr;
	return TestTrue(TEXT("Two set-parameter modules write the same name as float and as vector"), bFloatAdded && bVectorAdded);
}

bool FNiagaraTranslatorDiagnosticsSpec::AddParticleWrites(std::initializer_list<FNiagaraVariable> Writes)
{
	UNiagaraNodeOutput* Output = ParticleUpdateOutput();
	if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output))
	{
		return false;
	}
	TArray<FString> DefaultValues;
	DefaultValues.SetNum(Writes.size());
	return TestNotNull(TEXT("A set-parameter module writes the particle attributes"), FNiagaraStackGraphUtilities::AddParameterModuleToStack(TArray<FNiagaraVariable>(Writes), *Output, INDEX_NONE, DefaultValues));
}

bool FNiagaraTranslatorDiagnosticsSpec::TranslateParticleUpdate(FNiagaraTranslateResults& OutResults, FString* OutHlsl)
{
	UNiagaraScript* Script = ParticleUpdateScript();
	if (!TestNotNull(TEXT("The emitter has a particle update script"), Script))
	{
		return false;
	}
	FString Failure;
	const bool bTranslated = FNiagaraCompilationTestUtilities::Translate(*Script, *System, OutResults, Failure, ENiagaraSimTarget::CPUSim, OutHlsl);
	return TestTrue(*(TEXT("The precompile step produces a translation request ") + Failure), bTranslated);
}

bool FNiagaraTranslatorDiagnosticsSpec::AddLinkedUserRead(FName TargetName, FName UserName)
{
	UNiagaraNodeOutput* Output = ParticleUpdateOutput();
	if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output))
	{
		return false;
	}
	const FNiagaraVariable Write(FNiagaraTypeDefinition::GetFloatDef(), TargetName);
	const FNiagaraVariable UserRead(FNiagaraTypeDefinition::GetFloatDef(), UserName);
	System->GetExposedParameters().AddParameter(UserRead, true);
	UNiagaraNodeAssignment* Assignment = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ Write }, *Output, INDEX_NONE, { FString() });
	if (!TestNotNull(*FString::Printf(TEXT("A set-parameter module writes %s"), *TargetName.ToString()), Assignment))
	{
		return false;
	}
	const FNiagaraParameterHandle ModuleInput(FName(*(FString(TEXT("Module.")) + TargetName.ToString())));
	const FNiagaraParameterHandle AliasedInput = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(ModuleInput, Assignment);
	UEdGraphPin& OverridePin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*Assignment, AliasedInput, Write.GetType(), FGuid(), FGuid());
	FNiagaraStackGraphUtilities::SetLinkedParameterValueForFunctionInput(OverridePin, UserRead, { UserRead });
	return TestNotNull(*FString::Printf(TEXT("The input is linked to %s"), *UserName.ToString()), FNiagaraStackGraphUtilities::GetLinkedValueHandleForFunctionInput(OverridePin));
}

void FNiagaraTranslatorDiagnosticsSpec::TestUserReadsShareSymbol(FName FirstRead, FName SecondRead)
{
	FNiagaraTranslateResults Results;
	if (!AddLinkedUserRead(TEXT("Transient.FirstRead"), FirstRead) || !AddLinkedUserRead(TEXT("Transient.SecondRead"), SecondRead) || !TranslateParticleUpdate(Results))
	{
		return;
	}
	const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
	// The error names the incoming parameter, then the one already registered.
	const FString Pair = FString::Printf(TEXT("('%s' and '%s')"), *SecondRead.ToString(), *FirstRead.ToString());
	const bool bConflictReported = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Error).ContainsByPredicate([&Pair](const FNiagaraCompileEvent& Event)
	{
		return Event.Message.Contains(TEXT("same HLSL symbol name")) && Event.Message.Contains(Pair);
	});
	TestTrue(*(TEXT("An error names both parameters that share a symbol; events:") + Events), bConflictReported);
	TestEqual(TEXT("The translation does not silently succeed"), static_cast<int32>(FNiagaraTranslateResults::TranslateResultsToSummary(&Results)), static_cast<int32>(ENiagaraScriptCompileStatus::NCS_Error));
}

void FNiagaraTranslatorDiagnosticsSpec::Define()
{
	BeforeEach([this]()
	{
		bFixtureReady = false;
		for (TObjectIterator<UNiagaraSystem> ExistingSystem; ExistingSystem; ++ExistingSystem)
		{
			if (!ExistingSystem->HasActiveCompilations())
			{
				continue;
			}
			ExistingSystem->WaitForCompilationComplete_SkipPendingOnDemand(false, false);
			if (!TestFalse(TEXT("Existing system compilation finishes before diagnostic settings change"), ExistingSystem->HasActiveCompilations()))
			{
				return;
			}
		}
		UndoBuffer = MakeUnique<FNiagaraTestScopedUndoBuffer>();
		FInternationalization::Get().BackupCultureState(SavedCulture);
		FInternationalization::Get().SetCurrentCulture(TEXT("en"));
		SavedConflictSeverity = GetDefault<UNiagaraSettings>()->ConflictingParameterTypeSeverity;
		System.Reset(FNiagaraCompilationTestUtilities::CreateSystemWithCpuEmitter(false));
		bFixtureReady = true;
	});

	AfterEach([this]()
	{
		if (!bFixtureReady)
		{
			return;
		}
		GetMutableDefault<UNiagaraSettings>()->ConflictingParameterTypeSeverity = SavedConflictSeverity;
		System.Reset();
		UndoBuffer.Reset();
		FInternationalization::Get().RestoreCultureState(SavedCulture);
	});

	Describe(TEXT("ConflictingParameterTypes"), [this]()
	{
		// A parameter written with two types is reported as a warning naming it, and translation still succeeds.
		It(TEXT("NonBlockingSeverityReportsAndSucceeds"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			GetMutableDefault<UNiagaraSettings>()->ConflictingParameterTypeSeverity = ENiagaraCompileErrorSeverity::Warning;
			FNiagaraTranslateResults Results;
			if (!AddConflictingWrites() || !TranslateParticleUpdate(Results))
			{
				return;
			}

			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			const TArray<FNiagaraCompileEvent> Warnings = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Warning);
			const int32 NumConflictWarnings = Warnings.FilterByPredicate([](const FNiagaraCompileEvent& Event)
			{
				FRegexMatcher ScalarType(FRegexPattern(TEXT("\\bfloat\\b")), Event.Message);
				return ScalarType.FindNext() && NiagaraTranslatorDiagnosticsTests::ContainsAll(Event.Message, { TEXT("Particles.DiagnosticsConflict"), TEXT("float3") });
			}).Num();

			TestTrue(*(TEXT("A warning names the conflicting parameter and both of its types; events:") + Events), NumConflictWarnings > 0);
			TestEqual(*(TEXT("Warning severity raises no error; events:") + Events), Results.NumErrors, 0u);
			TestEqual(TEXT("NumWarnings counts the warning events"), Results.NumWarnings, static_cast<uint32>(Warnings.Num()));
			TestTrue(TEXT("Dropping the duplicate keeps the translation successful"), Results.bHLSLGenSucceeded);
			TestEqual(TEXT("The script status is up to date with warnings"), static_cast<int32>(FNiagaraTranslateResults::TranslateResultsToSummary(&Results)), static_cast<int32>(ENiagaraScriptCompileStatus::NCS_UpToDateWithWarnings));
		});

		// A parameter written with two types is an error that fails translation when the severity setting is Error.
		It(TEXT("ErrorSeverityFailsTranslation"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			GetMutableDefault<UNiagaraSettings>()->ConflictingParameterTypeSeverity = ENiagaraCompileErrorSeverity::Error;
			FNiagaraTranslateResults Results;
			if (!AddConflictingWrites() || !TranslateParticleUpdate(Results))
			{
				return;
			}

			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			const TArray<FNiagaraCompileEvent> Errors = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Error);
			const int32 NumConflictErrors = Errors.FilterByPredicate([](const FNiagaraCompileEvent& Event)
			{
				FRegexMatcher ScalarType(FRegexPattern(TEXT("\\bfloat\\b")), Event.Message);
				return ScalarType.FindNext() && NiagaraTranslatorDiagnosticsTests::ContainsAll(Event.Message, { TEXT("Particles.DiagnosticsConflict"), TEXT("float3") });
			}).Num();
			const int32 NumConflictWarnings = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Warning).FilterByPredicate([](const FNiagaraCompileEvent& Event)
			{
				return Event.Message.Contains(TEXT("Particles.DiagnosticsConflict"));
			}).Num();

			TestTrue(*(TEXT("An error names the conflicting parameter and both of its types; events:") + Events), NumConflictErrors > 0);
			TestEqual(*(TEXT("The conflict is not also reported as a warning; events:") + Events), NumConflictWarnings, 0);
			TestEqual(TEXT("NumErrors counts the error events"), Results.NumErrors, static_cast<uint32>(Errors.Num()));
			TestEqual(TEXT("The error gives the script the error status, so it is not compiled"), static_cast<int32>(FNiagaraTranslateResults::TranslateResultsToSummary(&Results)), static_cast<int32>(ENiagaraScriptCompileStatus::NCS_Error));
		});
	});

	Describe(TEXT("SymbolConflicts"), [this]()
	{
		// Whitespace is escaped rather than dropped, so names that only differ by it get their own uniforms.
		It(TEXT("WhitespaceKeepsNamesDistinct"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			FNiagaraTranslateResults Results;
			FString Hlsl;
			if (!AddLinkedUserRead(TEXT("Transient.FirstRead"), NiagaraTranslatorDiagnosticsTests::SpacedUserName) || !AddLinkedUserRead(TEXT("Transient.SecondRead"), NiagaraTranslatorDiagnosticsTests::UnspacedUserName) || !TranslateParticleUpdate(Results, &Hlsl))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			TestEqual(*(TEXT("Both reads translate without error; events:") + Events), Results.NumErrors, 0u);
			TestTrue(TEXT("The spaced name has an escaped symbol"), Hlsl.Contains(TEXT("User_AASC32B")));
			TestTrue(TEXT("The unspaced name keeps its own symbol"), Hlsl.Contains(TEXT("User_AB")));
		});

		// Keyword replacements come from settings a saved config can override, so a replacement that is not a valid symbol is escaped too.
		It(TEXT("KeywordReplacementIsEscaped"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			// The map has no setter; the translator copies it from the settings when it starts.
			const FProperty* ReplacementsProperty = UNiagaraEditorSettings::StaticClass()->FindPropertyByName(TEXT("HLSLKeywordReplacements"));
			if (!TestNotNull(TEXT("The settings have the keyword replacement map"), ReplacementsProperty))
			{
				return;
			}
			TMap<FString, FString>& Replacements = *ReplacementsProperty->ContainerPtrToValuePtr<TMap<FString, FString>>(GetMutableDefault<UNiagaraEditorSettings>());
			const TMap<FString, FString> SavedReplacements = Replacements;
			ON_SCOPE_EXIT
			{
				Replacements = SavedReplacements;
			};
			Replacements.Add(TEXT("pass"), TEXT("PASS,_VAR"));

			FNiagaraTranslateResults Results;
			FString Hlsl;
			if (!AddLinkedUserRead(TEXT("Transient.FirstRead"), TEXT("User.pass")) || !TranslateParticleUpdate(Results, &Hlsl))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			TestEqual(*(TEXT("A read of User.pass translates without error; events:") + Events), Results.NumErrors, 0u);
			TestTrue(TEXT("The parameter map writes the escaped replacement"), Hlsl.Contains(TEXT(".User.PASSASC44_VAR =")));
			TestFalse(TEXT("No unescaped character from the replacement reaches the HLSL"), Hlsl.Contains(TEXT("PASS,")));
		});

		// A member named after a type hides the type from the members declared after it, which DXC rejects.
		It(TEXT("MemberNamedAfterTypeIsDeclaredAfterMembersOfThatType"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			if (!AddParticleWrites({ FNiagaraVariable(FNiagaraTypeDefinition::GetIDDef(), TEXT("Particles.NiagaraID")), FNiagaraVariable(FNiagaraTypeDefinition::GetIDDef(), TEXT("Particles.RibbonID")) }))
			{
				return;
			}
			FNiagaraTranslateResults Results;
			FString Hlsl;
			if (!TranslateParticleUpdate(Results, &Hlsl))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			TestEqual(*(TEXT("The writes translate without error; events:") + Events), Results.NumErrors, 0u);
			const int32 TypeNamedMember = Hlsl.Find(TEXT("\tNiagaraID NiagaraID;"), ESearchCase::CaseSensitive);
			const int32 MemberOfType = Hlsl.Find(TEXT("\tNiagaraID RibbonID;"), ESearchCase::CaseSensitive);
			if (TestTrue(TEXT("Both members are declared"), TypeNamedMember != INDEX_NONE && MemberOfType != INDEX_NONE))
			{
				TestTrue(TEXT("The member named NiagaraID is declared after the other member of type NiagaraID"), TypeNamedMember > MemberOfType);
			}

			IConsoleVariable* UseVVMDXC = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.Niagara.Compiler.UseVVMDXC"));
			if (!TestNotNull(TEXT("The VectorVM compiler override exists"), UseVVMDXC))
			{
				return;
			}
			// Set at the current priority, so a console-set value is overridden and nothing set later at a lower priority is blocked.
			const int32 SavedUseVVMDXC = UseVVMDXC->GetInt();
			ON_SCOPE_EXIT
			{
				UseVVMDXC->SetWithCurrentPriority(SavedUseVVMDXC);
			};
			UseVVMDXC->SetWithCurrentPriority(1);
			if (!TestTrue(TEXT("VVM_DXC is the VectorVM compiler"), NiagaraCompilation::UseVVMDXCPath()))
			{
				return;
			}
			UNiagaraScript* Script = ParticleUpdateScript();
			if (!TestTrue(TEXT("The system compiles"), FNiagaraCompilationTestUtilities::CompileSystem(*System)) || !TestNotNull(TEXT("The emitter has a particle update script"), Script))
			{
				return;
			}
			FString Messages = Script->GetVMExecutableData().ErrorMsg;
			for (const FNiagaraCompileEvent& Event : Script->GetVMExecutableData().LastCompileEvents)
			{
				Messages += TEXT("\n") + Event.Message;
			}
			const ENiagaraScriptCompileStatus Status = Script->GetLastCompileStatus();
			TestTrue(*(TEXT("The particle update script compiles with VVM_DXC: ") + Messages), Status == ENiagaraScriptCompileStatus::NCS_UpToDate || Status == ENiagaraScriptCompileStatus::NCS_UpToDateWithWarnings);
		});

		It(TEXT("MembersNamedAfterEachOthersTypesAreAnError"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			if (!AddParticleWrites({ FNiagaraVariable(FNiagaraTypeDefinition::GetRandInfoDef(), TEXT("Particles.NiagaraID")), FNiagaraVariable(FNiagaraTypeDefinition::GetIDDef(), TEXT("Particles.NiagaraRandInfo")) }))
			{
				return;
			}
			FNiagaraTranslateResults Results;
			if (!TranslateParticleUpdate(Results))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			const bool bReported = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Error).ContainsByPredicate([](const FNiagaraCompileEvent& Event)
			{
				return Event.Message.Contains(TEXT("named after the type of another one")) && Event.Message.Contains(TEXT("Particles.NiagaraID")) && Event.Message.Contains(TEXT("Particles.NiagaraRandInfo"));
			});
			TestTrue(*(TEXT("An error names both parameters; events:") + Events), bReported);
			TestFalse(TEXT("HLSL with the error is not marked as generated, so it is not compiled"), Results.bHLSLGenSucceeded);
		});

		// Custom hlsl can name a uniform by the symbol generated for it, which had no whitespace before it was escaped.
		It(TEXT("CustomHlslResolvesUniformSymbolWrittenWithoutWhitespace"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			UNiagaraNodeOutput* Output = ParticleUpdateOutput();
			TStrongObjectPtr<UNiagaraScript> CustomModule(FNiagaraCompilationTestUtilities::CreateCustomHlslModule(TEXT("float LegacyRead = User_AB;")));
			if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output) || !TestNotNull(TEXT("The custom hlsl module is created"), CustomModule.Get()))
			{
				return;
			}
			const bool bUniformRead = AddLinkedUserRead(TEXT("Transient.FirstRead"), NiagaraTranslatorDiagnosticsTests::SpacedUserName);
			const bool bSymbolRead = FNiagaraStackGraphUtilities::AddScriptModuleToStack(CustomModule.Get(), *Output) != nullptr;
			if (!TestTrue(TEXT("A module reads the spaced user parameter and a custom hlsl module names its uniform"), bUniformRead && bSymbolRead))
			{
				return;
			}

			FNiagaraTranslateResults Results;
			FString Hlsl;
			if (!TranslateParticleUpdate(Results, &Hlsl))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			TestEqual(*(TEXT("The translation has no errors; events:") + Events), Results.NumErrors, 0u);
			TestTrue(TEXT("The read uses the escaped uniform"), Hlsl.Contains(TEXT("LegacyRead = User_AASC32B;")));
			TestFalse(TEXT("No reference to the unescaped symbol is left"), Hlsl.Contains(TEXT("User_AB")));
		});

		// Distinct names whose final symbols only meet once namespaces are collapsed are reported, whichever is read first.
		It(TEXT("CollapsedNamespaceCollisionIsAnError"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			TestUserReadsShareSymbol(NiagaraTranslatorDiagnosticsTests::NestedUserName, NiagaraTranslatorDiagnosticsTests::UnderscoredUserName);
		});

		It(TEXT("CollapsedNamespaceCollisionReversedIsAnError"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			TestUserReadsShareSymbol(NiagaraTranslatorDiagnosticsTests::UnderscoredUserName, NiagaraTranslatorDiagnosticsTests::NestedUserName);
		});

		// Custom hlsl written when whitespace was dropped names the attribute without it, and must still reach the escaped symbol.
		It(TEXT("CustomHlslResolvesNameWrittenWithoutWhitespace"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			UNiagaraNodeOutput* Output = ParticleUpdateOutput();
			TStrongObjectPtr<UNiagaraScript> CustomModule(FNiagaraCompilationTestUtilities::CreateCustomHlslModule(TEXT("float LegacyRead = MapIn.Particles.MyValue;")));
			if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output) || !TestNotNull(TEXT("The custom hlsl module is created"), CustomModule.Get()))
			{
				return;
			}
			const FNiagaraVariable SpacedAttribute(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.My Value"));
			const bool bWritten = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ SpacedAttribute }, *Output, INDEX_NONE, { FString() }) != nullptr;
			const bool bRead = FNiagaraStackGraphUtilities::AddScriptModuleToStack(CustomModule.Get(), *Output) != nullptr;
			if (!TestTrue(TEXT("A module writes the spaced attribute and a custom hlsl module after it reads it"), bWritten && bRead))
			{
				return;
			}

			FNiagaraTranslateResults Results;
			FString Hlsl;
			if (!TranslateParticleUpdate(Results, &Hlsl))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			TestEqual(*(TEXT("The legacy spelling resolves without error; events:") + Events), Results.NumErrors, 0u);
			TestTrue(TEXT("The read uses the escaped symbol"), Hlsl.Contains(TEXT("Particles.MyASC32Value")));
			TestFalse(TEXT("No reference to the unescaped spelling is left"), Hlsl.Contains(TEXT("Particles.MyValue")));
		});
	});

	Describe(TEXT("InvalidGraphs"), [this]()
	{
		// A module input linked to a parameter of an incompatible type fails translation with an error.
		It(TEXT("MismatchedPinTypeIsAnError"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			UNiagaraNodeOutput* Output = ParticleUpdateOutput();
			if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output))
			{
				return;
			}
			const FNiagaraVariable FloatWrite(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Transient.DiagnosticsTarget"));
			const FNiagaraVariable LinkedRead(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Engine.DeltaTime"));
			UNiagaraNodeAssignment* Assignment = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ FloatWrite }, *Output, INDEX_NONE, { FString() });
			if (!TestNotNull(TEXT("A set-parameter module writes a float"), Assignment))
			{
				return;
			}

			// Link the float input to a parameter read, then turn the read pin into a static bool: the schema refuses a static value
			// that is not assignable to the input, so the graph models a stale link left behind by a type change.
			const FNiagaraParameterHandle ModuleInput(FName(*(FString(TEXT("Module.")) + FloatWrite.GetName().ToString())));
			const FNiagaraParameterHandle AliasedInput = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(ModuleInput, Assignment);
			UEdGraphPin& OverridePin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*Assignment, AliasedInput, FloatWrite.GetType(), FGuid(), FGuid());
			FNiagaraStackGraphUtilities::SetLinkedParameterValueForFunctionInput(OverridePin, LinkedRead, { LinkedRead });
			UEdGraphPin* ReadPin = FNiagaraStackGraphUtilities::GetLinkedValueHandleForFunctionInput(OverridePin);
			if (!TestNotNull(TEXT("The input is linked to a parameter read"), ReadPin))
			{
				return;
			}
			ReadPin->PinType = UEdGraphSchema_Niagara::TypeDefinitionToPinType(FNiagaraTypeDefinition::GetBoolDef().ToStaticDef());
			TestEqual(TEXT("The schema refuses the forced link"), GetDefault<UEdGraphSchema_Niagara>()->CanCreateConnection(ReadPin, &OverridePin).Response == CONNECT_RESPONSE_DISALLOW, true);

			FNiagaraTranslateResults Results;
			if (!TranslateParticleUpdate(Results))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			const bool bErrorNamesInput = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Error).ContainsByPredicate([](const FNiagaraCompileEvent& Event)
			{
				return Event.Message.Contains(TEXT("not allowed")) && Event.Message.Contains(TEXT("DiagnosticsTarget"));
			});
			TestTrue(*(TEXT("The incompatible link is reported as an error; events:") + Events), Results.NumErrors > 0);
			TestTrue(*(TEXT("An error refuses the connection into the DiagnosticsTarget input; events:") + Events), bErrorNamesInput);
			TestEqual(TEXT("NumErrors counts the error events"), Results.NumErrors, static_cast<uint32>(FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Error).Num()));
			TestEqual(TEXT("The translation does not silently succeed"), static_cast<int32>(FNiagaraTranslateResults::TranslateResultsToSummary(&Results)), static_cast<int32>(ENiagaraScriptCompileStatus::NCS_Error));
		});

		// A script whose output node is missing fails translation with an error instead of crashing or succeeding.
		It(TEXT("MissingOutputNodeIsAnError"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			UNiagaraGraph* Graph = EmitterGraph();
			UNiagaraNodeOutput* Output = ParticleUpdateOutput();
			if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output))
			{
				return;
			}
			Graph->RemoveNode(Output);
			TestNull(TEXT("The particle update output node is gone"), Graph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript));

			UNiagaraScript* Script = ParticleUpdateScript();
			FNiagaraTranslateResults Results;
			if (!TestNotNull(TEXT("The emitter has a particle update script"), Script))
			{
				return;
			}
			// The compile task consumes the precompiled data without a null check, so the precompile step must still build a
			// request for this script; the missing output node has to be reported by the translator as a compile error.
			FString Failure;
			bool bTranslated = false;
			{
				// Without an output node the graph has no referenced data hash, and the warning saying so is expected.
				LOG_SCOPE_VERBOSITY_OVERRIDE(LogNiagaraEditor, ELogVerbosity::Error);
				bTranslated = FNiagaraCompilationTestUtilities::Translate(*Script, *System, Results, Failure);
			}
			if (!TestTrue(*(TEXT("The precompile step produces a translation request for a script without an output node ") + Failure), bTranslated))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			const bool bNamesOutputNode = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Error).ContainsByPredicate([](const FNiagaraCompileEvent& Event) { return Event.Message.Contains(TEXT("output node")); });
			TestTrue(*(TEXT("The missing output node is reported as an error; events:") + Events), Results.NumErrors > 0);
			TestTrue(*(TEXT("The error says the output node is missing; events:") + Events), bNamesOutputNode);
			TestEqual(TEXT("The translation does not silently succeed"), static_cast<int32>(FNiagaraTranslateResults::TranslateResultsToSummary(&Results)), static_cast<int32>(ENiagaraScriptCompileStatus::NCS_Error));
		});

		// A module call whose script is missing fails translation with an error instead of crashing or succeeding.
		It(TEXT("MissingFunctionScriptIsAnError"), [this]()
		{
			if (!bFixtureReady)
			{
				return;
			}
			UNiagaraNodeOutput* Output = ParticleUpdateOutput();
			UNiagaraScript* ModuleScript = LoadObject<UNiagaraScript>(nullptr, NiagaraTranslatorDiagnosticsTests::ModuleScriptPath);
			if (!TestNotNull(TEXT("The emitter has a particle update output node"), Output) || !TestNotNull(TEXT("The plugin module script loads"), ModuleScript))
			{
				return;
			}
			UNiagaraNodeFunctionCall* ModuleNode = FNiagaraStackGraphUtilities::AddScriptModuleToStack(ModuleScript, *Output);
			if (!TestNotNull(TEXT("The module is added to the particle update stack"), ModuleNode))
			{
				return;
			}
			// Models a module whose script asset was deleted after the call was placed.
			ModuleNode->FunctionScript = nullptr;

			FNiagaraTranslateResults Results;
			if (!TranslateParticleUpdate(Results))
			{
				return;
			}
			const FString Events = FNiagaraCompilationTestUtilities::DescribeEvents(Results);
			const FGuid ModuleNodeGuid = ModuleNode->NodeGuid;
			const FString ModuleName = ModuleNode->GetFunctionName();
			const bool bErrorOnModule = FNiagaraCompilationTestUtilities::GetEvents(Results, ENiagaraCompileEventSeverity::Error).ContainsByPredicate([&ModuleNodeGuid, &ModuleName](const FNiagaraCompileEvent& Event)
			{
				return Event.NodeGuid == ModuleNodeGuid && Event.Message.Contains(ModuleName, ESearchCase::CaseSensitive);
			});
			TestTrue(*(TEXT("The missing function script is reported as an error; events:") + Events), Results.NumErrors > 0);
			TestTrue(*(TEXT("An error on the module call names the module; events:") + Events), bErrorOnModule);
			TestEqual(TEXT("The translation does not silently succeed"), static_cast<int32>(FNiagaraTranslateResults::TranslateResultsToSummary(&Results)), static_cast<int32>(ENiagaraScriptCompileStatus::NCS_Error));
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
