// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "CascadeToNiagaraConverterV2.h"
#include "Conversion/CascadeNiagaraScriptInputs.h"
#include "Tests/CascadeConvMaterialTestUtils.h"
#include "Tools/CascadeConvConversionReport.h"

#include "Distributions/DistributionFloatConstant.h"
#include "Distributions/DistributionVectorConstant.h"
#include "Distributions/DistributionVectorConstantCurve.h"
#include "Distributions/DistributionVectorUniform.h"
#include "Misc/AutomationTest.h"
#include "NiagaraComponent.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraDataInterfaceVector2DCurve.h"
#include "NiagaraDataInterfaceVector4Curve.h"
#include "NiagaraDataInterfaceVectorCurve.h"
#include "NiagaraSimCache.h"
#include "NiagaraSimCacheFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Particles/Lifetime/ParticleModuleLifetime.h"
#include "Particles/Location/ParticleModuleLocation.h"
#include "Particles/ParticleLODLevel.h"
#include "Particles/ParticleSpriteEmitter.h"
#include "Particles/ParticleSystem.h"
#include "Particles/Size/ParticleModuleSize.h"
#include "Particles/Size/ParticleModuleSizeMultiplyLife.h"
#include "Particles/Spawn/ParticleModuleSpawn.h"
#include "PreviewScene.h"
#include "UObject/Package.h"

namespace CascadeConvDistributionTestsPrivate
{
	UDistributionFloatConstant* MakeConstant(UObject* Outer, float Value)
	{
		UDistributionFloatConstant* Distribution = NewObject<UDistributionFloatConstant>(Outer);
		Distribution->Constant = Value;
		return Distribution;
	}

	// A curve input's lookup table must cover its keys as soon as it is created, not only after a copy or load rebuilds it.
	void TestCurveRange(FAutomationTestBase& Test, const TCHAR* Name, const UNiagaraDataInterfaceCurveBase* Curve)
	{
		if (!Test.TestNotNull(FString::Printf(TEXT("%s curve created"), Name), Curve))
		{
			return;
		}
		Test.TestEqual(FString::Printf(TEXT("%s lookup table starts at the first key"), Name), Curve->GetMinTime(), 0.25f);
		Test.TestEqual(FString::Printf(TEXT("%s lookup table ends at the last key"), Name), Curve->GetMaxTime(), 0.75f);
		Test.TestEqual(FString::Printf(TEXT("%s lookup table inverse range"), Name), Curve->GetInvTimeRange(), 2.0f);
	}

