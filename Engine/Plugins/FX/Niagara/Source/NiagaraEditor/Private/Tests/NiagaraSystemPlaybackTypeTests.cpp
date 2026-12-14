// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraphSchema_Niagara.h"
#include "Misc/App.h"
#include "NiagaraComponent.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemEmitterState.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "NiagaraSystemPlaybackTypeResolver.h"
#include "PreviewScene.h"
#include "Stateless/Modules/NiagaraStatelessModule_InitializeParticle.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Stateless/NiagaraStatelessSpawnInfo.h"
#include "UObject/UObjectGlobals.h"
#include "ViewModels/Stack/NiagaraParameterHandle.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"

namespace NiagaraSystemPlaybackTypeTests
{
	const TCHAR* PlaybackTypeToString(ENiagaraSystemPlaybackType PlaybackType)
	{
		switch (PlaybackType)
		{
			case ENiagaraSystemPlaybackType::OneShot:		return TEXT("OneShot");
			case ENiagaraSystemPlaybackType::Continuous:	return TEXT("Continuous");
			default:										return TEXT("Undefined");
		}
	}

	bool TestTemplate(FAutomationTestBase& Test, const TCHAR* SystemPath, ENiagaraEmitterMode ExpectedEmitterMode, ENiagaraSystemPlaybackType ExpectedPlaybackType, ENiagaraPlaybackTypeReasonCode ExpectedReason)
	{
		const UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, SystemPath);
		if (!Test.TestNotNull(FString::Printf(TEXT("Load %s"), SystemPath), System))
		{
			return false;
		}

		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (Handle.GetIsEnabled())
			{
				Test.TestTrue(FString::Printf(TEXT("Emitter %s has the expected mode"), *Handle.GetUniqueInstanceName()), Handle.GetEmitterMode() == ExpectedEmitterMode);
			}
		}

		const FNiagaraPlaybackTypeResult Result = FNiagaraSystemPlaybackTypeResolver::Resolve(*System);
		for (const FNiagaraPlaybackTypeReason& Reason : Result.Reasons)
		{
			Test.AddInfo(FString::Printf(TEXT("%s [%s] %s"), LexToString(Reason.Code), *Reason.EmitterName.ToString(), *Reason.Text));
		}
		Test.TestEqual(TEXT("Resolved playback type"), PlaybackTypeToString(Result.PlaybackType), PlaybackTypeToString(ExpectedPlaybackType));
		Test.TestTrue(FString::Printf(TEXT("Has reason %s"), LexToString(ExpectedReason)), Result.HasReason(ExpectedReason));
		Test.TestEqual(TEXT("Playback type stored on the system"), PlaybackTypeToString(System->GetPlaybackType()), PlaybackTypeToString(ExpectedPlaybackType));

		for (const FString& DurationIssue : Result.DurationIssues)
		{
			Test.AddInfo(FString::Printf(TEXT("Duration issue: %s"), *DurationIssue));
		}
		Test.AddInfo(
			FString::Printf(TEXT("Spawn duration %s, total duration %s"),
			Result.SpawnDuration.IsSet() ? *FString::SanitizeFloat(Result.SpawnDuration.GetValue()) : TEXT("unset"),
			Result.TotalDuration.IsSet() ? *FString::SanitizeFloat(Result.TotalDuration.GetValue()) : TEXT("unset"))
		);
		if (Result.PlaybackType != ENiagaraSystemPlaybackType::OneShot)
		{
			Test.TestFalse(TEXT("Only a one shot has a spawn duration"), Result.SpawnDuration.IsSet());
			Test.TestFalse(TEXT("Only a one shot has a total duration"), Result.TotalDuration.IsSet());
			Test.TestEqual(TEXT("Only a one shot has duration issues"), Result.DurationIssues.Num(), 0);
		}
		else
		{
			Test.TestTrue(TEXT("An unset duration has an issue explaining it"), (Result.SpawnDuration.IsSet() && Result.TotalDuration.IsSet()) || Result.DurationIssues.Num() > 0);
			if (Result.SpawnDuration.IsSet() && Result.TotalDuration.IsSet())
			{
				Test.TestTrue(TEXT("Spawning starts at or after activation"), Result.SpawnDuration.GetValue() >= 0.0f);
				Test.TestTrue(TEXT("Spawning ends before the system does"), Result.SpawnDuration.GetValue() <= Result.TotalDuration.GetValue());
			}
		}
		Test.TestTrue(TEXT("Spawn duration stored on the system"), System->GetPlaybackSpawnDuration() == Result.SpawnDuration);
		Test.TestTrue(TEXT("Total duration stored on the system"), System->GetPlaybackDuration() == Result.TotalDuration);
		return !Test.HasAnyErrors();
	}

	/** A one shot whose inputs are all constants has both durations, and stops spawning before its particles are gone. */
	bool TestOneShotDurations(FAutomationTestBase& Test, const TCHAR* SystemPath)
	{
		const UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, SystemPath);
		if (!Test.TestNotNull(FString::Printf(TEXT("Load %s"), SystemPath), System))
		{
			return false;
		}

		const FNiagaraPlaybackTypeResult Result = FNiagaraSystemPlaybackTypeResolver::Resolve(*System);
		for (const FString& DurationIssue : Result.DurationIssues)
		{
			Test.AddInfo(FString::Printf(TEXT("Duration issue: %s"), *DurationIssue));
		}
		for (const FNiagaraPlaybackTypeEmitterResult& EmitterResult : Result.Emitters)
		{
			Test.AddInfo(FString::Printf(TEXT("Emitter %s spawn end %s, end %s"), *EmitterResult.EmitterName.ToString(),
				EmitterResult.SpawnEnd.IsSet() ? *FString::SanitizeFloat(EmitterResult.SpawnEnd.GetValue()) : TEXT("unset"),
				EmitterResult.End.IsSet() ? *FString::SanitizeFloat(EmitterResult.End.GetValue()) : TEXT("unset")));
		}
		Test.TestEqual(TEXT("Resolved playback type"), PlaybackTypeToString(Result.PlaybackType), PlaybackTypeToString(ENiagaraSystemPlaybackType::OneShot));
		if (Test.TestTrue(TEXT("Has a spawn duration"), Result.SpawnDuration.IsSet()) && Test.TestTrue(TEXT("Has a total duration"), Result.TotalDuration.IsSet()))
		{
			Test.TestTrue(TEXT("Spawning starts at or after activation"), Result.SpawnDuration.GetValue() >= 0.0f);
			Test.TestTrue(TEXT("Spawning ends before the system does"), Result.SpawnDuration.GetValue() < Result.TotalDuration.GetValue());
			Test.TestEqual(TEXT("A known duration has no issues"), Result.DurationIssues.Num(), 0);
		}
		return !Test.HasAnyErrors();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeLightweightOneShotTest, "Niagara.PlaybackType.LightweightOneShot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeLightweightOneShotTest::RunTest(const FString& Parameters)
{
	return NiagaraSystemPlaybackTypeTests::TestTemplate(*this, TEXT("/Niagara/DefaultAssets/Templates/Systems/DirectionalBurstLightweight.DirectionalBurstLightweight"), ENiagaraEmitterMode::Stateless, ENiagaraSystemPlaybackType::OneShot, ENiagaraPlaybackTypeReasonCode::EmitterFinite);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeLightweightLoopingTest, "Niagara.PlaybackType.LightweightLooping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeLightweightLoopingTest::RunTest(const FString& Parameters)
{
	return NiagaraSystemPlaybackTypeTests::TestTemplate(*this, TEXT("/Niagara/DefaultAssets/Templates/Systems/FountainLightweight.FountainLightweight"), ENiagaraEmitterMode::Stateless, ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeStandardOneShotTest, "Niagara.PlaybackType.StandardOneShot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeStandardOneShotTest::RunTest(const FString& Parameters)
{
	return NiagaraSystemPlaybackTypeTests::TestTemplate(*this, TEXT("/Niagara/DefaultAssets/Templates/Systems/DirectionalBurst.DirectionalBurst"), ENiagaraEmitterMode::Standard, ENiagaraSystemPlaybackType::OneShot, ENiagaraPlaybackTypeReasonCode::SystemStateFinite);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeStandardLoopingTest, "Niagara.PlaybackType.StandardLooping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeStandardLoopingTest::RunTest(const FString& Parameters)
{
	return NiagaraSystemPlaybackTypeTests::TestTemplate(*this, TEXT("/Niagara/DefaultAssets/Templates/Systems/AttributeReaderTrails.AttributeReaderTrails"), ENiagaraEmitterMode::Standard, ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterFollowsEndlessSystem);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeEmitterOutlivesSystemTest, "Niagara.PlaybackType.EmitterOutlivesSystem", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeEmitterOutlivesSystemTest::RunTest(const FString& Parameters)
{
	return NiagaraSystemPlaybackTypeTests::TestTemplate(*this, TEXT("/Niagara/VectorFields/VectorFieldVisualizationSystem.VectorFieldVisualizationSystem"), ENiagaraEmitterMode::Standard, ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterOutlivesSystem);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeLightweightDurationTest, "Niagara.PlaybackType.LightweightDuration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeLightweightDurationTest::RunTest(const FString& Parameters)
{
	return NiagaraSystemPlaybackTypeTests::TestOneShotDurations(*this, TEXT("/Niagara/DefaultAssets/Templates/Systems/DirectionalBurstLightweight.DirectionalBurstLightweight"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeStandardDurationTest, "Niagara.PlaybackType.StandardDuration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeStandardDurationTest::RunTest(const FString& Parameters)
{
	return NiagaraSystemPlaybackTypeTests::TestOneShotDurations(*this, TEXT("/Niagara/DefaultAssets/Templates/Systems/SimpleExplosion.SimpleExplosion"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeEventSpawnDurationTest, "Niagara.PlaybackType.EventSpawnDuration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeEventSpawnDurationTest::RunTest(const FString& Parameters)
{
	// The ribbon follower spawns from the leader's events, which the resolver does not follow, so the one shot has no duration.
	const UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, TEXT("/Niagara/DefaultAssets/Templates/Systems/RadialBurst.RadialBurst"));
	if (!TestNotNull(TEXT("Load RadialBurst"), System))
	{
		return false;
	}
	const FNiagaraPlaybackTypeResult Result = FNiagaraSystemPlaybackTypeResolver::Resolve(*System);
	TestTrue(TEXT("Resolved as a one shot"), Result.PlaybackType == ENiagaraSystemPlaybackType::OneShot);
	TestFalse(TEXT("Has no spawn duration"), Result.SpawnDuration.IsSet());
	TestFalse(TEXT("Has no total duration"), Result.TotalDuration.IsSet());
	TestTrue(TEXT("Explains that events are why"), Result.DurationIssues.ContainsByPredicate([](const FString& Issue) { return Issue.Contains(TEXT("spawns particles from events")); }));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeCatchUpTest, "Niagara.PlaybackType.CatchUp", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeCatchUpTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped, Niagara systems only run when rendering is allowed."));
		return true;
	}

	UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, TEXT("/Niagara/DefaultAssets/Templates/Systems/SimpleExplosion.SimpleExplosion"));
	if (!TestNotNull(TEXT("Load SimpleExplosion"), System))
	{
		return false;
	}
	const FNiagaraPlaybackTypeResult Result = FNiagaraSystemPlaybackTypeResolver::Resolve(*System);
	if (!TestTrue(TEXT("Has a total duration"), Result.TotalDuration.IsSet()))
	{
		return false;
	}
	const float TotalDuration = Result.TotalDuration.GetValue();

	FPreviewScene PreviewScene{ FPreviewScene::ConstructionValues() };
	UNiagaraComponent* Component = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	Component->SetAllowScalability(false);
	Component->SetAsset(System);
	Component->SetAutoDestroy(false);
	Component->bWaitForCompilationOnActivate = true;
	PreviewScene.AddComponent(Component, FTransform::Identity);

	// The particles left once a freshly activated system has been caught up, or unset when it did not activate.
	auto CatchUp = [Component](float DeltaSeconds) -> TOptional<int32>
	{
		Component->Activate(true);
		Component->AdvanceSimulation(1, DeltaSeconds, ENiagaraAdvanceSimulationMode::UnclampedDeltaTime);
		FNiagaraSystemInstanceControllerPtr Controller = Component->GetSystemInstanceController();
		if (!Controller.IsValid())
		{
			return TOptional<int32>();
		}
		FNiagaraSystemInstance* SystemInstance = Controller->GetSystemInstance_Unsafe();
		SystemInstance->WaitForConcurrentTickAndFinalize();
		int32 NumParticles = 0;
		for (const FNiagaraEmitterInstanceRef& EmitterInstance : SystemInstance->GetEmitters())
		{
			NumParticles += EmitterInstance->GetNumParticles();
		}
		return NumParticles;
	};

	const TOptional<int32> NumParticlesEarly = CatchUp(TotalDuration * 0.25f);
	const TOptional<int32> NumParticlesLate = CatchUp(TotalDuration + 1.0f);
	if (TestTrue(TEXT("The system activated"), NumParticlesEarly.IsSet() && NumParticlesLate.IsSet()))
	{
		TestTrue(TEXT("A system caught up to early in its life has particles"), NumParticlesEarly.GetValue() > 0);
		// A burst that was only spawned by the catch up, and not aged by it, would still have all its particles.
		TestEqual(TEXT("A system caught up to past its duration has no particles left"), NumParticlesLate.GetValue(), 0);
	}

	PreviewScene.RemoveComponent(Component);
	Component->DestroyComponent();
	return !HasAnyErrors();
}

/**
 * The tests below change a copy of a template system and check what it resolves to against values worked out by hand.
 * They set every input the result depends on, so that a change to a template does not change what is expected.
 */
namespace NiagaraSystemPlaybackTypeTests
{
	const TCHAR* LightweightTemplatePath = TEXT("/Niagara/DefaultAssets/Templates/Systems/DirectionalBurstLightweight.DirectionalBurstLightweight");
	const TCHAR* LightweightLoopingTemplatePath = TEXT("/Niagara/DefaultAssets/Templates/Systems/FountainLightweight.FountainLightweight");
	const TCHAR* StandardTemplatePath = TEXT("/Niagara/DefaultAssets/Templates/Systems/SimpleExplosion.SimpleExplosion");

	const TCHAR* SystemStateModulePath = TEXT("/Niagara/Modules/System/SystemState.SystemState");
	const TCHAR* EmitterStateModulePath = TEXT("/Niagara/Modules/Emitter/EmitterState.EmitterState");
	const TCHAR* SpawnBurstModulePath = TEXT("/Niagara/Modules/Emitter/SpawnBurst_Instantaneous.SpawnBurst_Instantaneous");
	const TCHAR* InitializeParticleModulePath = TEXT("/Niagara/Modules/Spawn/Initialization/V2/InitializeParticle.InitializeParticle");
	const TCHAR* ParticleStateModulePath = TEXT("/Niagara/Modules/Update/Lifetime/ParticleState.ParticleState");

	const float DurationTolerance = 0.001f;

	UNiagaraSystem* DuplicateTemplate(FAutomationTestBase& Test, const TCHAR* SystemPath)
	{
		UNiagaraSystem* Template = LoadObject<UNiagaraSystem>(nullptr, SystemPath);
		if (!Test.TestNotNull(FString::Printf(TEXT("Load %s"), SystemPath), Template))
		{
			return nullptr;
		}
		return DuplicateObject<UNiagaraSystem>(Template, GetTransientPackage());
	}

	/** What a system is expected to resolve to. A one shot with an unset duration has to say why, with an issue that contains IssueText. */
	struct FExpectedPlayback
	{
		ENiagaraSystemPlaybackType PlaybackType = ENiagaraSystemPlaybackType::OneShot;
		TOptional<ENiagaraPlaybackTypeReasonCode> PrimaryCode;
		TOptional<float> SpawnDuration;
		TOptional<float> TotalDuration;
		FString IssueText;
	};

	FExpectedPlayback ExpectOneShot(float SpawnDuration, float TotalDuration)
	{
		FExpectedPlayback Expected;
		Expected.SpawnDuration = SpawnDuration;
		Expected.TotalDuration = TotalDuration;
		return Expected;
	}

	FExpectedPlayback ExpectOneShotWithoutTotal(TOptional<float> SpawnDuration, const TCHAR* IssueText)
	{
		FExpectedPlayback Expected;
		Expected.SpawnDuration = SpawnDuration;
		Expected.IssueText = IssueText;
		return Expected;
	}

	FExpectedPlayback ExpectNotOneShot(ENiagaraSystemPlaybackType PlaybackType, ENiagaraPlaybackTypeReasonCode PrimaryCode)
	{
		FExpectedPlayback Expected;
		Expected.PlaybackType = PlaybackType;
		Expected.PrimaryCode = PrimaryCode;
		return Expected;
	}

	FString DescribeDuration(const TOptional<float>& Duration)
	{
		return Duration.IsSet() ? FString::SanitizeFloat(Duration.GetValue()) : FString(TEXT("unset"));
	}

	bool DurationMatches(const TOptional<float>& Actual, const TOptional<float>& Expected)
	{
		return Actual.IsSet() == Expected.IsSet() && (!Actual.IsSet() || FMath::IsNearlyEqual(Actual.GetValue(), Expected.GetValue(), DurationTolerance));
	}

	void TestResolvesTo(FAutomationTestBase& Test, const TCHAR* CaseName, const UNiagaraSystem& System, const FExpectedPlayback& Expected)
	{
		const FNiagaraPlaybackTypeResult Result = FNiagaraSystemPlaybackTypeResolver::Resolve(System);
		const bool bIssuesMatch = Expected.IssueText.IsEmpty()
			? Result.DurationIssues.IsEmpty()
			: Result.DurationIssues.ContainsByPredicate([&Expected](const FString& Issue) { return Issue.Contains(Expected.IssueText); });
		const bool bMatches = Result.PlaybackType == Expected.PlaybackType
			&& (!Expected.PrimaryCode.IsSet() || Result.PrimaryCode == Expected.PrimaryCode.GetValue())
			&& DurationMatches(Result.SpawnDuration, Expected.SpawnDuration)
			&& DurationMatches(Result.TotalDuration, Expected.TotalDuration)
			&& bIssuesMatch;
		if (bMatches)
		{
			return;
		}

		Test.AddError(FString::Printf(TEXT("%s: expected %s (%s) spawn %s total %s issue '%s', resolved %s (%s) spawn %s total %s"),
			CaseName,
			PlaybackTypeToString(Expected.PlaybackType),
			Expected.PrimaryCode.IsSet() ? LexToString(Expected.PrimaryCode.GetValue()) : TEXT("any reason"),
			*DescribeDuration(Expected.SpawnDuration),
			*DescribeDuration(Expected.TotalDuration),
			*Expected.IssueText,
			PlaybackTypeToString(Result.PlaybackType),
			LexToString(Result.PrimaryCode),
			*DescribeDuration(Result.SpawnDuration),
			*DescribeDuration(Result.TotalDuration)));
		for (const FNiagaraPlaybackTypeReason& Reason : Result.Reasons)
		{
			Test.AddInfo(FString::Printf(TEXT("%s: %s [%s] %s"), CaseName, LexToString(Reason.Code), *Reason.EmitterName.ToString(), *Reason.Text));
		}
		for (const FString& DurationIssue : Result.DurationIssues)
		{
			Test.AddInfo(FString::Printf(TEXT("%s: duration issue: %s"), CaseName, *DurationIssue));
		}
	}

	/** The life cycle of a lightweight emitter, which spawns from a single burst or at a rate. */
	struct FLightweightSetup
	{
		ENiagaraLoopBehavior LoopBehavior = ENiagaraLoopBehavior::Once;
		ENiagaraLoopDurationMode LoopDurationMode = ENiagaraLoopDurationMode::Fixed;
		float LoopDuration = 1.0f;
		int32 LoopCount = 1;
		/** Unset to have no loop delay. */
		TOptional<float> LoopDelay;
		bool bDelayFirstLoopOnly = false;
		ENiagaraEmitterInactiveResponse InactiveResponse = ENiagaraEmitterInactiveResponse::Complete;
		float LifetimeMin = 1.0f;
		float LifetimeMax = 1.0f;
		/** When within a loop the burst happens, unset to spawn at a rate for the whole loop. */
		TOptional<float> BurstTime = 0.0f;
	};

	void ApplyLightweightSetup(FAutomationTestBase& Test, const FNiagaraEmitterHandle& Handle, const FLightweightSetup& Setup)
	{
		UNiagaraStatelessEmitter* StatelessEmitter = Handle.GetStatelessEmitter();
		if (!Test.TestNotNull(FString::Printf(TEXT("Emitter %s is lightweight"), *Handle.GetUniqueInstanceName()), StatelessEmitter))
		{
			return;
		}

		FNiagaraEmitterStateData EmitterState = StatelessEmitter->GetEmitterState();
		EmitterState.LoopBehavior = Setup.LoopBehavior;
		EmitterState.LoopDurationMode = Setup.LoopDurationMode;
		EmitterState.LoopDuration = FNiagaraDistributionRangeFloat(Setup.LoopDuration);
		EmitterState.LoopCount = Setup.LoopCount;
		EmitterState.bLoopDelayEnabled = Setup.LoopDelay.IsSet();
		EmitterState.LoopDelay = FNiagaraDistributionRangeFloat(Setup.LoopDelay.Get(0.0f));
		EmitterState.bDelayFirstLoopOnly = Setup.bDelayFirstLoopOnly;
		EmitterState.InactiveResponse = Setup.InactiveResponse;
		StatelessEmitter->SetEmitterState(EmitterState);

		// The module is only reachable through a const accessor.
		UNiagaraStatelessModule_InitializeParticle* InitializeParticle = const_cast<UNiagaraStatelessModule_InitializeParticle*>(StatelessEmitter->GetModule<UNiagaraStatelessModule_InitializeParticle>());
		if (Test.TestNotNull(TEXT("Lightweight emitter has an Initialize Particle module"), InitializeParticle))
		{
			InitializeParticle->LifetimeDistribution = Setup.LifetimeMin == Setup.LifetimeMax ? FNiagaraDistributionRangeFloat(Setup.LifetimeMin) : FNiagaraDistributionRangeFloat(Setup.LifetimeMin, Setup.LifetimeMax);
		}

		if (StatelessEmitter->GetNumSpawnInfos() == 0)
		{
			StatelessEmitter->AddSpawnInfo();
		}
		for (int32 SpawnInfoIndex = 0; SpawnInfoIndex < StatelessEmitter->GetNumSpawnInfos(); ++SpawnInfoIndex)
		{
			FNiagaraStatelessSpawnInfo* SpawnInfo = StatelessEmitter->GetSpawnInfoByIndex(SpawnInfoIndex);
			SpawnInfo->bEnabled = true;
			SpawnInfo->Type = Setup.BurstTime.IsSet() ? ENiagaraStatelessSpawnInfoType::Burst : ENiagaraStatelessSpawnInfoType::Rate;
			SpawnInfo->SpawnTime = FNiagaraDistributionRangeFloat(Setup.BurstTime.Get(0.0f));
		}
	}

	UNiagaraSystem* MakeLightweightSystem(FAutomationTestBase& Test, const FLightweightSetup& Setup)
	{
		UNiagaraSystem* System = DuplicateTemplate(Test, LightweightTemplatePath);
		if (System != nullptr)
		{
			for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
			{
				ApplyLightweightSetup(Test, Handle, Setup);
			}
		}
		return System;
	}

	void TestLightweight(FAutomationTestBase& Test, const TCHAR* CaseName, const FLightweightSetup& Setup, const FExpectedPlayback& Expected)
	{
		if (const UNiagaraSystem* System = MakeLightweightSystem(Test, Setup))
		{
			TestResolvesTo(Test, CaseName, *System, Expected);
		}
	}

	enum class EInputKind : uint8
	{
		Float,
		Int,
		Bool,
		Enum,
	};

	/** A constant to give a module input. An enum is named by the start of its entry's display name. */
	struct FInputSetting
	{
		FName Name;
		EInputKind Kind = EInputKind::Float;
		float FloatValue = 0.0f;
		int32 IntValue = 0;
		FString EnumName;
	};

	FInputSetting FloatInput(const TCHAR* Name, float Value)
	{
		FInputSetting Setting;
		Setting.Name = Name;
		Setting.Kind = EInputKind::Float;
		Setting.FloatValue = Value;
		return Setting;
	}

	FInputSetting IntInput(const TCHAR* Name, int32 Value)
	{
		FInputSetting Setting;
		Setting.Name = Name;
		Setting.Kind = EInputKind::Int;
		Setting.IntValue = Value;
		return Setting;
	}

	FInputSetting BoolInput(const TCHAR* Name, bool bValue)
	{
		FInputSetting Setting;
		Setting.Name = Name;
		Setting.Kind = EInputKind::Bool;
		Setting.IntValue = bValue ? 1 : 0;
		return Setting;
	}

	FInputSetting EnumInput(const TCHAR* Name, const TCHAR* EnumName)
	{
		FInputSetting Setting;
		Setting.Name = Name;
		Setting.Kind = EInputKind::Enum;
		Setting.EnumName = EnumName;
		return Setting;
	}

	bool MakeInputVariable(const FNiagaraTypeDefinition& Type, const FInputSetting& Setting, FNiagaraVariable& OutVariable, FString& OutError)
	{
		OutVariable = FNiagaraVariable(Type, Setting.Name);
		OutVariable.AllocateData();
		if (Setting.Kind == EInputKind::Float && Type == FNiagaraTypeDefinition::GetFloatDef())
		{
			OutVariable.SetValue(Setting.FloatValue);
			return true;
		}
		if (Setting.Kind == EInputKind::Int && Type == FNiagaraTypeDefinition::GetIntDef())
		{
			OutVariable.SetValue(Setting.IntValue);
			return true;
		}
		if (Setting.Kind == EInputKind::Bool && Type == FNiagaraTypeDefinition::GetBoolDef())
		{
			OutVariable.SetValue(FNiagaraBool(Setting.IntValue != 0));
			return true;
		}
		const UEnum* Enum = Setting.Kind == EInputKind::Enum ? Type.GetEnum() : nullptr;
		if (Enum == nullptr)
		{
			OutError = FString::Printf(TEXT("has type %s"), *Type.GetName());
			return false;
		}

		// The last entry of an enum is its generated MAX value.
		TArray<FString> EntryNames;
		for (int32 EntryIndex = 0; EntryIndex < Enum->NumEnums() - 1; ++EntryIndex)
		{
			EntryNames.Add(Enum->GetDisplayNameTextByIndex(EntryIndex).ToString());
		}
		int32 EntryIndex = EntryNames.IndexOfByKey(Setting.EnumName);
		if (EntryIndex == INDEX_NONE)
		{
			EntryIndex = EntryNames.IndexOfByPredicate([&Setting](const FString& EntryName) { return EntryName.StartsWith(Setting.EnumName); });
		}
		if (EntryIndex == INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("has no entry '%s', it has: %s"), *Setting.EnumName, *FString::Join(EntryNames, TEXT(", ")));
			return false;
		}
		const int32 EntryValue = int32(Enum->GetValueByIndex(EntryIndex));
		OutVariable.SetData(reinterpret_cast<const uint8*>(&EntryValue));
		return true;
	}

	/** A module in the stack of a system or of one of its emitters, with the script that holds the module's rapid iteration parameters. */
	struct FModuleRef
	{
		UNiagaraNodeFunctionCall* Node = nullptr;
		UNiagaraScript* Script = nullptr;
		/** Empty for a system module. */
		FString UniqueEmitterName;
	};

	UNiagaraGraph* GetGraph(UNiagaraScriptSourceBase* SourceBase)
	{
		UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(SourceBase);
		return Source ? Source->NodeGraph.Get() : nullptr;
	}

	/** The enabled modules that call the script at ModulePath, in the system stack and in the stacks of its enabled emitters. An emitter name narrows it to that emitter. */
	TArray<FModuleRef> FindModules(UNiagaraSystem& System, const TCHAR* ModulePath, const FString& OnlyEmitterName = FString())
	{
		auto IsWanted = [ModulePath](const UNiagaraNodeFunctionCall* Node)
		{
			return Node != nullptr && Node->IsNodeEnabled() && Node->FunctionScript != nullptr && Node->FunctionScript->GetPathName() == ModulePath;
		};

		TArray<FModuleRef> Modules;
		UNiagaraGraph* SystemGraph = System.GetSystemSpawnScript() ? GetGraph(System.GetSystemSpawnScript()->GetLatestSource()) : nullptr;
		if (SystemGraph != nullptr && OnlyEmitterName.IsEmpty())
		{
			for (ENiagaraScriptUsage Usage : { ENiagaraScriptUsage::SystemSpawnScript, ENiagaraScriptUsage::SystemUpdateScript })
			{
				TArray<UNiagaraNodeFunctionCall*> ModuleNodes;
				if (UNiagaraNodeOutput* OutputNode = SystemGraph->FindEquivalentOutputNode(Usage, FGuid()))
				{
					FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*OutputNode, ModuleNodes);
				}
				for (UNiagaraNodeFunctionCall* ModuleNode : ModuleNodes)
				{
					if (IsWanted(ModuleNode))
					{
						// The system state is read from the update script whichever of the two stacks the module is in.
						Modules.Add({ ModuleNode, System.GetSystemUpdateScript(), FString() });
					}
				}
			}
		}

		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			FVersionedNiagaraEmitterData* EmitterData = Handle.GetIsEnabled() && Handle.GetEmitterMode() != ENiagaraEmitterMode::Stateless ? Handle.GetEmitterData() : nullptr;
			UNiagaraGraph* EmitterGraph = EmitterData ? GetGraph(EmitterData->GraphSource) : nullptr;
			if (EmitterGraph == nullptr || (!OnlyEmitterName.IsEmpty() && OnlyEmitterName != Handle.GetUniqueInstanceName()))
			{
				continue;
			}
			for (UNiagaraNodeFunctionCall* ModuleNode : FNiagaraStackGraphUtilities::GetAllModuleNodes(EmitterGraph))
			{
				const UNiagaraNodeOutput* OutputNode = IsWanted(ModuleNode) ? FNiagaraStackGraphUtilities::GetEmitterOutputNodeForStackNode(*ModuleNode) : nullptr;
				if (OutputNode != nullptr)
				{
					Modules.Add({ ModuleNode, EmitterData->GetScript(OutputNode->GetUsage(), OutputNode->GetUsageId()), Handle.GetUniqueInstanceName() });
				}
			}
		}
		return Modules;
	}

	/** Gives a module input a constant the way the stack stores one: on the static switch pin, on the override pin, or as a rapid iteration parameter. */
	bool SetModuleInput(const FModuleRef& Module, const FInputSetting& Setting, FString& OutError)
	{
		UNiagaraGraph* CalledGraph = Module.Node->GetCalledGraph();
		if (CalledGraph == nullptr)
		{
			OutError = TEXT("module graph is missing");
			return false;
		}

		const UEdGraphSchema_Niagara* Schema = GetDefault<UEdGraphSchema_Niagara>();
		FNiagaraVariable Variable;
		FString PinDefaultValue;
		for (const FNiagaraVariable& SwitchInput : CalledGraph->FindStaticSwitchInputs())
		{
			if (SwitchInput.GetName() != Setting.Name)
			{
				continue;
			}
			UEdGraphPin* SwitchPin = Module.Node->FindStaticSwitchInputPin(Setting.Name);
			if (SwitchPin == nullptr || SwitchPin->LinkedTo.Num() > 0)
			{
				OutError = TEXT("static switch has no pin to set");
				return false;
			}
			if (!MakeInputVariable(SwitchInput.GetType(), Setting, Variable, OutError))
			{
				return false;
			}
			if (!Schema->TryGetPinDefaultValueFromNiagaraVariable(Variable, PinDefaultValue))
			{
				OutError = TEXT("static switch value has no pin form");
				return false;
			}
			SwitchPin->DefaultValue = PinDefaultValue;
			return true;
		}

		const FName ModuleInputName(*(FString(TEXT("Module.")) + Setting.Name.ToString()));
		const UNiagaraScriptVariable* ScriptVariable = CalledGraph->GetScriptVariable(ModuleInputName);
		if (ScriptVariable == nullptr)
		{
			OutError = TEXT("input not found on the module");
			return false;
		}
		const FNiagaraTypeDefinition InputType = ScriptVariable->Variable.GetType();
		if (!MakeInputVariable(InputType, Setting, Variable, OutError))
		{
			return false;
		}

		const FNiagaraParameterHandle AliasedHandle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(ModuleInputName), Module.Node);
		UEdGraphPin* OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Module.Node, AliasedHandle);
		if (OverridePin == nullptr && !FNiagaraStackGraphUtilities::IsRapidIterationType(InputType))
		{
			// A bool or an enum left at the module default has no pin until it is first set.
			OverridePin = &FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*Module.Node, AliasedHandle, InputType, ScriptVariable->Metadata.GetVariableGuid(), FGuid());
		}
		if (OverridePin != nullptr)
		{
			if (!Schema->TryGetPinDefaultValueFromNiagaraVariable(Variable, PinDefaultValue))
			{
				OutError = TEXT("value has no pin form");
				return false;
			}
			// Whatever drove the input before, a dynamic input or a parameter, is replaced by the constant.
			OverridePin->BreakAllPinLinks();
			OverridePin->DefaultValue = PinDefaultValue;
			return true;
		}

		if (Module.Script == nullptr || !FNiagaraStackGraphUtilities::IsRapidIterationType(InputType))
		{
			OutError = TEXT("input has nowhere to hold a constant");
			return false;
		}
		const FNiagaraVariable RapidIterationParameter = FNiagaraStackGraphUtilities::CreateRapidIterationParameter(Module.UniqueEmitterName, Module.Script->GetUsage(), AliasedHandle.GetParameterHandleString(), InputType);
		Module.Script->RapidIterationParameters.SetParameterData(Variable.GetData(), RapidIterationParameter, true);
		return true;
	}

	/** Sets the inputs on every module that calls the script at ModulePath, which has to be at least one. */
	void SetInputs(FAutomationTestBase& Test, UNiagaraSystem& System, const TCHAR* ModulePath, std::initializer_list<FInputSetting> Settings, const FString& OnlyEmitterName = FString())
	{
		const TArray<FModuleRef> Modules = FindModules(System, ModulePath, OnlyEmitterName);
		if (Modules.IsEmpty())
		{
			Test.AddError(FString::Printf(TEXT("No enabled module %s found"), ModulePath));
		}
		for (const FModuleRef& Module : Modules)
		{
			for (const FInputSetting& Setting : Settings)
			{
				FString Error;
				if (!SetModuleInput(Module, Setting, Error))
				{
					Test.AddError(FString::Printf(TEXT("Could not set input '%s' of %s [%s]: %s"), *Setting.Name.ToString(), *Module.Node->GetFunctionName(), *Module.UniqueEmitterName, *Error));
				}
			}
		}
	}

	const float StandardSystemLoopDuration = 5.0f;
	const float StandardEmitterLoopDuration = 1.0f;
	const float StandardBurstTime = 0.5f;
	const float StandardLifetime = 2.0f;

	/**
	 * A copy of the standard template with every life cycle input set:
	 * the system loops once for 5 seconds and lets its emitters finish, and each emitter runs its own single loop of 1 second,
	 * bursts 0.5 seconds into it, and has particles that live for 2 seconds and are killed when that has elapsed.
	 */
	UNiagaraSystem* MakeStandardSystem(FAutomationTestBase& Test)
	{
		UNiagaraSystem* System = DuplicateTemplate(Test, StandardTemplatePath);
		if (System == nullptr)
		{
			return nullptr;
		}
		SetInputs(Test, *System, SystemStateModulePath, {
			EnumInput(TEXT("Loop Behavior"), TEXT("Once")),
			EnumInput(TEXT("Inactive Response"), TEXT("Complete")),
			FloatInput(TEXT("Loop Duration"), StandardSystemLoopDuration),
			BoolInput(TEXT("UseLoopDelay"), false) });
		SetInputs(Test, *System, EmitterStateModulePath, {
			EnumInput(TEXT("Life Cycle Mode"), TEXT("Self")),
			EnumInput(TEXT("Scalability Mode"), TEXT("Self")),
			EnumInput(TEXT("Inactive Response"), TEXT("Complete")),
			EnumInput(TEXT("Loop Behavior"), TEXT("Once")),
			EnumInput(TEXT("Loop Duration Mode"), TEXT("Fixed")),
			FloatInput(TEXT("Loop Duration"), StandardEmitterLoopDuration),
			BoolInput(TEXT("UseLoopDelay"), false) });
		SetInputs(Test, *System, SpawnBurstModulePath, { FloatInput(TEXT("Spawn Time"), StandardBurstTime) });
		SetInputs(Test, *System, InitializeParticleModulePath, {
			EnumInput(TEXT("Lifetime Mode"), TEXT("Direct Set")),
			FloatInput(TEXT("Lifetime"), StandardLifetime) });
		SetInputs(Test, *System, ParticleStateModulePath, {
			BoolInput(TEXT("Kill Particles When Lifetime Has Elapsed"), true),
			BoolInput(TEXT("Loop Particles Lifetime"), false) });
		return System;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeTemplateDurationsTest, "Niagara.PlaybackType.TemplateDurations", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeTemplateDurationsTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	// The durations these templates resolved to when simulating them was checked against the resolver.
	if (const UNiagaraSystem* Lightweight = LoadObject<UNiagaraSystem>(nullptr, LightweightTemplatePath))
	{
		TestResolvesTo(*this, TEXT("Lightweight burst template"), *Lightweight, ExpectOneShot(0.0f, 1.75f));
	}
	if (const UNiagaraSystem* Standard = LoadObject<UNiagaraSystem>(nullptr, StandardTemplatePath))
	{
		TestResolvesTo(*this, TEXT("Standard explosion template"), *Standard, ExpectOneShot(0.0f, 2.25f));
	}

	// A copy has to resolve as the asset does, or the tests that change a copy say nothing about assets.
	if (const UNiagaraSystem* LightweightCopy = DuplicateTemplate(*this, LightweightTemplatePath))
	{
		TestResolvesTo(*this, TEXT("Copy of the lightweight burst template"), *LightweightCopy, ExpectOneShot(0.0f, 1.75f));
	}
	if (const UNiagaraSystem* StandardCopy = DuplicateTemplate(*this, StandardTemplatePath))
	{
		TestResolvesTo(*this, TEXT("Copy of the standard explosion template"), *StandardCopy, ExpectOneShot(0.0f, 2.25f));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeLightweightVariantsTest, "Niagara.PlaybackType.LightweightVariants", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeLightweightVariantsTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	{
		FLightweightSetup Setup;
		Setup.LoopDuration = 2.0f;
		Setup.BurstTime = 0.5f;
		TestLightweight(*this, TEXT("Particles gone before the loop ends"), Setup, ExpectOneShot(0.5f, 2.0f));
	}
	{
		FLightweightSetup Setup;
		Setup.BurstTime = 0.5f;
		Setup.LifetimeMin = 1.0f;
		Setup.LifetimeMax = 3.0f;
		TestLightweight(*this, TEXT("Longest lifetime of a range outlives the loop"), Setup, ExpectOneShot(0.5f, 3.5f));
	}
	{
		FLightweightSetup Setup;
		Setup.BurstTime = 3.0f;
		TestLightweight(*this, TEXT("Burst timed after the loop ends"), Setup, ExpectOneShot(1.0f, 2.0f));
	}
	{
		FLightweightSetup Setup;
		Setup.LoopDuration = 2.0f;
		Setup.BurstTime.Reset();
		TestLightweight(*this, TEXT("Rate spawns until the loop ends"), Setup, ExpectOneShot(2.0f, 3.0f));
	}
	{
		// Three loops of 1 second, each after a delay of 0.5 seconds, so the last starts at 3.5.
		FLightweightSetup Setup;
		Setup.LoopBehavior = ENiagaraLoopBehavior::Multiple;
		Setup.LoopCount = 3;
		Setup.LoopDelay = 0.5f;
		Setup.BurstTime = 0.25f;
		Setup.LifetimeMin = Setup.LifetimeMax = 2.0f;
		TestLightweight(*this, TEXT("Multiple loops with a delay before each"), Setup, ExpectOneShot(3.75f, 5.75f));

		Setup.bDelayFirstLoopOnly = true;
		TestLightweight(*this, TEXT("Multiple loops with a delay before the first only"), Setup, ExpectOneShot(2.75f, 4.75f));

		Setup.LoopDelay.Reset();
		TestLightweight(*this, TEXT("Multiple loops without a delay"), Setup, ExpectOneShot(2.25f, 4.25f));
	}
	{
		FLightweightSetup Setup;
		Setup.LoopDuration = 2.0f;
		Setup.LifetimeMin = Setup.LifetimeMax = 5.0f;
		Setup.InactiveResponse = ENiagaraEmitterInactiveResponse::Kill;
		TestLightweight(*this, TEXT("Inactive Response Kill ends the particles with the loop"), Setup, ExpectOneShot(0.0f, 2.0f));
	}
	{
		FLightweightSetup Setup;
		Setup.LoopDuration = 400.0f;
		TestLightweight(*this, TEXT("Loop longer than a one shot is resolved for"), Setup, ExpectOneShotWithoutTotal(0.0f, TEXT("only resolved up to")));

		Setup.BurstTime.Reset();
		TestLightweight(*this, TEXT("Spawning for longer than a one shot is resolved for"), Setup, ExpectOneShotWithoutTotal(TOptional<float>(), TEXT("only resolved up to")));
	}
	{
		FLightweightSetup Setup;
		Setup.LoopBehavior = ENiagaraLoopBehavior::Infinite;
		TestLightweight(*this, TEXT("Infinite loops"), Setup, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop));

		Setup.LoopBehavior = ENiagaraLoopBehavior::Once;
		Setup.LoopDurationMode = ENiagaraLoopDurationMode::Infinite;
		TestLightweight(*this, TEXT("One loop of infinite duration"), Setup, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteDuration));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeMultipleEmittersTest, "Niagara.PlaybackType.MultipleEmitters", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeMultipleEmittersTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	FLightweightSetup ShortSetup;
	ShortSetup.BurstTime = 0.25f;
	FLightweightSetup LongSetup;
	LongSetup.LoopDuration = 3.0f;
	LongSetup.BurstTime = 2.0f;
	LongSetup.LifetimeMin = LongSetup.LifetimeMax = 4.0f;
	FLightweightSetup EndlessSetup;
	EndlessSetup.LoopBehavior = ENiagaraLoopBehavior::Infinite;

	// A second emitter is added as a copy of the template's own.
	auto MakeTwoEmitterSystem = [this, &ShortSetup](const FLightweightSetup& SecondSetup) -> UNiagaraSystem*
	{
		UNiagaraSystem* System = MakeLightweightSystem(*this, ShortSetup);
		if (System == nullptr || !TestTrue(TEXT("The lightweight template has an emitter"), System->GetEmitterHandles().Num() > 0))
		{
			return nullptr;
		}
		const FNiagaraEmitterHandle FirstHandle = System->GetEmitterHandles()[0];
		System->DuplicateEmitterHandle(FirstHandle, FName("SecondEmitter"));
		ApplyLightweightSetup(*this, System->GetEmitterHandles().Last(), SecondSetup);
		return System;
	};

	if (UNiagaraSystem* System = MakeTwoEmitterSystem(LongSetup))
	{
		TestResolvesTo(*this, TEXT("The durations are those of the emitter that ends last"), *System, ExpectOneShot(2.0f, 6.0f));
	}
	if (UNiagaraSystem* System = MakeTwoEmitterSystem(EndlessSetup))
	{
		TestResolvesTo(*this, TEXT("One endless emitter makes the system continuous"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop));

		System->GetEmitterHandles().Last().SetIsEnabled(false, *System, false);
		TestResolvesTo(*this, TEXT("A disabled endless emitter is ignored"), *System, ExpectOneShot(0.25f, 1.25f));

		System->GetEmitterHandles()[0].SetIsEnabled(false, *System, false);
		TestResolvesTo(*this, TEXT("No enabled emitters"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Undefined, ENiagaraPlaybackTypeReasonCode::NoEnabledEmitters));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeModeOverrideTest, "Niagara.PlaybackType.ModeOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeModeOverrideTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	FLightweightSetup Setup;
	Setup.BurstTime = 0.5f;
	Setup.LifetimeMin = Setup.LifetimeMax = 2.0f;
	if (UNiagaraSystem* System = MakeLightweightSystem(*this, Setup))
	{
		System->SetPlaybackTypeMode(ENiagaraSystemPlaybackTypeMode::Auto);
		TestEqual(TEXT("Auto stores the resolved type"), PlaybackTypeToString(System->GetPlaybackType()), PlaybackTypeToString(ENiagaraSystemPlaybackType::OneShot));
		TestTrue(TEXT("Auto stores the resolved spawn duration"), DurationMatches(System->GetPlaybackSpawnDuration(), 0.5f));
		TestTrue(TEXT("Auto stores the resolved total duration"), DurationMatches(System->GetPlaybackDuration(), 2.5f));

		System->SetPlaybackDurationOverride(4.0f);
		TestTrue(TEXT("An estimate replaces the total duration"), DurationMatches(System->GetPlaybackDuration(), 4.0f));
		TestTrue(TEXT("An estimate longer than the spawn duration leaves it alone"), DurationMatches(System->GetPlaybackSpawnDuration(), 0.5f));

		System->SetPlaybackDurationOverride(0.25f);
		TestTrue(TEXT("An estimate shorter than the spawn duration shortens it"), DurationMatches(System->GetPlaybackSpawnDuration(), 0.25f));

		System->SetPlaybackDurationOverride(TOptional<float>());
		TestTrue(TEXT("Removing the estimate restores the total duration"), DurationMatches(System->GetPlaybackDuration(), 2.5f));

		System->SetPlaybackTypeMode(ENiagaraSystemPlaybackTypeMode::Continuous);
		TestEqual(TEXT("Continuous mode overrides a one shot"), PlaybackTypeToString(System->GetPlaybackType()), PlaybackTypeToString(ENiagaraSystemPlaybackType::Continuous));
		TestFalse(TEXT("A system forced continuous has no spawn duration"), System->GetPlaybackSpawnDuration().IsSet());
		TestFalse(TEXT("A system forced continuous has no total duration"), System->GetPlaybackDuration().IsSet());
	}

	if (UNiagaraSystem* LoopingSystem = DuplicateTemplate(*this, LightweightLoopingTemplatePath))
	{
		LoopingSystem->SetPlaybackTypeMode(ENiagaraSystemPlaybackTypeMode::OneShot);
		TestEqual(TEXT("One shot mode overrides a looping system"), PlaybackTypeToString(LoopingSystem->GetPlaybackType()), PlaybackTypeToString(ENiagaraSystemPlaybackType::OneShot));
		TestFalse(TEXT("A looping system forced one shot has no total duration"), LoopingSystem->GetPlaybackDuration().IsSet());

		LoopingSystem->SetPlaybackDurationOverride(3.0f);
		TestTrue(TEXT("A looping system forced one shot takes its duration from the estimate"), DurationMatches(LoopingSystem->GetPlaybackDuration(), 3.0f));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeStandardLifeCycleTest, "Niagara.PlaybackType.StandardLifeCycle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeStandardLifeCycleTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// Each emitter stops spawning at its burst, and ends when the burst's particles have lived out their lifetime.
		TestResolvesTo(*this, TEXT("Emitters that run their own single loop"), *System, ExpectOneShot(0.5f, 2.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, SystemStateModulePath, { FloatInput(TEXT("Loop Duration"), 1.5f), EnumInput(TEXT("Inactive Response"), TEXT("Kill")) });
		TestResolvesTo(*this, TEXT("System Inactive Response Kill ends everything with the system loop"), *System, ExpectOneShot(0.5f, 1.5f));

		SetInputs(*this, *System, SystemStateModulePath, { FloatInput(TEXT("Loop Duration"), 0.25f) });
		TestResolvesTo(*this, TEXT("System that kills before the emitters burst"), *System, ExpectOneShot(0.25f, 0.25f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Inactive Response"), TEXT("Kill")) });
		TestResolvesTo(*this, TEXT("Emitter Inactive Response Kill ends the particles with the emitter loop"), *System, ExpectOneShot(0.5f, 1.0f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// Two loops of 1 second, each after a delay of 0.5 seconds, so the last starts at 2.
		SetInputs(*this, *System, EmitterStateModulePath, {
			EnumInput(TEXT("Loop Behavior"), TEXT("Multiple")),
			IntInput(TEXT("Loop Count"), 2),
			BoolInput(TEXT("UseLoopDelay"), true),
			FloatInput(TEXT("Loop Delay"), 0.5f),
			BoolInput(TEXT("Delay First Loop Only"), false) });
		TestResolvesTo(*this, TEXT("Emitters that loop twice with a delay before each"), *System, ExpectOneShot(2.5f, 4.5f));

		SetInputs(*this, *System, EmitterStateModulePath, { BoolInput(TEXT("Delay First Loop Only"), true) });
		TestResolvesTo(*this, TEXT("Emitters that loop twice with a delay before the first only"), *System, ExpectOneShot(2.0f, 4.0f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// A follower runs on the system's loop of 5 seconds, and its own Inactive Response is not applied.
		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Life Cycle Mode"), TEXT("System")), EnumInput(TEXT("Inactive Response"), TEXT("Kill")) });
		SetInputs(*this, *System, InitializeParticleModulePath, { FloatInput(TEXT("Lifetime"), 6.0f) });
		TestResolvesTo(*this, TEXT("Emitters that follow the system life cycle"), *System, ExpectOneShot(0.5f, 6.5f));

		SetInputs(*this, *System, SystemStateModulePath, { EnumInput(TEXT("Loop Behavior"), TEXT("Infinite")) });
		TestResolvesTo(*this, TEXT("Emitters that follow a system that loops forever"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterFollowsEndlessSystem));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, SystemStateModulePath, { EnumInput(TEXT("Loop Behavior"), TEXT("Infinite")) });
		TestResolvesTo(*this, TEXT("Emitters that end by themselves in a system that loops forever"), *System, ExpectOneShot(0.5f, 2.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// The system's loop of 5 seconds ends the emitters, which can spawn right up to it.
		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Loop Behavior"), TEXT("Infinite")) });
		TestResolvesTo(*this, TEXT("Endless emitters ended by the system"), *System, ExpectOneShot(5.0f, 7.0f));

		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Scalability Mode"), TEXT("System")) });
		TestResolvesTo(*this, TEXT("Endless emitters that ignore the system ending"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterOutlivesSystem));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Loop Duration Mode"), TEXT("Infinite")), EnumInput(TEXT("Scalability Mode"), TEXT("System")) });
		TestResolvesTo(*this, TEXT("Emitters with one loop of infinite duration"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterOutlivesSystem));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Inactive Response"), TEXT("Continue")) });
		TestResolvesTo(*this, TEXT("Emitters that wait for the system to complete"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, EmitterStateModulePath, { FloatInput(TEXT("Loop Duration"), 400.0f) });
		SetInputs(*this, *System, SystemStateModulePath, { FloatInput(TEXT("Loop Duration"), 500.0f) });
		TestResolvesTo(*this, TEXT("Emitter loop longer than a one shot is resolved for"), *System, ExpectOneShotWithoutTotal(0.5f, TEXT("only resolved up to")));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		for (const FModuleRef& Module : FindModules(*System, EmitterStateModulePath))
		{
			Module.Node->SetEnabledState(ENodeEnabledState::Disabled, true);
		}
		TestResolvesTo(*this, TEXT("Emitters without an Emitter State module"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Undefined, ENiagaraPlaybackTypeReasonCode::NoStateModule));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeStandardParticlesTest, "Niagara.PlaybackType.StandardParticles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeStandardParticlesTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, InitializeParticleModulePath, {
			EnumInput(TEXT("Lifetime Mode"), TEXT("Random")),
			FloatInput(TEXT("Lifetime Min"), 1.0f),
			FloatInput(TEXT("Lifetime Max"), 3.0f) });
		TestResolvesTo(*this, TEXT("Longest lifetime of a random range"), *System, ExpectOneShot(0.5f, 3.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// A looping lifetime can restart right up to the emitter's loop ending at 1 second, and then runs out once more.
		SetInputs(*this, *System, ParticleStateModulePath, { BoolInput(TEXT("Loop Particles Lifetime"), true) });
		TestResolvesTo(*this, TEXT("Particles whose lifetime loops"), *System, ExpectOneShot(0.5f, 3.0f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, ParticleStateModulePath, {
			BoolInput(TEXT("Kill Particles When Lifetime Has Elapsed"), false),
			BoolInput(TEXT("Let Infinitely Lived Particles Die When Emitter Deactivates"), true) });
		TestResolvesTo(*this, TEXT("Particles that only die when the emitter deactivates"), *System, ExpectOneShotWithoutTotal(0.5f, TEXT("No module kills the particles when their lifetime has elapsed")));

		SetInputs(*this, *System, ParticleStateModulePath, { BoolInput(TEXT("Let Infinitely Lived Particles Die When Emitter Deactivates"), false) });
		TestResolvesTo(*this, TEXT("Particles that nothing kills"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::ParticlesNeverDie));

		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Inactive Response"), TEXT("Kill")) });
		TestResolvesTo(*this, TEXT("Particles that nothing kills in an emitter that kills them when it ends"), *System, ExpectOneShot(0.5f, 1.0f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		for (const FModuleRef& Module : FindModules(*System, ParticleStateModulePath))
		{
			Module.Node->SetEnabledState(ENodeEnabledState::Disabled, true);
		}
		TestResolvesTo(*this, TEXT("Emitters without a Particle State module"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Undefined, ENiagaraPlaybackTypeReasonCode::ParticlesMayNeverDie));
	}
	return !HasAnyErrors();
}

/** The tests below give inputs something other than a constant, and add modules to the stacks, the way an author would. */
namespace NiagaraSystemPlaybackTypeTests
{
	const TCHAR* SpawnRateModulePath = TEXT("/Niagara/Modules/Emitter/SpawnRate.SpawnRate");
	const TCHAR* CompleteIfUnusedModulePath = TEXT("/Niagara/Modules/System/CompleteIfUnused.CompleteIfUnused");
	const TCHAR* RandomRangeFloatPath = TEXT("/Niagara/DynamicInputs/UniformRange/V2/RandomRangeFloat.RandomRangeFloat");
	const TCHAR* SubtractFloatPath = TEXT("/Niagara/DynamicInputs/Subtract/Subtract_Float.Subtract_Float");
	const TCHAR* FracFloatPath = TEXT("/Niagara/DynamicInputs/Math/Frac_Float.Frac_Float");
	const TCHAR* DivideIntPath = TEXT("/Niagara/DynamicInputs/Divide/Divide_Int.Divide_Int");
	const TCHAR* ModuloIntPath = TEXT("/Niagara/DynamicInputs/Fmod/ModuloInt.ModuloInt");
	const TCHAR* FloatFromIntPath =TEXT("/Niagara/DynamicInputs/TypeConversions/MakeFloatFromInt.MakeFloatFromInt");
	const TCHAR* IntFromFloatPath = TEXT("/Niagara/DynamicInputs/TypeConversions/MakeIntFromFloat.MakeIntFromFloat");
	const TCHAR* FloatFromCurvePath = TEXT("/Niagara/DynamicInputs/ValueFromCurve/FloatFromCurve.FloatFromCurve");

	void SetInputs(FAutomationTestBase& Test, TConstArrayView<FModuleRef> Modules, std::initializer_list<FInputSetting> Settings)
	{
		for (const FModuleRef& Module : Modules)
		{
			for (const FInputSetting& Setting : Settings)
			{
				FString Error;
				if (!SetModuleInput(Module, Setting, Error))
				{
					Test.AddError(FString::Printf(TEXT("Could not set input '%s' of %s [%s]: %s"), *Setting.Name.ToString(), *Module.Node->GetFunctionName(), *Module.UniqueEmitterName, *Error));
				}
			}
		}
	}

	/** The pin that holds what a module input is set to when that is not a plain constant, made if the input has not been set before. */
	UEdGraphPin* GetOrCreateOverridePin(FAutomationTestBase& Test, const FModuleRef& Module, const TCHAR* InputName)
	{
		const FName ModuleInputName(*(FString(TEXT("Module.")) + InputName));
		UNiagaraGraph* CalledGraph = Module.Node->GetCalledGraph();
		const UNiagaraScriptVariable* ScriptVariable = CalledGraph ? CalledGraph->GetScriptVariable(ModuleInputName) : nullptr;
		if (ScriptVariable == nullptr)
		{
			Test.AddError(FString::Printf(TEXT("Input '%s' not found on %s [%s]"), InputName, *Module.Node->GetFunctionName(), *Module.UniqueEmitterName));
			return nullptr;
		}
		const FNiagaraParameterHandle AliasedHandle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(ModuleInputName), Module.Node);
		return &FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*Module.Node, AliasedHandle, ScriptVariable->Variable.GetType(), ScriptVariable->Metadata.GetVariableGuid(), FGuid());
	}

	/** Has each module take the input from a dynamic input, and gives back the dynamic inputs so that their own inputs can be set. */
	TArray<FModuleRef> SetDynamicInputs(FAutomationTestBase& Test, TConstArrayView<FModuleRef> Modules, const TCHAR* InputName, const TCHAR* DynamicInputPath)
	{
		TArray<FModuleRef> DynamicInputs;
		UNiagaraScript* DynamicInputScript = LoadObject<UNiagaraScript>(nullptr, DynamicInputPath);
		if (!Test.TestNotNull(FString::Printf(TEXT("Load %s"), DynamicInputPath), DynamicInputScript))
		{
			return DynamicInputs;
		}
		for (const FModuleRef& Module : Modules)
		{
			if (UEdGraphPin* OverridePin = GetOrCreateOverridePin(Test, Module, InputName))
			{
				UNiagaraNodeFunctionCall* DynamicInputNode = nullptr;
				FNiagaraStackGraphUtilities::SetDynamicInputForFunctionInput(*OverridePin, DynamicInputScript, DynamicInputNode);
				if (Test.TestNotNull(FString::Printf(TEXT("Dynamic input for '%s'"), InputName), DynamicInputNode))
				{
					DynamicInputs.Add({ DynamicInputNode, Module.Script, Module.UniqueEmitterName });
				}
			}
		}
		return DynamicInputs;
	}

	void LinkInputs(FAutomationTestBase& Test, TConstArrayView<FModuleRef> Modules, const TCHAR* InputName, const FNiagaraVariableBase& Parameter)
	{
		for (const FModuleRef& Module : Modules)
		{
			if (UEdGraphPin* OverridePin = GetOrCreateOverridePin(Test, Module, InputName))
			{
				FNiagaraStackGraphUtilities::SetLinkedParameterValueForFunctionInput(*OverridePin, Parameter, TSet<FNiagaraVariableBase>());
			}
		}
	}

	/** Gives each module's input a curve that runs from 1 to 3. */
	void SetCurveInputs(FAutomationTestBase& Test, TConstArrayView<FModuleRef> Modules, const TCHAR* InputName, bool bUseLUT)
	{
		for (const FModuleRef& Module : Modules)
		{
			if (UEdGraphPin* OverridePin = GetOrCreateOverridePin(Test, Module, InputName))
			{
				UNiagaraDataInterface* DataInterface = nullptr;
				FNiagaraStackGraphUtilities::SetDataInterfaceValueForFunctionInput(*OverridePin, UNiagaraDataInterfaceCurve::StaticClass(), OverridePin->PinName.ToString(), DataInterface);
				if (UNiagaraDataInterfaceCurve* CurveInterface = Cast<UNiagaraDataInterfaceCurve>(DataInterface); Test.TestNotNull(FString::Printf(TEXT("Curve for '%s'"), InputName), CurveInterface))
				{
					CurveInterface->Curve.AddKey(0.0f, 1.0f);
					CurveInterface->Curve.AddKey(1.0f, 3.0f);
					CurveInterface->bUseLUT = bUseLUT;
					CurveInterface->UpdateLUT();
				}
			}
		}
	}

	enum class EEmitterStack : uint8
	{
		EmitterUpdate,
		ParticleSpawn,
		ParticleUpdate,
	};

	/** The script of one stack, for each enabled standard emitter. */
	TArray<UNiagaraScript*> GetEmitterScripts(UNiagaraSystem& System, EEmitterStack Stack)
	{
		TArray<UNiagaraScript*> Scripts;
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			FVersionedNiagaraEmitterData* EmitterData = Handle.GetIsEnabled() && Handle.GetEmitterMode() != ENiagaraEmitterMode::Stateless ? Handle.GetEmitterData() : nullptr;
			if (EmitterData == nullptr)
			{
				continue;
			}
			switch (Stack)
			{
				case EEmitterStack::EmitterUpdate:	Scripts.Add(EmitterData->EmitterUpdateScriptProps.Script); break;
				case EEmitterStack::ParticleSpawn:	Scripts.Add(EmitterData->SpawnScriptProps.Script); break;
				default:							Scripts.Add(EmitterData->UpdateScriptProps.Script); break;
			}
		}
		return Scripts;
	}

	UNiagaraNodeOutput* FindOutputNode(FAutomationTestBase& Test, UNiagaraScript* Script)
	{
		UNiagaraGraph* Graph = Script ? GetGraph(Script->GetLatestSource()) : nullptr;
		UNiagaraNodeOutput* OutputNode = Graph ? Graph->FindEquivalentOutputNode(Script->GetUsage(), Script->GetUsageId()) : nullptr;
		Test.TestNotNull(TEXT("Stack to add a module to"), OutputNode);
		return OutputNode;
	}

	/** Adds the module at ModulePath to the end of each of the stacks. */
	void AddModules(FAutomationTestBase& Test, TConstArrayView<UNiagaraScript*> Scripts, const TCHAR* ModulePath)
	{
		UNiagaraScript* ModuleScript = LoadObject<UNiagaraScript>(nullptr, ModulePath);
		if (!Test.TestNotNull(FString::Printf(TEXT("Load %s"), ModulePath), ModuleScript))
		{
			return;
		}
		for (UNiagaraScript* Script : Scripts)
		{
			if (UNiagaraNodeOutput* OutputNode = FindOutputNode(Test, Script))
			{
				Test.TestNotNull(FString::Printf(TEXT("Add %s"), ModulePath), FNiagaraStackGraphUtilities::AddScriptModuleToStack(ModuleScript, *OutputNode));
			}
		}
	}

	/** Adds a Set Parameters module to the end of each of the stacks, which writes the parameter with the value it holds. */
	void AddSetParameters(FAutomationTestBase& Test, TConstArrayView<UNiagaraScript*> Scripts, const FNiagaraVariable& Parameter)
	{
		FString DefaultValue;
		if (!Test.TestTrue(TEXT("Parameter value has a pin form"), GetDefault<UEdGraphSchema_Niagara>()->TryGetPinDefaultValueFromNiagaraVariable(Parameter, DefaultValue)))
		{
			return;
		}
		for (UNiagaraScript* Script : Scripts)
		{
			if (UNiagaraNodeOutput* OutputNode = FindOutputNode(Test, Script))
			{
				Test.TestNotNull(FString::Printf(TEXT("Add Set Parameters for %s"), *Parameter.GetName().ToString()), FNiagaraStackGraphUtilities::AddParameterModuleToStack({ Parameter }, *OutputNode, INDEX_NONE, { DefaultValue }));
			}
		}
	}

	template<typename TValue>
	FNiagaraVariable MakeParameter(const FNiagaraTypeDefinition& Type, const TCHAR* Name, const TValue& Value)
	{
		FNiagaraVariable Parameter(Type, FName(Name));
		Parameter.SetValue(Value);
		return Parameter;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeStandardInputsTest, "Niagara.PlaybackType.StandardInputs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeStandardInputsTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	// In each case the particles burst 0.5 seconds in, so the total is that plus the longest lifetime the input can give.
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		const TArray<FModuleRef> RandomRange = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), RandomRangeFloatPath);
		SetInputs(*this, RandomRange, { FloatInput(TEXT("Minimum"), 1.0f), FloatInput(TEXT("Maximum"), 3.0f) });
		TestResolvesTo(*this, TEXT("Lifetime from a random range"), *System, ExpectOneShot(0.5f, 3.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// The fraction of a negative number is negative, so 2 less the fraction of a value from -1 to 1 can reach 3.
		const TArray<FModuleRef> Subtract = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), SubtractFloatPath);
		SetInputs(*this, Subtract, { FloatInput(TEXT("A"), 2.0f) });
		const TArray<FModuleRef> Frac = SetDynamicInputs(*this, Subtract, TEXT("B"), FracFloatPath);
		const TArray<FModuleRef> RandomRange = SetDynamicInputs(*this, Frac, TEXT("Float"), RandomRangeFloatPath);
		SetInputs(*this, RandomRange, { FloatInput(TEXT("Minimum"), -1.0f), FloatInput(TEXT("Maximum"), 1.0f) });
		TestResolvesTo(*this, TEXT("Lifetime from the fraction of a value that can be negative"), *System, ExpectOneShot(0.5f, 3.5f));

		SetInputs(*this, RandomRange, { FloatInput(TEXT("Minimum"), 0.0f) });
		TestResolvesTo(*this, TEXT("Lifetime from the fraction of a value that is never negative"), *System, ExpectOneShot(0.5f, 2.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		const TArray<FModuleRef> FloatFromInt = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), FloatFromIntPath);
		const TArray<FModuleRef> DivideInt = SetDynamicInputs(*this, FloatFromInt, TEXT("Int"), DivideIntPath);
		// Integers divide by truncating, so 7 over 2 is 3.
		SetInputs(*this, DivideInt, { IntInput(TEXT("A"), 7), IntInput(TEXT("B"), 2) });
		TestResolvesTo(*this, TEXT("Lifetime from an integer divide"), *System, ExpectOneShot(0.5f, 3.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// The truncation is toward zero, so -7 over 2 is -3 and the lifetime is 5 less that.
		const TArray<FModuleRef> Subtract = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), SubtractFloatPath);
		SetInputs(*this, Subtract, { FloatInput(TEXT("A"), 5.0f) });
		const TArray<FModuleRef> FloatFromInt = SetDynamicInputs(*this, Subtract, TEXT("B"), FloatFromIntPath);
		const TArray<FModuleRef> DivideInt = SetDynamicInputs(*this, FloatFromInt, TEXT("Int"), DivideIntPath);
		SetInputs(*this, DivideInt, { IntInput(TEXT("A"), -7), IntInput(TEXT("B"), 2) });
		TestResolvesTo(*this, TEXT("Lifetime from an integer divide of a negative value"), *System, ExpectOneShot(0.5f, 8.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// A remainder is only known to be less than what it is divided by, which is 4 here.
		const TArray<FModuleRef> FloatFromInt = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), FloatFromIntPath);
		const TArray<FModuleRef> ModuloInt = SetDynamicInputs(*this, FloatFromInt, TEXT("Int"), ModuloIntPath);
		SetInputs(*this, ModuloInt, { IntInput(TEXT("A"), 7), IntInput(TEXT("B"), 4) });
		TestResolvesTo(*this, TEXT("Lifetime from an integer remainder"), *System, ExpectOneShot(0.5f, 4.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// A float made into an integer can round either way, so 1.5 can become 2.
		const TArray<FModuleRef> FloatFromInt = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), FloatFromIntPath);
		const TArray<FModuleRef> IntFromFloat = SetDynamicInputs(*this, FloatFromInt, TEXT("Int"), IntFromFloatPath);
		SetInputs(*this, IntFromFloat, { FloatInput(TEXT("Float"), 1.5f) });
		TestResolvesTo(*this, TEXT("Lifetime from a float made into an integer"), *System, ExpectOneShot(0.5f, 2.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		const TArray<FModuleRef> FloatFromCurve = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), FloatFromCurvePath);
		const TArray<FModuleRef> RandomRange = SetDynamicInputs(*this, FloatFromCurve, TEXT("CurveIndex"), RandomRangeFloatPath);
		SetInputs(*this, RandomRange, { FloatInput(TEXT("Minimum"), 0.0f), FloatInput(TEXT("Maximum"), 1.0f) });
		SetCurveInputs(*this, FloatFromCurve, TEXT("FloatCurve"), true);
		TestResolvesTo(*this, TEXT("Lifetime from a curve read through its lookup table"), *System, ExpectOneShot(0.5f, 3.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// Without the lookup table a sample can be extrapolated past the keys.
		const TArray<FModuleRef> FloatFromCurve = SetDynamicInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), FloatFromCurvePath);
		SetCurveInputs(*this, FloatFromCurve, TEXT("FloatCurve"), false);
		TestResolvesTo(*this, TEXT("Lifetime from a curve read without its lookup table"), *System, ExpectOneShotWithoutTotal(0.5f, TEXT("particle lifetime")));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		LinkInputs(*this, FindModules(*System, InitializeParticleModulePath), TEXT("Lifetime"), FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), FName("User.Lifetime")));
		TestResolvesTo(*this, TEXT("Lifetime linked to a user parameter"), *System, ExpectOneShotWithoutTotal(0.5f, TEXT("User.Lifetime")));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		LinkInputs(*this, FindModules(*System, EmitterStateModulePath), TEXT("Loop Duration"), FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), FName("User.Duration")));
		TestResolvesTo(*this, TEXT("Emitter loop duration linked to a user parameter"), *System, ExpectOneShotWithoutTotal(TOptional<float>(), TEXT("Loop Duration")));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// The longest loop the range can give is 3 seconds, which outlasts the particles.
		const TArray<FModuleRef> RandomRange = SetDynamicInputs(*this, FindModules(*System, EmitterStateModulePath), TEXT("Loop Duration"), RandomRangeFloatPath);
		SetInputs(*this, RandomRange, { FloatInput(TEXT("Minimum"), 1.0f), FloatInput(TEXT("Maximum"), 3.0f) });
		TestResolvesTo(*this, TEXT("Emitter loop duration from a random range"), *System, ExpectOneShot(0.5f, 3.0f));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraPlaybackTypeStandardStacksTest, "Niagara.PlaybackType.StandardStacks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraPlaybackTypeStandardStacksTest::RunTest(const FString& Parameters)
{
	using namespace NiagaraSystemPlaybackTypeTests;

	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// A rate can spawn right up to the end of the emitter's loop of 1 second.
		AddModules(*this, GetEmitterScripts(*System, EEmitterStack::EmitterUpdate), SpawnRateModulePath);
		TestResolvesTo(*this, TEXT("Spawn Rate alongside the burst"), *System, ExpectOneShot(1.0f, 3.0f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		AddSetParameters(*this, GetEmitterScripts(*System, EEmitterStack::ParticleSpawn), MakeParameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Lifetime"), 4.0f));
		TestResolvesTo(*this, TEXT("A second module that sets a longer lifetime"), *System, ExpectOneShot(0.5f, 4.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		// A module of the project's own that kills particles is taken to do so on their lifetime.
		for (const FModuleRef& Module : FindModules(*System, ParticleStateModulePath))
		{
			Module.Node->SetEnabledState(ENodeEnabledState::Disabled, true);
		}
		AddSetParameters(*this, GetEmitterScripts(*System, EEmitterStack::ParticleUpdate), MakeParameter(FNiagaraTypeDefinition::GetBoolDef(), TEXT("DataInstance.Alive"), FNiagaraBool(true)));
		TestResolvesTo(*this, TEXT("Particles killed by a module other than Particle State"), *System, ExpectOneShot(0.5f, 2.5f));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		const int32 ActiveState = 0;
		AddSetParameters(*this, GetEmitterScripts(*System, EEmitterStack::EmitterUpdate), MakeParameter(FNiagaraTypeDefinition(FNiagaraTypeDefinition::GetExecutionStateEnum()), TEXT("Emitter.ExecutionState"), ActiveState));
		TestResolvesTo(*this, TEXT("A module that writes the emitter execution state"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Undefined, ENiagaraPlaybackTypeReasonCode::CustomExecutionStateWriter));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		AddModules(*this, GetEmitterScripts(*System, EEmitterStack::EmitterUpdate), EmitterStateModulePath);
		TestResolvesTo(*this, TEXT("Two Emitter State modules"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Undefined, ENiagaraPlaybackTypeReasonCode::MultipleStateModules));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		SetInputs(*this, *System, SystemStateModulePath, { EnumInput(TEXT("Loop Behavior"), TEXT("Infinite")) });
		SetInputs(*this, *System, EmitterStateModulePath, { EnumInput(TEXT("Loop Behavior"), TEXT("Infinite")) });
		TestResolvesTo(*this, TEXT("Endless emitters in an endless system"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Continuous, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop));

		// The module ends the system once it has had no particles for a while, which depends on how the emitters spawn.
		AddModules(*this, { System->GetSystemUpdateScript() }, CompleteIfUnusedModulePath);
		TestResolvesTo(*this, TEXT("Endless emitters in a system that completes when unused"), *System, ExpectNotOneShot(ENiagaraSystemPlaybackType::Undefined, ENiagaraPlaybackTypeReasonCode::SystemCompletesWhenUnused));
	}
	if (UNiagaraSystem* System = MakeStandardSystem(*this))
	{
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData())
			{
				EmitterData->SimTarget = ENiagaraSimTarget::GPUComputeSim;
			}
		}
		TestResolvesTo(*this, TEXT("Emitters that run on the GPU"), *System, ExpectOneShot(0.5f, 2.5f));
	}
	return !HasAnyErrors();
}

#endif