	// A one-emitter system whose Initial Location samples StartLocation, so particle positions show the sampled values.
	UParticleSystem* MakeLocationSystem(const FString& Folder, UDistributionVectorUniform*& OutStartLocation)
	{
		UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("Source"))), TEXT("Source"), RF_Public | RF_Standalone);
		UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
		Emitter->SetEmitterName(TEXT("Points"));
		Emitter->CreateLODLevel(0);
		UParticleLODLevel* Lod = Emitter->GetLODLevel(0);
		Lod->SpawnModule->Rate.Distribution = MakeConstant(Lod->SpawnModule, 300.0f);
		UParticleModuleLifetime* Lifetime = NewObject<UParticleModuleLifetime>(Source);
		Lifetime->Lifetime.Distribution = MakeConstant(Lifetime, 5.0f);
		UParticleModuleLocation* Location = NewObject<UParticleModuleLocation>(Source);
		OutStartLocation = NewObject<UDistributionVectorUniform>(Location);
		Location->StartLocation.Distribution = OutStartLocation;
		Lod->Modules.Append({ Lifetime, Location });
		Source->Emitters.Add(Emitter);
		return Source;
	}

	TArray<FVector> SimulatePositions(UNiagaraSystem* System)
	{
		System->RequestCompile(false);
		System->WaitForCompilationComplete(true);

		FPreviewScene PreviewScene(FPreviewScene::ConstructionValues().ForceUseMovementComponentInNonGameWorld(true));
		UNiagaraComponent* Component = NewObject<UNiagaraComponent>();
		Component->SetAllowScalability(false);
		Component->SetAsset(System);
		Component->SetForceSolo(true);
		PreviewScene.AddComponent(Component, FTransform::Identity);
		Component->Activate(true);
		Component->SetComponentTickEnabled(false);
		TArray<FVector> Positions;
		for (int32 Frame = 0; Frame < 30; ++Frame)
		{
			// Reads append, so keep only the last frame.
			Positions.Reset();
			UNiagaraSimCache* CapturedCache = nullptr;
			UNiagaraSimCache* SimCache = NewObject<UNiagaraSimCache>(GetTransientPackage());
			if (UNiagaraSimCacheFunctionLibrary::CaptureNiagaraSimCacheImmediate(SimCache, FNiagaraSimCacheCreateParameters(), Component, CapturedCache, true, 1.0f / 30.0f) && CapturedCache != nullptr)
			{
				CapturedCache->ReadPositionAttribute(Positions, TEXT("Position"), TEXT("Points"));
			}
		}
		Component->DestroyComponent();
		return Positions;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvVectorUniformMirrorTest, "CascadeConvV2.Distributions.VectorUniformMirrorFlags",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvVectorUniformMirrorTest::RunTest(const FString& Parameters)
{
	using namespace CascadeConvDistributionTestsPrivate;

	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UDistributionVectorUniform* StartLocation = nullptr;
	UParticleSystem* Source = MakeLocationSystem(Folder, StartLocation);
	// Min is never read on mirrored axes: X samples [-50, 50] and Y is always 40.
	StartLocation->Min = FVector(30.0, 0.0, 0.0);
	StartLocation->Max = FVector(50.0, 40.0, 20.0);
	StartLocation->MirrorFlags[0] = EDVMF_Mirror;
	StartLocation->MirrorFlags[1] = EDVMF_Same;
	StartLocation->MirrorFlags[2] = EDVMF_Different;

	FCascadeConvConversionReport Report;
	UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_Mirror"), &Report, FCascadeConvOptions());
	if (!TestNotNull(TEXT("System created"), Converted))
	{
		CascadeConvMaterialTests::CleanupAssets(Folder);
		return false;
	}

	const TArray<FVector> Positions = SimulatePositions(Converted);
	TestTrue(FString::Printf(TEXT("Particles spawned (%d)"), Positions.Num()), Positions.Num() > 100);
	int32 NegativeX = 0;
	int32 PositiveX = 0;
	for (const FVector& Position : Positions)
	{
		TestTrue(FString::Printf(TEXT("Particle at %s: X in [-50, 50]"), *Position.ToString()), Position.X >= -50.01 && Position.X <= 50.01);
		TestTrue(FString::Printf(TEXT("Particle at %s: Y is 40"), *Position.ToString()), FMath::IsNearlyEqual(Position.Y, 40.0, 0.01));
		TestTrue(FString::Printf(TEXT("Particle at %s: Z in [0, 20]"), *Position.ToString()), Position.Z >= -0.01 && Position.Z <= 20.01);
		NegativeX += Position.X < 0.0 ? 1 : 0;
		PositiveX += Position.X > 0.0 ? 1 : 0;
	}
	TestTrue(FString::Printf(TEXT("Mirrored X reaches negative values (%d of %d)"), NegativeX, Positions.Num()), NegativeX > Positions.Num() / 4);
	TestTrue(FString::Printf(TEXT("Mirrored X reaches positive values (%d of %d)"), PositiveX, Positions.Num()), PositiveX > Positions.Num() / 4);

	CascadeConvMaterialTests::CleanupAssets(Folder);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvVectorUniformMirrorEqualEndpointsTest, "CascadeConvV2.Distributions.VectorUniformMirrorEqualEndpoints",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvVectorUniformMirrorEqualEndpointsTest::RunTest(const FString& Parameters)
{
	using namespace CascadeConvDistributionTestsPrivate;

	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UDistributionVectorUniform* StartLocation = nullptr;
	UParticleSystem* Source = MakeLocationSystem(Folder, StartLocation);
	// Equal raw endpoints bake as a constant read from the mirrored Min, so X is always -40 rather than a range.
	StartLocation->Min = FVector(40.0, 10.0, 5.0);
	StartLocation->Max = StartLocation->Min;
	StartLocation->MirrorFlags[0] = EDVMF_Mirror;

	FCascadeConvConversionReport Report;
	UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_MirrorEqual"), &Report, FCascadeConvOptions());
	if (!TestNotNull(TEXT("System created"), Converted))
	{
		CascadeConvMaterialTests::CleanupAssets(Folder);
		return false;
	}

	const TArray<FVector> Positions = SimulatePositions(Converted);
	TestTrue(FString::Printf(TEXT("Particles spawned (%d)"), Positions.Num()), Positions.Num() > 100);
	const FVector Expected(-40.0, 10.0, 5.0);
	for (const FVector& Position : Positions)
	{
		TestTrue(FString::Printf(TEXT("Particle at %s, expected %s"), *Position.ToString(), *Expected.ToString()), Position.Equals(Expected, 0.01));
	}

	CascadeConvMaterialTests::CleanupAssets(Folder);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvVectorUniformExtremesTest, "CascadeConvV2.Distributions.VectorUniformUseExtremes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvVectorUniformExtremesTest::RunTest(const FString& Parameters)
{
	using namespace CascadeConvDistributionTestsPrivate;

	for (const bool bLockAxes : { false, true })
	{
		const TCHAR* CaseName = bLockAxes ? TEXT("Locked XYZ") : TEXT("Unlocked");
		const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UDistributionVectorUniform* StartLocation = nullptr;
		UParticleSystem* Source = MakeLocationSystem(Folder, StartLocation);
		StartLocation->Min = FVector(-30.0, -20.0, -10.0);
		StartLocation->Max = FVector(30.0, 20.0, 10.0);
		StartLocation->bUseExtremes = true;
		StartLocation->LockedAxes = bLockAxes ? EDVLF_XYZ : EDVLF_None;
		const FVector Min = bLockAxes ? FVector(-30.0) : StartLocation->Min;
		const FVector Max = bLockAxes ? FVector(30.0) : StartLocation->Max;

		FCascadeConvConversionReport Report;
		UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_Extremes"), &Report, FCascadeConvOptions());
		if (!TestNotNull(FString::Printf(TEXT("%s: system created"), CaseName), Converted))
		{
			CascadeConvMaterialTests::CleanupAssets(Folder);
			continue;
		}

		// Cascade takes every axis from Min or every axis from Max, never a mix and nothing in between.
		const TArray<FVector> Positions = SimulatePositions(Converted);
		TestTrue(FString::Printf(TEXT("%s: particles spawned (%d)"), CaseName, Positions.Num()), Positions.Num() > 100);
		int32 AtMax = 0;
		for (const FVector& Position : Positions)
		{
			const bool bAtMin = Position.Equals(Min, 0.01);
			const bool bAtMax = Position.Equals(Max, 0.01);
			TestTrue(FString::Printf(TEXT("%s: particle at %s is at Min %s or Max %s"), CaseName, *Position.ToString(), *Min.ToString(), *Max.ToString()), bAtMin || bAtMax);
			AtMax += bAtMax ? 1 : 0;
		}
		TestTrue(FString::Printf(TEXT("%s: both extremes are picked (%d of %d at Max)"), CaseName, AtMax, Positions.Num()), AtMax > Positions.Num() / 4 && AtMax < Positions.Num() * 3 / 4);

		CascadeConvMaterialTests::CleanupAssets(Folder);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvFixedBoundsTest, "CascadeConvV2.System.FixedRelativeBoundingBox",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvFixedBoundsTest::RunTest(const FString& Parameters)
{
	using namespace CascadeConvDistributionTestsPrivate;

	for (const bool bFixed : { true, false })
	{
		const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UDistributionVectorUniform* StartLocation = nullptr;
		UParticleSystem* Source = MakeLocationSystem(Folder, StartLocation);
		const FBox Box(FVector(-150.0, -120.0, -10.0), FVector(150.0, 120.0, 300.0));
		Source->bUseFixedRelativeBoundingBox = bFixed;
		Source->FixedRelativeBoundingBox = Box;

		FCascadeConvConversionReport Report;
		UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_Bounds"), &Report, FCascadeConvOptions());
		if (TestNotNull(TEXT("System created"), Converted))
		{
			TestEqual(FString::Printf(TEXT("Fixed bounds enabled matches Cascade (%d)"), bFixed), static_cast<bool>(Converted->bFixedBounds), bFixed);
			if (bFixed)
			{
				TestTrue(FString::Printf(TEXT("Fixed bounds %s match Cascade's %s"), *Converted->GetFixedBounds().ToString(), *Box.ToString()), Converted->GetFixedBounds().Equals(Box, 0.01));
			}
		}
		CascadeConvMaterialTests::CleanupAssets(Folder);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvCurveStoredTangentsTest, "CascadeConvV2.Distributions.CurveKeepsCascadeTangents",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvCurveStoredTangentsTest::RunTest(const FString& Parameters)
{
	using namespace CascadeConvDistributionTestsPrivate;

	const FString Folder = TEXT("/Game/__CascadeConvMaterialTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UParticleSystem* Source = NewObject<UParticleSystem>(CreatePackage(*(Folder / TEXT("Source"))), TEXT("Source"), RF_Public | RF_Standalone);
	UParticleSpriteEmitter* Emitter = NewObject<UParticleSpriteEmitter>(Source);
	Emitter->SetEmitterName(TEXT("Smoke"));
	Emitter->CreateLODLevel(0);
	UParticleLODLevel* Lod = Emitter->GetLODLevel(0);
	Lod->SpawnModule->Rate.Distribution = MakeConstant(Lod->SpawnModule, 60.0f);
	UParticleModuleLifetime* Lifetime = NewObject<UParticleModuleLifetime>(Source);
	Lifetime->Lifetime.Distribution = MakeConstant(Lifetime, 1.0f);
	UParticleModuleSize* Size = NewObject<UParticleModuleSize>(Source);
	UDistributionVectorConstant* StartSize = NewObject<UDistributionVectorConstant>(Size);
	StartSize->Constant = FVector(10.0);
	Size->StartSize.Distribution = StartSize;

	// Unevenly spaced auto-clamped keys, as the Cascade curve editor makes them; their stored tangents are what Cascade evaluates.
	UParticleModuleSizeMultiplyLife* SizeByLife = NewObject<UParticleModuleSizeMultiplyLife>(Source);
	UDistributionVectorConstantCurve* LifeCurve = NewObject<UDistributionVectorConstantCurve>(SizeByLife);
	for (const TPair<float, double>& Key : { TPair<float, double>(0.0f, 1.0), TPair<float, double>(0.15f, 3.0), TPair<float, double>(1.0f, 0.5) })
	{
		const int32 Index = LifeCurve->ConstantCurve.AddPoint(Key.Key, FVector(Key.Value));
		LifeCurve->ConstantCurve.Points[Index].InterpMode = CIM_CurveAutoClamped;
	}
	LifeCurve->ConstantCurve.AutoSetTangents();
	SizeByLife->LifeMultiplier.Distribution = LifeCurve;
	Lod->Modules.Append({ Lifetime, Size, SizeByLife });
	Source->Emitters.Add(Emitter);

	FCascadeConvConversionReport Report;
	UNiagaraSystem* Converted = FCascadeToNiagaraConverterV2::ConvertSystem(Source, TEXT("_Tangents"), &Report, FCascadeConvOptions());
	if (!TestNotNull(TEXT("System created"), Converted))
	{
		CascadeConvMaterialTests::CleanupAssets(Folder);
		return false;
	}
	Converted->RequestCompile(false);
	Converted->WaitForCompilationComplete(true);

	FPreviewScene PreviewScene(FPreviewScene::ConstructionValues().ForceUseMovementComponentInNonGameWorld(true));
	UNiagaraComponent* Component = NewObject<UNiagaraComponent>();
	Component->SetAllowScalability(false);
	Component->SetAsset(Converted);
	Component->SetForceSolo(true);
	PreviewScene.AddComponent(Component, FTransform::Identity);
	Component->Activate(true);
	Component->SetComponentTickEnabled(false);
	TArray<FVector2D> Sizes;
	TArray<float> Ages;
	for (int32 Frame = 0; Frame < 45; ++Frame)
	{
		Sizes.Reset();
		Ages.Reset();
		UNiagaraSimCache* CapturedCache = nullptr;
		UNiagaraSimCache* SimCache = NewObject<UNiagaraSimCache>(GetTransientPackage());
		if (UNiagaraSimCacheFunctionLibrary::CaptureNiagaraSimCacheImmediate(SimCache, FNiagaraSimCacheCreateParameters(), Component, CapturedCache, true, 1.0f / 30.0f) && CapturedCache != nullptr)
		{
			CapturedCache->ReadVector2Attribute(Sizes, TEXT("SpriteSize"), TEXT("Smoke"));
			CapturedCache->ReadFloatAttribute(Ages, TEXT("NormalizedAge"), TEXT("Smoke"));
		}
	}
	PreviewScene.RemoveComponent(Component);
	Component->DestroyComponent();

	TestTrue(FString::Printf(TEXT("Smoke has particles (%d)"), Sizes.Num()), Sizes.Num() > 10 && Sizes.Num() == Ages.Num());
	double MaxError = 0.0;
	for (int32 Index = 0; Index < FMath::Min(Sizes.Num(), Ages.Num()); ++Index)
	{
		const double Expected = 10.0 * LifeCurve->ConstantCurve.Eval(Ages[Index], FVector::ZeroVector).X;
		MaxError = FMath::Max(MaxError, FMath::Abs(Sizes[Index].X - Expected));
		TestTrue(FString::Printf(TEXT("Size %f at age %f matches Cascade's %f"), Sizes[Index].X, Ages[Index], Expected), FMath::IsNearlyEqual(Sizes[Index].X, Expected, 0.15));
	}
	AddInfo(FString::Printf(TEXT("Largest size error %f"), MaxError));

	CascadeConvMaterialTests::CleanupAssets(Folder);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCascadeConvCurveInputLookupTableTest, "CascadeConvV2.Distributions.CurveInputsBuildLookupTables",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCascadeConvCurveInputLookupTableTest::RunTest(const FString& Parameters)
{
	using namespace CascadeConvDistributionTestsPrivate;

	const TArray<FCascadeConvRichCurveKey> Ramp = { FRichCurveKey(0.25f, 0.0f), FRichCurveKey(0.75f, 1.0f) };
	TestCurveRange(*this, TEXT("Float"), CascadeConv::CreateFloatCurveDI(Ramp));
	TestCurveRange(*this, TEXT("Vector2D"), CascadeConv::CreateVec2CurveDI(Ramp, Ramp));
	TestCurveRange(*this, TEXT("Vector"), CascadeConv::CreateVec3CurveDI(Ramp, Ramp, Ramp));
	TestCurveRange(*this, TEXT("Vector4"), CascadeConv::CreateVec4CurveDI(Ramp, Ramp, Ramp, Ramp));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
