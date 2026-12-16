// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AmbientLightingVolumeRendering.h"
#include "AmbientLightingVolumeSceneProxy.h"
#include "Components/AmbientLightingVolumeComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/AmbientLightingVolume.h"
#include "Engine/SkyLight.h"
#include "Engine/SphereReflectionCapture.h"
#include "Engine/TextureCube.h"
#include "Engine/World.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/DefinePrivateMemberPtr.h"
#include "Misc/ScopedCVar.h"
#include "Misc/ScopeExit.h"
#include "Misc/Timespan.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "SceneData.h"
#include "SceneProxies/ReflectionCaptureProxy.h"
#include "ScenePrivate.h"
#include "SceneSystemTestUtils.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_EDITOR
#include "TextureCompiler.h"
#endif

#define UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT "System.Renderer.AmbientLightingVolume"

// CaptureRecord's type is private, so UE_DEFINE_PRIVATE_MEMBER_PTR cannot name it: a friend defined by an explicit instantiation returns the member pointer.
namespace AmbientLightingVolumeTests::Private
{
	struct FCaptureRecordTag {};
	auto GetCaptureRecordMember(FCaptureRecordTag);

	template <auto Member>
	struct TCaptureRecordAccess
	{
		friend auto GetCaptureRecordMember(FCaptureRecordTag)
		{
			return Member;
		}
	};
}
template struct AmbientLightingVolumeTests::Private::TCaptureRecordAccess<&UAmbientLightingVolumeComponent::CaptureRecord>;

namespace AmbientLightingVolumeTests
{

using namespace UE::Renderer::Tests;

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI;

const auto& GetCaptureRecord(const UAmbientLightingVolumeComponent& Volume)
{
	return Volume.*Private::GetCaptureRecordMember(Private::FCaptureRecordTag());
}

FAmbientLightingVolumeCaptureId GetCaptureId(const UAmbientLightingVolumeComponent& Volume)
{
	return GetCaptureRecord(Volume).Id;
}

UAmbientLightingVolumeComponent* SpawnVolume(const FSceneSystemTestWorld& World, const FVector& Location = FVector::ZeroVector, const FRotator& Rotation = FRotator::ZeroRotator)
{
	AAmbientLightingVolume* Actor = World.GetWorld()->SpawnActor<AAmbientLightingVolume>(Location, Rotation);
	return Actor ? Actor->GetComponent() : nullptr;
}

/** A volume whose proxy is built from Configure's settings: they are applied before the end of the spawn frame recreates the render state. */
UAmbientLightingVolumeComponent* SpawnVolume(const FSceneSystemTestWorld& World, const FVector& Location, TFunctionRef<void(UAmbientLightingVolumeComponent&)> Configure)
{
	UAmbientLightingVolumeComponent* Volume = SpawnVolume(World, Location);
	if (Volume)
	{
		Configure(*Volume);
		Volume->MarkRenderStateDirty();
	}
	return Volume;
}

UTextureCube* LoadCubemap(const TCHAR* Path)
{
	UTextureCube* Cubemap = LoadObject<UTextureCube>(nullptr, Path);
#if WITH_EDITOR
	if (Cubemap)
	{
		FTextureCompilingManager::Get().FinishCompilation({ Cubemap });
	}
#endif
	return Cubemap;
}

UTextureCube* LoadGrayCubemap()
{
	return LoadCubemap(TEXT("/Engine/EngineResources/GrayTextureCube.GrayTextureCube"));
}

/** A built transient copy of an engine cubemap, which a test can let the garbage collector take. */
TStrongObjectPtr<UTextureCube> CopyCubemap(const TCHAR* Path)
{
	UTextureCube* Source = LoadCubemap(Path);
	TStrongObjectPtr<UTextureCube> Copy(Source ? DuplicateObject<UTextureCube>(Source, GetTransientPackage()) : nullptr);
	if (!Copy.IsValid())
	{
		return Copy;
	}
	// DuplicateObject copies the asset's RF_Standalone, which would keep the copy alive through GC.
	Copy->ClearFlags(RF_Standalone);
#if WITH_EDITOR
	FTextureCompilingManager::Get().FinishCompilation({ Copy.Get() });
#endif
	return Copy;
}

/** Skips without rendering, and fails when the project compiles ambient lighting volumes out. Pins the cvars that gate registration to their defaults. */
class FVolumeTestScope
{
public:
	explicit FVolumeTestScope(FAutomationTestBase& Test)
		: bCanRun(CanRunSceneSystemTests(Test))
	{
		if (!bCanRun)
		{
			return;
		}
		bCanRun = Test.TestTrue(TEXT("The project supports ambient lighting volumes (r.SupportAmbientLightingVolumes)"), ProjectSupportsAmbientLightingVolumes(GMaxRHIShaderPlatform));
		if (bCanRun)
		{
			AllowSkylightTint = MakeUnique<FScopedCVar<int32>>(TEXT("r.AmbientLightingVolume.AllowSkylightTint"), 1);
			AllowSceneCapture = MakeUnique<FScopedCVar<int32>>(TEXT("r.AmbientLightingVolume.AllowSceneCapture"), 1);
		}
	}

	bool CanRun() const
	{
		return bCanRun;
	}

private:
	bool bCanRun = false;
	TUniquePtr<FScopedCVar<int32>> AllowSkylightTint;
	TUniquePtr<FScopedCVar<int32>> AllowSceneCapture;
};

} // namespace AmbientLightingVolumeTests

namespace AmbientLightingVolumeTests
{

/** A movable sky light at the origin whose cubemap is captured before returning. */
USkyLightComponent* SpawnCapturedSkyLight(FSceneSystemTestWorld& World, ESkyLightSourceType SourceType, UTextureCube* Cubemap = nullptr)
{
	ASkyLight* SkyLightActor = World.GetWorld()->SpawnActor<ASkyLight>();
	USkyLightComponent* SkyLight = SkyLightActor ? SkyLightActor->GetLightComponent() : nullptr;
	if (!SkyLight)
	{
		return nullptr;
	}
	SkyLight->SetMobility(EComponentMobility::Movable);
	SkyLight->SourceType = SourceType;
	SkyLight->Cubemap = Cubemap;
	SkyLight->CubemapResolution = 32;
	SkyLight->MarkRenderStateDirty();
	World.UpdateScene();
	World.FinishCompilation();
	USkyLightComponent::UpdateSkyCaptureContents(World.GetWorld());
	World.UpdateScene();
	return SkyLight;
}

/** A floor, a few cubes, a dim sun and a movable sky light from a specified cubemap: the volumes tint the sky lighting, which dominates. */
void BuildStage(FAutomationTestBase& Test, FSceneSystemTestWorld& World)
{
	World.SpawnFloor(200000.0);
	for (int32 Index = 0; Index < 4; ++Index)
	{
		World.SpawnCube(FVector(1500.0 + 1500.0 * double(Index), (Index % 2) != 0 ? 900.0 : -900.0, 300.0), 600.0);
	}
	World.SpawnDirectionalLight(FRotator(-35.0, 150.0, 0.0), 1.0f);

	UTextureCube* Cubemap = LoadGrayCubemap();
	Test.TestTrue(TEXT("The sky light spawns with its cubemap"), Cubemap && SpawnCapturedSkyLight(World, SLS_SpecifiedCubemap, Cubemap));
}

FFrameCaptureSettings MakeCaptureSettings()
{
	FFrameCaptureSettings Settings;
	Settings.ViewLocation = FVector(-500.0, 0.0, 1500.0);
	Settings.ViewRotation = FRotator(-25.0, 0.0, 0.0);
	Settings.HorizontalFOV = 70.0f;
	Settings.Exposure = 1.0f;
	return Settings;
}

/** Mean of a channel over the frame, in 8-bit levels. */
float GetMeanChannel(const FCapturedFrame& Frame, int32 Channel)
{
	uint64 Sum = 0;
	for (const FColor& Pixel : Frame.Pixels)
	{
		Sum += Channel == 0 ? Pixel.R : Channel == 1 ? Pixel.G : Pixel.B;
	}
	return Frame.Pixels.IsEmpty() ? 0.0f : float(double(Sum) / double(Frame.Pixels.Num()));
}

/** Mean color, in 8-bit levels, of the 5x5 pixels where the camera of MakeCaptureSettings sees WorldPoint. */
FLinearColor ReadFrameAt(const FCapturedFrame& Frame, const FVector& WorldPoint)
{
	if (Frame.Pixels.IsEmpty())
	{
		return FLinearColor::Transparent;
	}
	const FFrameCaptureSettings Settings = MakeCaptureSettings();
	const FVector Local = Settings.ViewRotation.UnrotateVector(WorldPoint - Settings.ViewLocation);
	const double TanHalfFOV = FMath::Tan(FMath::DegreesToRadians(double(Settings.HorizontalFOV) * 0.5));
	const int32 CenterX = FMath::FloorToInt32((0.5 + 0.5 * Local.Y / (Local.X * TanHalfFOV)) * Frame.Size.X);
	const int32 CenterY = FMath::FloorToInt32((0.5 - 0.5 * Local.Z / (Local.X * TanHalfFOV) * Frame.Size.X / Frame.Size.Y) * Frame.Size.Y);
	FLinearColor Sum = FLinearColor::Transparent;
	int32 NumPixels = 0;
	for (int32 Y = FMath::Max(CenterY - 2, 0); Y <= FMath::Min(CenterY + 2, Frame.Size.Y - 1); ++Y)
	{
		for (int32 X = FMath::Max(CenterX - 2, 0); X <= FMath::Min(CenterX + 2, Frame.Size.X - 1); ++X)
		{
			const FColor& Pixel = Frame.Pixels[Y * Frame.Size.X + X];
			Sum += FLinearColor(Pixel.R, Pixel.G, Pixel.B, 0.0f);
			++NumPixels;
		}
	}
	return NumPixels > 0 ? Sum / float(NumPixels) : FLinearColor::Transparent;
}

/** Fails unless Expected holds for the frame's and the control's colors where the camera sees WorldPoint. Every sampled floor point is lit: black fails, so ratio checks cannot pass on it. */
void ExpectAt(FAutomationTestBase& Test, const TCHAR* What, const FCapturedFrame& Control, const FCapturedFrame& Frame, const FVector& WorldPoint,
	TFunctionRef<bool(const FLinearColor& ControlColor, const FLinearColor& FrameColor)> Expected)
{
	const FLinearColor ControlColor = ReadFrameAt(Control, WorldPoint);
	const FLinearColor FrameColor = ReadFrameAt(Frame, WorldPoint);
	const bool bLit = FrameColor.GetMax() > 0.0f && ControlColor.GetMax() > 0.0f;
	Test.TestTrue(FString::Printf(TEXT("%s (frame %s, control %s)"), What, *FrameColor.ToString(), *ControlColor.ToString()), bLit && Expected(ControlColor, FrameColor));
}

bool IsUnchanged(const FLinearColor& ControlColor, const FLinearColor& FrameColor)
{
	constexpr float MaxLevels = 1.5f;
	return FMath::Abs(FrameColor.R - ControlColor.R) <= MaxLevels && FMath::Abs(FrameColor.G - ControlColor.G) <= MaxLevels && FMath::Abs(FrameColor.B - ControlColor.B) <= MaxLevels;
}

/** Floor points the capture camera sees: inside the warm volume, beyond every volume, and beside it. */
const FVector WarmVolumeFloor(3000.0, 0.0, 0.0);
const FVector FarFloor(9000.0, 0.0, 0.0);
const FVector LeftFloor(5500.0, -2600.0, 0.0);

} // namespace AmbientLightingVolumeTests

namespace AmbientLightingVolumeTests
{

struct FCaptureConfiguration
{
	const TCHAR* Name;
	/** Spawns the configuration's volumes and returns the first; null for the control, which has none. */
	TFunction<UAmbientLightingVolumeComponent*(FSceneSystemTestWorld&)> Spawn;
	/** Changes the first volume after the renderer has it, so the update paths are captured too. */
	TFunction<void(UAmbientLightingVolumeComponent&)> UpdateAfterAdd;
	/** Runs the capture ticks the first volume needs before its capture is final. */
	TFunction<void(FAutomationTestBase&, FSceneSystemTestWorld&, UAmbientLightingVolumeComponent&)> Settle;
	/** Checks the frame against the control's frame where the configuration shows its feature. */
	TFunction<void(FAutomationTestBase&, const FCapturedFrame& Control, const FCapturedFrame& Frame)> Expect;
};

/** Each call builds its own world. */
FCapturedFrame CaptureConfiguration(FAutomationTestBase& Test, const FCaptureConfiguration& Configuration, const FFrameCaptureSettings& Settings)
{
	FSceneSystemTestWorld World(Test);
	if (!World.IsValid())
	{
		return FCapturedFrame();
	}
	BuildStage(Test, World);
	if (Configuration.Spawn)
	{
		UAmbientLightingVolumeComponent* Volume = Configuration.Spawn(World);
		if (!Test.TestNotNull(TEXT("The volume actor spawns"), Volume))
		{
			return FCapturedFrame();
		}
		if (Configuration.UpdateAfterAdd)
		{
			World.UpdateScene();
			Configuration.UpdateAfterAdd(*Volume);
		}
		if (Configuration.Settle)
		{
			Configuration.Settle(Test, World, *Volume);
		}
	}

	FSceneFrameCapture Capture(World, Settings);
	Capture.PinCVar(TEXT("r.AmbientLightingVolume"), 1);
	return Capture.Capture();
}

/** A box ahead of the camera covering part of the floor, tinting it warm. */
UAmbientLightingVolumeComponent* SpawnWarmVolume(FSceneSystemTestWorld& World)
{
	UAmbientLightingVolumeComponent* Volume = SpawnVolume(World, FVector(3000.0, 0.0, 0.0));
	if (Volume)
	{
		Volume->SetWorldScale3D(FVector(1500.0, 1500.0, 1000.0));
		Volume->SetDiffuseTint(FLinearColor(1.0f, 0.45f, 0.2f));
		Volume->SetSpecularTint(FLinearColor(1.0f, 0.45f, 0.2f));
		Volume->SetSoftTransitionDistance(300.0f);
	}
	return Volume;
}

/**
 * Captures each configuration twice, in independent worlds, for the noise floor. Each must differ from the control (the first configuration)
 * and, after the second, from the second. With -FrameCaptureReference, take A is also compared with the reference's.
 */
void CaptureConfigurations(FAutomationTestBase& Test, const TCHAR* System, TConstArrayView<FCaptureConfiguration> Configurations, const FFrameCaptureSettings& Settings)
{
	FFrameCaptureSession Session(Test, System);
	TArray<FCapturedFrame> FirstTakes;
	for (const FCaptureConfiguration& Configuration : Configurations)
	{
		// The second take is independent of the first, as a capture in a later session is.
		FirstTakes.Add(CaptureConfiguration(Test, Configuration, Settings));
		const FCapturedFrame SecondTake = CaptureConfiguration(Test, Configuration, Settings);
		Session.Save(Configuration.Name, TEXT("A"), FirstTakes.Last());
		Session.Save(Configuration.Name, TEXT("B"), SecondTake);
		FFrameDifference Noise;
		if (CompareFrames(Test, FirstTakes.Last(), SecondTake, Noise))
		{
			Session.AddNoiseSample(Configuration.Name, Noise);
		}
	}

	// A capture that silently renders no volume matches the control, and a change the renderer drops matches the single volume.
	constexpr float MinMeanDifference = 1.0f;
	for (int32 Index = 1; Index < Configurations.Num(); ++Index)
	{
		FFrameDifference Difference;
		if (CompareFrames(Test, FirstTakes[Index], FirstTakes[0], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, Configurations[0].Name, Difference, MinMeanDifference);
		}
		if (Index > 1 && CompareFrames(Test, FirstTakes[Index], FirstTakes[1], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, Configurations[1].Name, Difference, MinMeanDifference);
		}
	}
	for (int32 Index = 1; Index < Configurations.Num(); ++Index)
	{
		if (Configurations[Index].Expect)
		{
			Configurations[Index].Expect(Test, FirstTakes[0], FirstTakes[Index]);
		}
	}
	for (int32 Index = 0; Index < Configurations.Num(); ++Index)
	{
		Session.CompareWithReference(Configurations[Index].Name, FirstTakes[Index]);
	}
	Session.Finish();
}

} // namespace AmbientLightingVolumeTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAmbientLightingVolumeFrameCaptureTest, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".FrameCapture", AmbientLightingVolumeTests::TestFlags)
bool FAmbientLightingVolumeFrameCaptureTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}

	const TArray<FCaptureConfiguration> Configurations =
	{
		{ TEXT("VolumeOff"), nullptr },
		{ TEXT("OneVolume"), &SpawnWarmVolume, nullptr, nullptr, [](FAutomationTestBase& Test, const FCapturedFrame& Control, const FCapturedFrame& Frame)
			{
				ExpectAt(Test, TEXT("The volume tints the floor inside it warm"), Control, Frame, WarmVolumeFloor, [](const FLinearColor& C, const FLinearColor& F) { return F.B <= 0.85f * F.R && C.B >= 0.97f * C.R; });
				ExpectAt(Test, TEXT("The volume leaves the floor beside it"), Control, Frame, LeftFloor, &IsUnchanged);
				ExpectAt(Test, TEXT("The volume leaves the floor beyond it"), Control, Frame, FarFloor, &IsUnchanged);
			} },
		{ TEXT("MovedRotatedScaled"), &SpawnWarmVolume, [](UAmbientLightingVolumeComponent& Volume)
			{
				Volume.SetWorldTransform(FTransform(FRotator(0.0, 35.0, 0.0), FVector(4500.0, 900.0, 0.0), FVector(2500.0, 700.0, 1000.0)));
			}, nullptr, [](FAutomationTestBase& Test, const FCapturedFrame& Control, const FCapturedFrame& Frame)
			{
				ExpectAt(Test, TEXT("The moved volume tints the floor it moved over"), Control, Frame, FVector(6000.0, 1900.0, 0.0), [](const FLinearColor& C, const FLinearColor& F) { return F.B <= 0.9f * F.R; });
				ExpectAt(Test, TEXT("The moved volume leaves the floor only its old box covered"), Control, Frame, FVector(2000.0, 1200.0, 0.0), &IsUnchanged);
			} },
		{ TEXT("ChangedData"), &SpawnWarmVolume, [](UAmbientLightingVolumeComponent& Volume)
			{
				Volume.SetDiffuseTint(FLinearColor(0.2f, 0.5f, 1.5f));
				Volume.SetSpecularTint(FLinearColor(0.2f, 0.5f, 1.5f));
				Volume.SetBlendMode(UAmbientLightingVolumeComponentBlendMode::AlphaBlend);
				Volume.SetVolumeShape(UAmbientLightingVolumeComponentShape::Sphere);
				Volume.SetSoftTransitionDistance(800.0f);
			}, nullptr, [](FAutomationTestBase& Test, const FCapturedFrame& Control, const FCapturedFrame& Frame)
			{
				ExpectAt(Test, TEXT("The changed tint turns the floor inside the volume blue"), Control, Frame, WarmVolumeFloor, [](const FLinearColor& C, const FLinearColor& F) { return F.R <= 0.8f * F.B; });
				ExpectAt(Test, TEXT("The sphere leaves the floor in the corner of the box it was"), Control, Frame, FVector(2000.0, 1200.0, 0.0), &IsUnchanged);
			} },
		{ TEXT("TwoOverlapping"), [](FSceneSystemTestWorld& World)
			{
				UAmbientLightingVolumeComponent* First = SpawnWarmVolume(World);
				UAmbientLightingVolumeComponent* Second = SpawnVolume(World, FVector(4000.0, -1200.0, 0.0));
				if (Second)
				{
					Second->SetWorldScale3D(FVector(1500.0, 1500.0, 1000.0));
					Second->SetDiffuseTint(FLinearColor(0.3f, 1.2f, 0.4f));
					Second->SetSpecularTint(FLinearColor(0.3f, 1.2f, 0.4f));
					Second->SetBlendMode(UAmbientLightingVolumeComponentBlendMode::AlphaBlend);
					Second->SetVolumeSortPriority(10);
				}
				return Second ? First : nullptr;
			}, nullptr, nullptr, [](FAutomationTestBase& Test, const FCapturedFrame& Control, const FCapturedFrame& Frame)
			{
				ExpectAt(Test, TEXT("Where the volumes overlap the higher priority volume's green wins"), Control, Frame, FVector(3500.0, -600.0, 0.0), [](const FLinearColor& C, const FLinearColor& F) { return F.G >= 1.25f * F.R && F.G >= 1.25f * F.B; });
				ExpectAt(Test, TEXT("Where only the first volume covers the floor it tints it warm"), Control, Frame, FVector(2000.0, 600.0, 0.0), [](const FLinearColor& C, const FLinearColor& F) { return F.B <= 0.85f * F.R; });
			} },
	};

	CaptureConfigurations(*this, TEXT("AmbientLightingVolume"), Configurations, MakeCaptureSettings());
	return true;
}

namespace AmbientLightingVolumeTests
{

/** The runtime capture cvars a capture test depends on, pinned for its lifetime by FRuntimeCaptureTestScope. */
struct FRuntimeCaptureSettings
{
	int32 Budget = 0;
	float BudgetHysteresis = 1000.0f;
	float FadeInTime = 0.0f;
	/** Faces per tick in game scenes; 1 can add a shadow only first tick, see IsSceneCaptureCubeShareCascadesEnabled. */
	int32 Timeslice = 6;
	int32 TimesliceEditor = 3;
	int32 FastRenderOnLoad = 0;
	int32 FastRenderOnTeleport = 0;
	float TeleportDistance = 5000.0f;
	int32 SmoothBlendSlots = 0;
	float SmoothBlendTime = 0.5f;
};

/** Pins the capture cvars, and the application clock that fades and blends read, for the test's lifetime. */
class FRuntimeCaptureTestScope
{
public:
	explicit FRuntimeCaptureTestScope(const FRuntimeCaptureSettings& Settings)
		: StartTime(FApp::GetCurrentTime())
	{
		Pin(TEXT("r.ReflectionCapture.Runtime.Mode"), 2);
		Pin(TEXT("r.ReflectionCapture.Runtime.TimesliceSlow"), 0);
		Pin(TEXT("r.ReflectionCaptureUpdateEveryFrame"), 0);
		Pin(TEXT("r.ReflectionCapture.Runtime.Budget"), Settings.Budget);
		Pin(TEXT("r.ReflectionCapture.Runtime.BudgetHysteresis"), Settings.BudgetHysteresis);
		Pin(TEXT("r.ReflectionCapture.Runtime.FadeInTime"), Settings.FadeInTime);
		Pin(TEXT("r.ReflectionCapture.Runtime.Timeslice"), Settings.Timeslice);
		Pin(TEXT("r.ReflectionCapture.Runtime.TimesliceEditor"), Settings.TimesliceEditor);
		Pin(TEXT("r.ReflectionCapture.Runtime.FastRenderOnLoad"), Settings.FastRenderOnLoad);
		Pin(TEXT("r.ReflectionCapture.Runtime.FastRenderOnTeleport"), Settings.FastRenderOnTeleport);
		Pin(TEXT("r.ReflectionCapture.Runtime.TeleportDistance"), Settings.TeleportDistance);
		Pin(TEXT("r.ReflectionCapture.Runtime.SmoothBlendSlots"), Settings.SmoothBlendSlots);
		Pin(TEXT("r.ReflectionCapture.Runtime.SmoothBlendTime"), Settings.SmoothBlendTime);
	}

	~FRuntimeCaptureTestScope()
	{
		FApp::SetCurrentTime(StartTime);
	}

	/** Moves the application clock to Seconds after the scope started; nothing else advances it during a test. */
	void SetElapsedTime(double Seconds) const
	{
		FApp::SetCurrentTime(StartTime + Seconds);
	}

	double GetStartTime() const
	{
		return StartTime;
	}

private:
	void Pin(const TCHAR* Name, int32 Value)
	{
		IntCVars.Add(MakeUnique<FScopedCVar<int32>>(Name, Value));
	}

	void Pin(const TCHAR* Name, float Value)
	{
		FloatCVars.Add(MakeUnique<FScopedCVar<float>>(Name, Value));
	}

	double StartTime = 0.0;
	TArray<TUniquePtr<FScopedCVar<int32>>> IntCVars;
	TArray<TUniquePtr<FScopedCVar<float>>> FloatCVars;
};

/** One frame of the capture tick, in engine order: the end of frame updates, UpdateReflectionCaptures inside the tick, then the scene update of the frame's render. */
void TickCaptures(const FSceneSystemTestWorld& World, int32 NumTicks = 1)
{
	for (int32 Tick = 0; Tick < NumTicks; ++Tick)
	{
		World.GetWorld()->SendAllEndOfFrameUpdates();
		// The capture tick does nothing at all while shaders or textures compile.
		World.FinishCompilation();
		World.GetScene().UpdateReflectionCaptures(/*bInsideTick*/ true, nullptr, /*bVerifyOnlyCapturing*/ false, /*bCapturingForMobile*/ false);
		World.UpdateScene();
	}
}

/** A volume covering the floor ahead of the frame capture camera, whose tint is identity, so only its capture changes the frame. Its render state is built. */
UAmbientLightingVolumeComponent* SpawnCoveringCapture(FSceneSystemTestWorld& World, EAmbientLightingVolumeCaptureSource CaptureSource)
{
	UTextureCube* Cubemap = LoadCubemap(TEXT("/Engine/EngineResources/GrayLightTextureCube.GrayLightTextureCube"));
	UAmbientLightingVolumeComponent* Volume = SpawnVolume(World, FVector(3000.0, 0.0, 500.0), [CaptureSource, Cubemap](UAmbientLightingVolumeComponent& Volume)
		{
			Volume.CaptureSource = CaptureSource;
			Volume.Cubemap = Cubemap;
			Volume.SetWorldScale3D(FVector(3000.0, 3000.0, 1500.0));
			Volume.SetDiffuseTint(FLinearColor::White);
			Volume.SetSpecularTint(FLinearColor::White);
		});
	World.UpdateScene();
	return Volume;
}

/** Ends the game frame, then reads whether Volume's slot is shaded. */
bool UpdateAndReadRenderedForShading(const FSceneSystemTestWorld& World, const UAmbientLightingVolumeComponent& Volume)
{
	World.UpdateScene();
	bool bRenderedForShading = false;
	World.ReadRenderThread([&bRenderedForShading, Id = GetCaptureId(Volume)](FScene& Scene)
	{
		const FCaptureComponentSceneState* State = Scene.GetExtension<FReflectionEnvironmentSceneExtension>().ReflectionSceneData.AllocatedAmbientLightingVolumeState.Find(Id);
		bRenderedForShading = State && State->bRenderedForShading;
	});
	return bRenderedForShading;
}

/** The render thread capture state keys, and the members of every shared cubemap slot. */
struct FCaptureKeys
{
	TArray<FAmbientLightingVolumeCaptureId> States;
	TArray<TArray<FAmbientLightingVolumeCaptureId>> SlotMembers;
	TArray<bool> SlotFilled;
};

FCaptureKeys UpdateAndReadCaptureKeys(const FSceneSystemTestWorld& World)
{
	World.UpdateScene();
	FCaptureKeys Keys;
	World.ReadRenderThread([&Keys](FScene& Scene)
	{
		const FReflectionEnvironmentSceneData& Data = Scene.GetExtension<FReflectionEnvironmentSceneExtension>().ReflectionSceneData;
		Data.AllocatedAmbientLightingVolumeState.GetKeys(Keys.States);
		for (const TPair<FXxHash64, FReflectionEnvironmentSceneData::FSharedCubemapSlot>& Pair : Data.SharedCubemapSlots)
		{
			Keys.SlotMembers.Add(Pair.Value.Members);
			Keys.SlotFilled.Add(Pair.Value.bFilled);
		}
	});
	return Keys;
}

/** The allocation tick, then the six faces at three per tick of an editor scene; a fill needs the second tick only. */
void SettleCapture(FAutomationTestBase& Test, FSceneSystemTestWorld& World, UAmbientLightingVolumeComponent& Volume)
{
	constexpr int32 NumTicks = 3;
	TickCaptures(World, NumTicks);
	Test.TestTrue(FString::Printf(TEXT("The capture is shaded after %d capture ticks"), NumTicks), UpdateAndReadRenderedForShading(World, Volume));
}

} // namespace AmbientLightingVolumeTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAmbientLightingVolumeCaptureFrameCaptureTest, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".Capture.FrameCapture", AmbientLightingVolumeTests::TestFlags)
bool FAmbientLightingVolumeCaptureFrameCaptureTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	if (!SupportsTextureCubeArray(GMaxRHIFeatureLevel))
	{
		AddInfo(TEXT("Skipped: volume captures need cubemap arrays."));
		return true;
	}
	FRuntimeCaptureSettings Settings;
	Settings.TimesliceEditor = 3;
	const FRuntimeCaptureTestScope CaptureScope(Settings);

	const TArray<FCaptureConfiguration> Configurations =
	{
		{ TEXT("NoCapture"), [](FSceneSystemTestWorld& World) { return SpawnCoveringCapture(World, EAmbientLightingVolumeCaptureSource::None); } },
		{ TEXT("RuntimeCapture"), [](FSceneSystemTestWorld& World) { return SpawnCoveringCapture(World, EAmbientLightingVolumeCaptureSource::RuntimeCapture); }, nullptr, &SettleCapture,
			[](FAutomationTestBase& Test, const FCapturedFrame& Control, const FCapturedFrame& Frame)
			{
				ExpectAt(Test, TEXT("The capture of the dim stage darkens the floor's reflections inside the volume"), Control, Frame, WarmVolumeFloor, [](const FLinearColor& C, const FLinearColor& F) { return F.R <= C.R - 2.0f; });
				ExpectAt(Test, TEXT("The capture leaves the floor beyond the volume"), Control, Frame, FarFloor, &IsUnchanged);
			} },
		{ TEXT("SpecifiedCubemap"), [](FSceneSystemTestWorld& World) { return SpawnCoveringCapture(World, EAmbientLightingVolumeCaptureSource::SpecifiedCubemap); }, nullptr, &SettleCapture,
			[](FAutomationTestBase& Test, const FCapturedFrame& Control, const FCapturedFrame& Frame)
			{
				ExpectAt(Test, TEXT("The light cubemap brightens the floor's reflections inside the volume"), Control, Frame, WarmVolumeFloor, [](const FLinearColor& C, const FLinearColor& F) { return F.R >= C.R + 2.0f; });
				ExpectAt(Test, TEXT("The cubemap leaves the floor beyond the volume"), Control, Frame, FarFloor, &IsUnchanged);
			} },
	};
	FFrameCaptureSettings FrameSettings = MakeCaptureSettings();
	FrameSettings.bGlobalIlluminationShowFlag = true;
	CaptureConfigurations(*this, TEXT("AmbientLightingVolumeCapture"), Configurations, FrameSettings);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAmbientLightingVolumeCaptureStateKeyTest, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".Capture.StateKeyedPerRenderState", AmbientLightingVolumeTests::TestFlags)
bool FAmbientLightingVolumeCaptureStateKeyTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	if (!SupportsTextureCubeArray(GMaxRHIFeatureLevel))
	{
		AddInfo(TEXT("Skipped: specified cubemap fills need cubemap arrays."));
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// Two volumes of one cubemap share one slot.
	UAmbientLightingVolumeComponent* First = SpawnCoveringCapture(World, EAmbientLightingVolumeCaptureSource::SpecifiedCubemap);
	UAmbientLightingVolumeComponent* Second = SpawnCoveringCapture(World, EAmbientLightingVolumeCaptureSource::SpecifiedCubemap);
	TestTrue(TEXT("The volume actors spawn"), First && Second);
	if (!First || !Second)
	{
		return false;
	}
	SettleCapture(*this, World, *First);
	const FAmbientLightingVolumeCaptureId FirstId = GetCaptureId(*First);
	const FAmbientLightingVolumeCaptureId SecondId = GetCaptureId(*Second);
	UTEST_TRUE(TEXT("Each render state has its own valid id"), FirstId.IsValid() && SecondId.IsValid() && FirstId != SecondId);
	FCaptureKeys Keys = UpdateAndReadCaptureKeys(World);
	UTEST_EQUAL(TEXT("One shared slot"), Keys.SlotMembers.Num(), 1);
	TestTrue(TEXT("The shared slot lists both ids"), Keys.SlotMembers[0].Num() == 2 && Keys.SlotMembers[0].Contains(FirstId) && Keys.SlotMembers[0].Contains(SecondId));

	// A recreate renews the id: the old id's state is released, never inherited.
	First->MarkRenderStateDirty();
	SettleCapture(*this, World, *First);
	const FAmbientLightingVolumeCaptureId RecreatedId = GetCaptureId(*First);
	TestTrue(TEXT("A recreate gives the render state a new valid id"), RecreatedId.IsValid() && RecreatedId != FirstId);
	Keys = UpdateAndReadCaptureKeys(World);
	TestFalse(TEXT("No capture state remains under the old id"), Keys.States.Contains(FirstId));
	TestTrue(TEXT("The recreated volume's state is under its new id"), Keys.States.Contains(RecreatedId));
	UTEST_EQUAL(TEXT("Still one shared slot"), Keys.SlotMembers.Num(), 1);
	TestTrue(TEXT("The shared slot lists the new id, not the old"), Keys.SlotMembers[0].Num() == 2 && Keys.SlotMembers[0].Contains(RecreatedId) && Keys.SlotMembers[0].Contains(SecondId));

	// Removing one member keeps the slot, filled, for the other.
	World.GetWorld()->DestroyActor(Second->GetOwner());
	Keys = UpdateAndReadCaptureKeys(World);
	TestFalse(TEXT("The removed volume's state is released"), Keys.States.Contains(SecondId));
	UTEST_EQUAL(TEXT("The slot stays with its other member"), Keys.SlotMembers.Num(), 1);
	TestTrue(TEXT("The slot lists only the remaining id, filled"), Keys.SlotMembers[0] == TArray<FAmbientLightingVolumeCaptureId>{ RecreatedId } && Keys.SlotFilled[0]);
	TestTrue(TEXT("The remaining volume stays shaded"), UpdateAndReadRenderedForShading(World, *First));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAmbientLightingVolumeCaptureSharedCubemapHashTest, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".Capture.SharedCubemapHash", AmbientLightingVolumeTests::TestFlags)
bool FAmbientLightingVolumeCaptureSharedCubemapHashTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UTextureCube* Cubemap = LoadGrayCubemap();
	UTEST_NOT_NULL(TEXT("The engine cubemap loads"), Cubemap);

	auto SpawnWithCubemap = [&World, Cubemap](EAmbientLightingVolumeCaptureSource CaptureSource, float Angle, bool bApplyDiffuse)
	{
		return SpawnVolume(World, FVector::ZeroVector, [Cubemap, CaptureSource, Angle, bApplyDiffuse](UAmbientLightingVolumeComponent& Volume)
			{
				Volume.CaptureSource = CaptureSource;
				Volume.Cubemap = Cubemap;
				Volume.SourceCubemapAngle = Angle;
				Volume.bApplyDiffuse = bApplyDiffuse;
			});
	};
	const UAmbientLightingVolumeComponent* Diffuse = SpawnWithCubemap(EAmbientLightingVolumeCaptureSource::SpecifiedCubemap, -30.0f, true);
	const UAmbientLightingVolumeComponent* SameAngle = SpawnWithCubemap(EAmbientLightingVolumeCaptureSource::SpecifiedCubemap, 330.0f, true);
	const UAmbientLightingVolumeComponent* SpecularOnly = SpawnWithCubemap(EAmbientLightingVolumeCaptureSource::SpecifiedCubemap, -30.0f, false);
	const UAmbientLightingVolumeComponent* OtherAngle = SpawnWithCubemap(EAmbientLightingVolumeCaptureSource::SpecifiedCubemap, 90.0f, true);
	const UAmbientLightingVolumeComponent* Runtime = SpawnWithCubemap(EAmbientLightingVolumeCaptureSource::RuntimeCapture, -30.0f, true);
	TestTrue(TEXT("The volume actors spawn"), Diffuse && SameAngle && SpecularOnly && OtherAngle && Runtime);
	if (!Diffuse || !SameAngle || !SpecularOnly || !OtherAngle || !Runtime)
	{
		return false;
	}
	World.UpdateScene();

	const FAmbientLightingVolumeBuildSettings& DiffuseSettings = GetCaptureRecord(*Diffuse).Settings;
	TestEqual(TEXT("The angle is wrapped to [0, 360) before the rotation"), DiffuseSettings.SourceCubemapRotation, FMath::DegreesToRadians(330.0f));
	TestTrue(TEXT("Equal wrapped angles share a slot"), !DiffuseSettings.SharedCubemapHash.IsZero() && DiffuseSettings.SharedCubemapHash == GetCaptureRecord(*SameAngle).Settings.SharedCubemapHash);
	const FXxHash64 SpecularOnlyHash = GetCaptureRecord(*SpecularOnly).Settings.SharedCubemapHash;
	const FXxHash64 OtherAngleHash = GetCaptureRecord(*OtherAngle).Settings.SharedCubemapHash;
	TestTrue(TEXT("A specular only volume never shares a diffuse volume's slot"), !SpecularOnlyHash.IsZero() && DiffuseSettings.SharedCubemapHash != SpecularOnlyHash);
	TestTrue(TEXT("A different wrapped angle never shares a slot"), !OtherAngleHash.IsZero() && DiffuseSettings.SharedCubemapHash != OtherAngleHash);
	TestTrue(TEXT("The specified cubemap is recorded"), GetCaptureRecord(*Diffuse).SourceCubemap.Get() == Cubemap);
	TestTrue(TEXT("A runtime capture records no cubemap and shares no slot"), GetCaptureRecord(*Runtime).SourceCubemap.IsExplicitlyNull() && GetCaptureRecord(*Runtime).Settings.SharedCubemapHash.IsZero());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAmbientLightingVolumeCaptureViewFeedbackTest, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".Capture.ViewFeedback", AmbientLightingVolumeTests::TestFlags)
bool FAmbientLightingVolumeCaptureViewFeedbackTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UAmbientLightingVolumeComponent* Volume = SpawnVolume(World, FVector(1000.0, 0.0, 0.0), [](UAmbientLightingVolumeComponent& Volume)
		{
			Volume.CaptureSource = EAmbientLightingVolumeCaptureSource::RuntimeCapture;
			Volume.CullDistance = 5000.0f;
			Volume.SetWorldScale3D(FVector(500.0));
		});
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	World.UpdateScene();
	auto IsWithinCullDistance = [Volume]() { return GetCaptureRecord(*Volume).ViewFeedback->IsWithinCullDistanceOfAnyViewGT(Volume->CullDistance); };
	auto CaptureFrame = [&World]()
	{
		FSceneFrameCapture Capture(World, FFrameCaptureSettings());
		Capture.PinCVar(TEXT("r.AmbientLightingVolume"), 1);
		Capture.Capture();
	};
	TestFalse(TEXT("No view has rendered within the cull distance yet"), IsWithinCullDistance());

	CaptureFrame();
	TestTrue(TEXT("A view within the cull distance reaches the game thread"), IsWithinCullDistance());

	// Main's proxy started each render state unstamped; the record's feedback must too.
	auto Recreate = [&World, Volume]()
	{
		Volume->MarkRenderStateDirty();
		World.UpdateScene();
	};
	Recreate();
	TestFalse(TEXT("A recreate starts unstamped"), IsWithinCullDistance());

	{
		const FScopedCVar<int32> AmbientLightingVolume(TEXT("r.AmbientLightingVolume"), 1);
		UTEST_NOT_NULL(TEXT("The sky light spawns"), SpawnCapturedSkyLight(World, SLS_CapturedScene));
	}
	TestTrue(TEXT("A sky light capture within the cull distance stamps the volume"), IsWithinCullDistance());

	if (!SupportsTextureCubeArray(GMaxRHIFeatureLevel))
	{
		AddInfo(TEXT("Skipped render frames without a game tick: reflection captures need cubemap arrays."));
		return true;
	}

	// Reflection captures outside the tick render a frame each without a game tick, as high-res screenshots do, so GFrameNumberRenderThread runs ahead of the game thread.
	struct FFrameNumbers
	{
		uint32 Game = 0;
		uint32 Render = 0;
	};
	auto ReadFrameNumbers = [&World]()
	{
		FFrameNumbers FrameNumbers{ .Game = GFrameNumber };
		World.ReadRenderThread([&FrameNumbers](FScene&) { FrameNumbers.Render = GFrameNumberRenderThread; });
		return FrameNumbers;
	};
	Recreate();
	const FFrameNumbers Before = ReadFrameNumbers();

	// Pinned until the last render: the capture array is sized from r.ReflectionCaptureResolution.
	const FScopedCVar<int32> ReflectionCapturesEnabled(TEXT("r.ReflectionCapture.Enabled"), 1);
	const FScopedCVar<int32> ReflectionEnvironment(TEXT("r.ReflectionEnvironment"), 1);
	const FScopedCVar<int32> ReflectionCaptureResolution(TEXT("r.ReflectionCaptureResolution"), 32);
	const FScopedCVar<int32> ReflectionCaptureSupersampleFactor(TEXT("r.ReflectionCaptureSupersampleFactor"), 1);
	for (int32 Index = 0; Index < 5; ++Index)
	{
		// Beyond the cull distance, so the captures don't stamp the volume themselves
		World.GetWorld()->SpawnActor<ASphereReflectionCapture>(FVector(-20000.0, 2000.0 * Index, 0.0), FRotator::ZeroRotator);
	}
	World.UpdateScene();
	// Captures do nothing at all while shaders or textures compile.
	World.FinishCompilation();
	World.GetScene().UpdateReflectionCaptures(/*bInsideTick*/ false, nullptr, /*bVerifyOnlyCapturing*/ false, /*bCapturingForMobile*/ false);

	const FFrameNumbers After = ReadFrameNumbers();
	const int64 RenderOnlyFrames = int64(After.Render - Before.Render) - int64(After.Game - Before.Game);
	TestTrue(TEXT("The reflection captures run the render thread more frames ahead than the feedback's latency"), RenderOnlyFrames > 3);
	CaptureFrame();
	TestTrue(TEXT("A view within the cull distance reaches the game thread after render frames without a game tick"), IsWithinCullDistance());
	FlushRenderingCommands();
	return true;
}

namespace AmbientLightingVolumeTests
{
enum class ECubemapLoss : uint8
{
	Collected,
	MarkedGarbage,
};

/** A specified cubemap lost after registration, before its fill: the fill is dropped and a recreate with a live cubemap fills again. */
bool RunCubemapLostBeforeFill(FAutomationTestBase& Test, ECubemapLoss Loss)
{
	const FVolumeTestScope Scope(Test);
	if (!Scope.CanRun())
	{
		return true;
	}
	if (!SupportsTextureCubeArray(GMaxRHIFeatureLevel))
	{
		Test.AddInfo(TEXT("Skipped: specified cubemap fills need cubemap arrays."));
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(Test);
	TStrongObjectPtr<UTextureCube> Cubemap = CopyCubemap(TEXT("/Engine/EngineResources/GrayLightTextureCube.GrayLightTextureCube"));
	if (!Test.TestTrue(TEXT("The test world is valid"), World.IsValid()) || !Test.TestTrue(TEXT("A copy of an engine cubemap"), Cubemap.IsValid()))
	{
		return false;
	}

	UAmbientLightingVolumeComponent* Volume = SpawnVolume(World, FVector(1000.0, 0.0, 100.0), [Source = Cubemap.Get()](UAmbientLightingVolumeComponent& Volume)
		{
			Volume.CaptureSource = EAmbientLightingVolumeCaptureSource::SpecifiedCubemap;
			Volume.Cubemap = Source;
		});
	Test.TestNotNull(TEXT("The volume actor spawns"), Volume);
	if (!Volume)
	{
		return false;
	}
	World.UpdateScene();
	const FReflectionEnvironmentSceneData& Data = World.GetScene().GetExtension<FReflectionEnvironmentSceneExtension>().ReflectionSceneData;
	if (!Test.TestTrue(TEXT("The volume queues its fill"), Data.PendingCubemapFills.Contains(Volume)))
	{
		return false;
	}

	// Neither loss recreates the render state, so it still records the cubemap it was built with.
	const TWeakObjectPtr<UTextureCube> WeakCubemap(Cubemap.Get());
	if (Loss == ECubemapLoss::Collected)
	{
		Volume->Cubemap = nullptr;
		Cubemap.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		Test.TestFalse(TEXT("The cubemap is collected before its fill"), WeakCubemap.IsValid(/*bEvenIfGarbage*/ true));
	}
	else
	{
		Cubemap->MarkAsGarbage();
		Test.TestTrue(TEXT("The cubemap is garbage but not collected"), !WeakCubemap.IsValid() && WeakCubemap.IsValid(/*bEvenIfGarbage*/ true));
	}

	TickCaptures(World, 2);
	Test.TestTrue(TEXT("The volume stays active"), Data.AllocatedAmbientLightingVolumesGameThread.Contains(Volume));
	Test.TestFalse(TEXT("The fill of a lost cubemap leaves the queue"), Data.PendingCubemapFills.Contains(Volume));
	Test.TestFalse(TEXT("The fill of a lost cubemap is dropped: no capture state"), UpdateAndReadCaptureKeys(World).States.Contains(GetCaptureId(*Volume)));

	const TStrongObjectPtr<UTextureCube> Other = CopyCubemap(TEXT("/Engine/EngineResources/GrayDarkTextureCube.GrayDarkTextureCube"));
	if (!Test.TestTrue(TEXT("A copy of another engine cubemap"), Other.IsValid()))
	{
		return false;
	}
	Volume->Cubemap = Other.Get();
	Volume->MarkRenderStateDirty();
	SettleCapture(Test, World, *Volume);
	return true;
}
} // namespace AmbientLightingVolumeTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAmbientLightingVolumeCaptureCubemapCollectedTest, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".Capture.CubemapCollectedBeforeFill", AmbientLightingVolumeTests::TestFlags)
bool FAmbientLightingVolumeCaptureCubemapCollectedTest::RunTest(const FString& Parameters)
{
	return AmbientLightingVolumeTests::RunCubemapLostBeforeFill(*this, AmbientLightingVolumeTests::ECubemapLoss::Collected);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAmbientLightingVolumeCaptureCubemapGarbageTest, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".Capture.CubemapGarbageBeforeFill", AmbientLightingVolumeTests::TestFlags)
bool FAmbientLightingVolumeCaptureCubemapGarbageTest::RunTest(const FString& Parameters)
{
	return AmbientLightingVolumeTests::RunCubemapLostBeforeFill(*this, AmbientLightingVolumeTests::ECubemapLoss::MarkedGarbage);
}

#define UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(TestClass, TestName) \
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(TestClass, UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT ".StateStream." TestName, AmbientLightingVolumeTests::TestFlags)

UE_DEFINE_PRIVATE_MEMBER_PTR(TSet<FAmbientLightingVolumeCaptureId>, GAmbientLightingVolumePendingCaptureActivations, FReflectionEnvironmentSceneExtension, PendingCaptureActivations);

/** The renderer side of the stream: the extension owns each entity's proxy, which joins the tint list and, with a capture, the capture registry. */
namespace AmbientLightingVolumeTests
{

/** What the renderer holds for one volume, by its capture id. */
struct FStreamVolume
{
	const FAmbientLightingVolumeSceneProxy* Proxy = nullptr;
	FTransform VolumeTransform;
	FLinearColor DiffuseTint = FLinearColor::Black;
	bool bTinted = false;
	int32 PackedIndex = INDEX_NONE;
	bool bHasCaptureState = false;
};

struct FStreamState
{
	int32 NumProxies = 0;
	int32 NumRegisteredVolumes = 0;
	int32 NumPending = 0;
	int32 NumCaptureStates = 0;
	TArray<FAmbientLightingVolumeCaptureId> TintIds;
	TArray<FAmbientLightingVolumeCaptureId> RegisteredIds;

	bool IsEmpty() const
	{
		return NumProxies == 0 && NumRegisteredVolumes == 0 && NumPending == 0 && NumCaptureStates == 0 && TintIds.IsEmpty();
	}
};

/** Reads the renderer after the commands queued so far, without a scene update. */
FStreamState ReadStream(const FSceneSystemTestWorld& World)
{
	FStreamState State;
	int32 NumMisplacedCaptures = 0;
	World.ReadRenderThread([&State, &NumMisplacedCaptures](FScene& Scene)
	{
		const FReflectionEnvironmentSceneExtension& Extension = Scene.GetExtension<FReflectionEnvironmentSceneExtension>();
		const FReflectionEnvironmentSceneData& Data = Extension.ReflectionSceneData;
		State.NumProxies = Extension.GetNumAmbientLightingVolumeProxies();
		State.NumPending = (Extension.*GAmbientLightingVolumePendingCaptureActivations).Num();
		State.NumCaptureStates = Data.AllocatedAmbientLightingVolumeState.Num();
		for (const FAmbientLightingVolumeSceneProxy* Proxy : Extension.GetAmbientLightingVolumes())
		{
			State.TintIds.Add(Proxy->Id);
		}
		for (int32 Index = 0; Index < Data.RegisteredReflectionCaptures.Num(); ++Index)
		{
			const FReflectionCaptureProxyBase* Proxy = Data.RegisteredReflectionCaptures[Index];
			if (Proxy->IsAmbientLightingVolume())
			{
				NumMisplacedCaptures += Proxy->PackedIndex != Index ? 1 : 0;
				++State.NumRegisteredVolumes;
				State.RegisteredIds.Add(static_cast<const FAmbientLightingVolumeSceneProxy*>(Proxy)->Id);
			}
		}
	});
	if (NumMisplacedCaptures > 0)
	{
		FAutomationTestFramework::Get().GetCurrentTest()->AddError(FString::Printf(TEXT("%d registered volumes do not know their registry slot"), NumMisplacedCaptures));
	}
	return State;
}

FStreamState UpdateAndReadStream(const FSceneSystemTestWorld& World)
{
	World.UpdateScene();
	return ReadStream(World);
}

/** The volume's proxy as the renderer holds it now; Proxy is null when neither store has it. Proxies with no tint and no capture are not found. */
FStreamVolume ReadStreamVolume(const FSceneSystemTestWorld& World, FAmbientLightingVolumeCaptureId Id)
{
	FStreamVolume Volume;
	World.ReadRenderThread([&Volume, Id](FScene& Scene)
	{
		const FReflectionEnvironmentSceneExtension& Extension = Scene.GetExtension<FReflectionEnvironmentSceneExtension>();
		const FReflectionEnvironmentSceneData& Data = Extension.ReflectionSceneData;
		const FAmbientLightingVolumeSceneProxy* Found = nullptr;
		for (const FAmbientLightingVolumeSceneProxy* TintProxy : Extension.GetAmbientLightingVolumes())
		{
			if (TintProxy->Id == Id)
			{
				Found = TintProxy;
				Volume.bTinted = true;
			}
		}
		if (!Found)
		{
			for (const FReflectionCaptureProxyBase* CaptureProxy : Data.RegisteredReflectionCaptures)
			{
				if (CaptureProxy->IsAmbientLightingVolume() && static_cast<const FAmbientLightingVolumeSceneProxy*>(CaptureProxy)->Id == Id)
				{
					Found = static_cast<const FAmbientLightingVolumeSceneProxy*>(CaptureProxy);
					break;
				}
			}
		}
		if (Found)
		{
			Volume.Proxy = Found;
			Volume.VolumeTransform = Found->VolumeTransform;
			Volume.DiffuseTint = Found->DiffuseTint;
			Volume.PackedIndex = Found->PackedIndex;
		}
		Volume.bHasCaptureState = Data.AllocatedAmbientLightingVolumeState.Contains(Id);
	});
	return Volume;
}

bool HasEntity(const UAmbientLightingVolumeComponent& Volume)
{
	return Volume.GetStateStreamHandle().IsHandleValid();
}

UAmbientLightingVolumeComponent* SpawnRuntimeCapture(const FSceneSystemTestWorld& World, const FVector& Location = FVector::ZeroVector)
{
	return SpawnVolume(World, Location, [](UAmbientLightingVolumeComponent& Volume) { Volume.CaptureSource = EAmbientLightingVolumeCaptureSource::RuntimeCapture; });
}

/** Holds the render thread at a gate while the game thread queues work behind it; Release lets it go. The waits are bounded, so a flush fails the test instead of hanging it. */
class FRenderThreadGate
{
public:
	explicit FRenderThreadGate(FAutomationTestBase& InTest)
		: Test(InTest)
		, Gate(FPlatformProcess::GetSynchEventFromPool(true))
		, Blocked(FPlatformProcess::GetSynchEventFromPool(true))
	{
		ENQUEUE_RENDER_COMMAND(AmbientLightingVolumeTestGate)([Gate = Gate, Blocked = Blocked, &bTimedOut = bTimedOut](FRHICommandListImmediate&)
		{
			Blocked->Trigger();
			bTimedOut = !Gate->Wait(FTimespan::FromSeconds(30.0));
		});
		Test.TestTrue(TEXT("The render thread is held at the gate"), Blocked->Wait(FTimespan::FromSeconds(30.0)));
	}

	void Release()
	{
		Gate->Trigger();
	}

	~FRenderThreadGate()
	{
		Gate->Trigger();
		FlushRenderingCommands();
		Test.TestFalse(TEXT("Nothing flushed the render commands while they were held back"), bTimedOut);
		FPlatformProcess::ReturnSynchEventToPool(Gate);
		FPlatformProcess::ReturnSynchEventToPool(Blocked);
	}

private:
	FAutomationTestBase& Test;
	FEvent* Gate;
	FEvent* Blocked;
	bool bTimedOut = false;
};

} // namespace AmbientLightingVolumeTests

// The component writes an entity at registration; the renderer builds the proxy from it at the next scene update and deletes it with the entity.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamAddRemoveTest, "AddAndRemove")
bool FAmbientLightingVolumeStreamAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	World.UpdateScene();

	UAmbientLightingVolumeComponent* Volume = SpawnVolume(World, FVector(100.0, 200.0, 300.0), FRotator(0.0, 30.0, 0.0));
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	TestTrue(TEXT("Registration creates the entity"), HasEntity(*Volume));
	TestEqual(TEXT("No proxy before the renderer consumes the entity"), ReadStream(World).NumProxies, 0);

	FStreamState State = UpdateAndReadStream(World);
	TestEqual(TEXT("The scene update builds one proxy"), State.NumProxies, 1);
	TestTrue(TEXT("The proxy tints under the record's id"), State.TintIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*Volume) });
	const FStreamVolume Built = ReadStreamVolume(World, GetCaptureId(*Volume));
	TestTrue(TEXT("The proxy's transform is the component's, scale included"), Built.VolumeTransform.Equals(Volume->GetComponentTransform(), 1.e-3));
	TestEqual(TEXT("A volume without a capture is not registered"), State.NumRegisteredVolumes, 0);

	const FAmbientLightingVolumeCaptureId FirstId = GetCaptureId(*Volume);
	Volume->UnregisterComponent();
	TestFalse(TEXT("Unregistering releases the entity"), HasEntity(*Volume));
	TestTrue(TEXT("Unregistering leaves nothing in the renderer"), UpdateAndReadStream(World).IsEmpty());

	Volume->RegisterComponent();
	State = UpdateAndReadStream(World);
	TestNotEqual(TEXT("Registering again issues a new id"), GetCaptureId(*Volume).Value, FirstId.Value);
	TestTrue(TEXT("Registering again builds a proxy under the new id"), State.NumProxies == 1 && State.TintIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*Volume) });
	World.GetWorld()->DestroyActor(Volume->GetOwner());
	TestTrue(TEXT("Destroying the actor leaves nothing in the renderer"), UpdateAndReadStream(World).IsEmpty());
	return true;
}

// Setters write the entity's components: the proxy is kept and updated in place.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamUpdatesTest, "UpdatesKeepTheProxy")
bool FAmbientLightingVolumeStreamUpdatesTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UAmbientLightingVolumeComponent* Volume = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	World.UpdateScene();
	const FAmbientLightingVolumeCaptureId Id = GetCaptureId(*Volume);
	const FStreamVolume Before = ReadStreamVolume(World, Id);
	UTEST_NOT_NULL(TEXT("The renderer has the volume"), Before.Proxy);
	TestNotEqual(TEXT("The capture volume is registered"), Before.PackedIndex, int32(INDEX_NONE));

	Volume->SetDiffuseTint(FLinearColor(0.25f, 0.5f, 0.75f));
	World.UpdateScene();
	FStreamVolume After = ReadStreamVolume(World, Id);
	TestEqual(TEXT("A data change keeps the record's id"), GetCaptureId(*Volume), Id);
	TestTrue(TEXT("A data change keeps the proxy"), After.Proxy == Before.Proxy);
	TestTrue(TEXT("A data change reaches the proxy"), After.DiffuseTint.Equals(FLinearColor(0.25f, 0.5f, 0.75f), 1.e-4f));

	Volume->SetWorldLocation(FVector(500.0, 0.0, 0.0));
	World.UpdateScene();
	After = ReadStreamVolume(World, Id);
	TestEqual(TEXT("A move keeps the record's id"), GetCaptureId(*Volume), Id);
	TestTrue(TEXT("A move keeps the proxy"), After.Proxy == Before.Proxy);
	TestEqual(TEXT("A move reaches the proxy"), After.VolumeTransform.GetLocation(), FVector(500.0, 0.0, 0.0), 1.e-3f);
	TestEqual(TEXT("A move keeps the registry slot"), After.PackedIndex, Before.PackedIndex);
	return true;
}

// Several volumes tint together; a tint toggle leaves and rejoins the list without touching the others.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamMultipleTest, "MultipleVolumes")
bool FAmbientLightingVolumeStreamMultipleTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UAmbientLightingVolumeComponent* A = SpawnVolume(World, FVector(0.0));
	UAmbientLightingVolumeComponent* B = SpawnVolume(World, FVector(2000.0, 0.0, 0.0));
	UAmbientLightingVolumeComponent* C = SpawnVolume(World, FVector(4000.0, 0.0, 0.0));
	UTEST_NOT_NULL(TEXT("Volume A spawns"), A);
	UTEST_NOT_NULL(TEXT("Volume B spawns"), B);
	UTEST_NOT_NULL(TEXT("Volume C spawns"), C);
	auto Ids = [](TArray<FAmbientLightingVolumeCaptureId> In) { In.Sort([](FAmbientLightingVolumeCaptureId L, FAmbientLightingVolumeCaptureId R) { return L.Value < R.Value; }); return In; };
	const TArray<FAmbientLightingVolumeCaptureId> All = Ids({ GetCaptureId(*A), GetCaptureId(*B), GetCaptureId(*C) });

	FStreamState State = UpdateAndReadStream(World);
	TestTrue(TEXT("Every volume tints"), State.NumProxies == 3 && Ids(State.TintIds) == All);

	// A volume without a capture is rebuilt by a tint toggle, see UAmbientLightingVolumeComponent::ApplySkyLightingTintEnabledChange.
	B->SetUseSkyLightingTint(false);
	State = UpdateAndReadStream(World);
	TestTrue(TEXT("The untinted volume leaves the list, the others stay"), Ids(State.TintIds) == Ids({ GetCaptureId(*A), GetCaptureId(*C) }));
	B->SetUseSkyLightingTint(true);
	State = UpdateAndReadStream(World);
	TestTrue(TEXT("The volume rejoins the list"), State.NumProxies == 3 && Ids(State.TintIds) == Ids({ GetCaptureId(*A), GetCaptureId(*B), GetCaptureId(*C) }));
	return true;
}

// Tints blend between ticks; the transform snaps to the newer one. Every render frame of a tick reads the stream, not the first only.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamInterpolationTest, "InterpolatedBetweenTicks")
bool FAmbientLightingVolumeStreamInterpolationTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UWorld& GameWorld = *World.GetWorld();
	const auto RenderAt = [&World](TOptional<double> Time)
	{
		if (Time)
		{
			RequestStateStreamInterpolationTime(World.GetScene(), *Time);
		}
		World.UpdateSceneWithoutEndOfFrameUpdates();
	};

	UAmbientLightingVolumeComponent* Volume = SpawnVolume(World);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	Volume->SetDiffuseTint(FLinearColor(0.2f, 0.2f, 0.2f));
	EndStateStreamTick(GameWorld, 1.0);
	RenderAt({});
	const FAmbientLightingVolumeCaptureId Id = GetCaptureId(*Volume);

	Volume->SetDiffuseTint(FLinearColor(0.6f, 0.6f, 0.6f));
	Volume->SetWorldLocation(FVector(1000.0, 0.0, 0.0));
	EndStateStreamTick(GameWorld, 2.0);
	RenderAt(1.5);
	FStreamVolume State = ReadStreamVolume(World, Id);
	UTEST_NOT_NULL(TEXT("The renderer has the volume"), State.Proxy);
	TestEqual(TEXT("Halfway between two ticks the diffuse tint blends"), State.DiffuseTint.R, 0.4f, 1.e-4f);
	TestEqual(TEXT("The transform snaps to the newer tick"), State.VolumeTransform.GetLocation(), FVector(1000.0, 0.0, 0.0), 1.e-3f);

	RenderAt(1.75);
	State = ReadStreamVolume(World, Id);
	TestEqual(TEXT("A later render frame of the same tick blends further"), State.DiffuseTint.R, 0.5f, 1.e-4f);

	RenderAt({});
	State = ReadStreamVolume(World, Id);
	TestEqual(TEXT("At the newer tick the tint is the tick's"), State.DiffuseTint.R, 0.6f);
	return true;
}

// A capture volume activates before the renderer builds its proxy: the activation waits for the proxy and is not lost.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamActivationTest, "ActivatedBeforeProxyBuilt")
bool FAmbientLightingVolumeStreamActivationTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	World.UpdateScene();

	UAmbientLightingVolumeComponent* Volume = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	FStreamState State = ReadStream(World);
	TestTrue(TEXT("Before the scene update the activation waits for its proxy"), State.NumProxies == 0 && State.NumPending == 1 && State.NumRegisteredVolumes == 0);

	State = UpdateAndReadStream(World);
	TestTrue(TEXT("The scene update builds the proxy and registers it"), State.NumProxies == 1 && State.NumPending == 0
		&& State.RegisteredIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*Volume) });
	return true;
}

// A scene update inside the game tick (a scene capture) runs before the tick that creates the entity is sealed: the waiting activation survives it.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamPendingSurvivesTest, "PendingSurvivesUnsealedUpdate")
bool FAmbientLightingVolumeStreamPendingSurvivesTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	World.UpdateScene();

	UAmbientLightingVolumeComponent* Volume = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	World.GetWorld()->SendAllEndOfFrameUpdates();

	// Unlike ENQUEUE_SCENE_UPDATE, a plain render command closes no tick; r.StateStream.EnsureEnqueueSceneUpdate flags exactly that.
	{
		const FScopedCVar<int32> AllowUnsealedUpdate(TEXT("r.StateStream.EnsureEnqueueSceneUpdate"), 0, TEXT("AmbientLightingVolumeTestUnsealed"));
		const IConsoleVariable* EnsureEnqueueSceneUpdate = IConsoleManager::Get().FindConsoleVariable(TEXT("r.StateStream.EnsureEnqueueSceneUpdate"));
		if (EnsureEnqueueSceneUpdate && EnsureEnqueueSceneUpdate->GetInt() != 0)
		{
			AddInfo(TEXT("Skipped: r.StateStream.EnsureEnqueueSceneUpdate is set above test priority (console)."));
			return true;
		}
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_RENDER_COMMAND(AmbientLightingVolumeTestUnsealedUpdate)([RenderScene = &World.GetScene()](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
			RenderScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
			GraphBuilder.Execute();
		});
		FlushRenderingCommands();
	}
	FStreamState State = ReadStream(World);
	TestTrue(FString::Printf(TEXT("An update before the seal builds nothing and keeps the activation (proxies %d, pending %d)"), State.NumProxies, State.NumPending),
		State.NumProxies == 0 && State.NumPending == 1);

	State = UpdateAndReadStream(World);
	TestTrue(TEXT("The update after the seal builds and registers the volume"), State.NumProxies == 1 && State.NumPending == 0
		&& State.RegisteredIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*Volume) });
	return true;
}

// Reactivating an active volume keeps its shaded capture.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamReactivateTest, "ReactivateActiveIsNoop")
bool FAmbientLightingVolumeStreamReactivateTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	if (!SupportsTextureCubeArray(GMaxRHIFeatureLevel))
	{
		AddInfo(TEXT("Skipped: volume captures need cubemap arrays."));
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UAmbientLightingVolumeComponent* Volume = SpawnCoveringCapture(World, EAmbientLightingVolumeCaptureSource::SpecifiedCubemap);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	SettleCapture(*this, World, *Volume);

	World.GetScene().GetExtension<FReflectionEnvironmentSceneExtension>().ActivateRuntimeReflectionCaptureGT(Volume);
	TestTrue(TEXT("Reactivating an active volume keeps it shaded"), UpdateAndReadRenderedForShading(World, *Volume));
	TestEqual(TEXT("Reactivating an active volume registers it once"), UpdateAndReadStream(World).NumRegisteredVolumes, 1);
	return true;
}

// Entities the renderer never sees, or sees after their commands, leave nothing behind.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamCreatedAndReleasedTest, "CreatedAndReleasedBeforeConsumed")
bool FAmbientLightingVolumeStreamCreatedAndReleasedTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	World.UpdateScene();

	UAmbientLightingVolumeComponent* SameTick = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), SameTick);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	World.GetWorld()->DestroyActor(SameTick->GetOwner());
	TestTrue(TEXT("A capture volume created and destroyed within one tick leaves nothing"), UpdateAndReadStream(World).IsEmpty());

	UAmbientLightingVolumeComponent* ThreeTicks = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("A second volume actor spawns"), ThreeTicks);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	ThreeTicks->SetDiffuseTint(FLinearColor::Red);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	World.GetWorld()->DestroyActor(ThreeTicks->GetOwner());
	TestTrue(TEXT("A capture volume created and destroyed in ticks consumed together leaves nothing"), UpdateAndReadStream(World).IsEmpty());

	// Recreated twice before the renderer consumes either: one proxy, registered under the last id.
	UAmbientLightingVolumeComponent* Kept = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("A third volume actor spawns"), Kept);
	World.UpdateScene();
	Kept->ReregisterComponent();
	CloseStateStreamTick(*World.GetWorld());
	Kept->ReregisterComponent();
	const FStreamState State = UpdateAndReadStream(World);
	TestTrue(TEXT("Recreations consumed together leave one registered proxy under the last id"), State.NumProxies == 1 && State.NumPending == 0
		&& State.RegisteredIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*Kept) });
	return true;
}

// A release sealed while a scene update is queued: the update misses it, the deactivation unregisters the live proxy, and the next update deletes it.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamReleaseBehindQueuedUpdateTest, "ReleasedBehindQueuedSceneUpdate")
bool FAmbientLightingVolumeStreamReleaseBehindQueuedUpdateTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	if (!GIsThreadedRendering)
	{
		AddInfo(TEXT("Skipped: holding the render commands back needs a rendering thread."));
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UAmbientLightingVolumeComponent* Volume = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
	UTEST_EQUAL(TEXT("The capture volume is registered"), UpdateAndReadStream(World).NumRegisteredVolumes, 1);
	const FAmbientLightingVolumeCaptureId Id = GetCaptureId(*Volume);
	SettleCapture(*this, World, *Volume);
	UTEST_TRUE(TEXT("The settled capture owns its capture state"), ReadStreamVolume(World, Id).bHasCaptureState);

	{
		FRenderThreadGate Gate(*this);
		ENQUEUE_SCENE_UPDATE(AmbientLightingVolumeTestQueuedUpdate, &World.GetScene())([RenderScene = &World.GetScene()](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
			RenderScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
			GraphBuilder.Execute();
		});
		World.GetWorld()->DestroyActor(Volume->GetOwner());
		World.GetWorld()->SendAllEndOfFrameUpdates();
		CloseStateStreamTick(*World.GetWorld());
		Gate.Release();
	}
	// The release is published by a render command behind the deactivation: the queued scene update ran before both.
	FStreamState State = ReadStream(World);
	TestTrue(FString::Printf(TEXT("The deactivation unregistered the live proxy (proxies %d, registered %d, pending %d, capture states %d)"),
		State.NumProxies, State.NumRegisteredVolumes, State.NumPending, State.NumCaptureStates),
		State.NumProxies == 1 && State.NumRegisteredVolumes == 0 && State.NumPending == 0 && State.NumCaptureStates == 0);
	State = UpdateAndReadStream(World);
	TestTrue(FString::Printf(TEXT("The next scene update deletes the unregistered proxy (proxies %d, tints %d)"), State.NumProxies, State.TintIds.Num()), State.IsEmpty());
	TestFalse(TEXT("No capture state remains"), ReadStreamVolume(World, Id).bHasCaptureState);
	return true;
}

// The gating cvars hold at creation: the proxy is built, but without tint or registry entry.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamCVarsTest, "CVarsGateTintAndCapture")
bool FAmbientLightingVolumeStreamCVarsTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	{
		const FScopedCVar<int32> NoTint(TEXT("r.AmbientLightingVolume.AllowSkylightTint"), 0, TEXT("AmbientLightingVolumeTestNested"));
		const FScopedCVar<int32> NoCapture(TEXT("r.AmbientLightingVolume.AllowSceneCapture"), 0, TEXT("AmbientLightingVolumeTestNested"));
		UAmbientLightingVolumeComponent* Volume = SpawnRuntimeCapture(World);
		UTEST_NOT_NULL(TEXT("The volume actor spawns"), Volume);
		const FStreamState State = UpdateAndReadStream(World);
		TestTrue(TEXT("With both cvars off the proxy is built, untinted and unregistered"), State.NumProxies == 1 && State.TintIds.IsEmpty() && State.NumRegisteredVolumes == 0 && State.NumPending == 0);
		Volume->UnregisterComponent();
		TestTrue(TEXT("Unregistering leaves nothing"), UpdateAndReadStream(World).IsEmpty());
	}
	return true;
}

// A capture reset deactivates every volume, waiting activations included.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamResetTest, "ResetReflectionCaptures")
bool FAmbientLightingVolumeStreamResetTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UAmbientLightingVolumeComponent* Active = SpawnRuntimeCapture(World);
	UTEST_NOT_NULL(TEXT("The volume actor spawns"), Active);
	UTEST_EQUAL(TEXT("The capture volume is registered"), UpdateAndReadStream(World).NumRegisteredVolumes, 1);

	UAmbientLightingVolumeComponent* Waiting = SpawnRuntimeCapture(World, FVector(2000.0, 0.0, 0.0));
	UTEST_NOT_NULL(TEXT("A second volume actor spawns"), Waiting);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The second activation waits for its proxy"), ReadStream(World).NumPending, 1);

	World.GetScene().ResetReflectionCaptures(/*bOnlyIfOOM*/ false);
	FStreamState State = UpdateAndReadStream(World);
	TestTrue(TEXT("After the reset no volume is registered and none waits"), State.NumProxies == 2 && State.NumRegisteredVolumes == 0 && State.NumPending == 0);

	// The reset forgets the budget candidates too: as before the stream, recreated render states register again.
	Active->MarkRenderStateDirty();
	Waiting->MarkRenderStateDirty();
	TickCaptures(World);
	State = ReadStream(World);
	TestTrue(TEXT("Recreated render states register both volumes again"), State.RegisteredIds.Contains(GetCaptureId(*Active)) && State.RegisteredIds.Contains(GetCaptureId(*Waiting)));
	return true;
}

// Each world's scene has its own consumer and volumes.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamTwoWorldsTest, "TwoWorlds")
bool FAmbientLightingVolumeStreamTwoWorldsTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	const FVolumeTestScope Scope(*this);
	if (!Scope.CanRun())
	{
		return true;
	}
	const FRuntimeCaptureTestScope CaptureScope(FRuntimeCaptureSettings{});
	FSceneSystemTestWorld First(*this);
	FSceneSystemTestWorld Second(*this);
	UTEST_TRUE(TEXT("The test worlds are valid"), First.IsValid() && Second.IsValid());
	UAmbientLightingVolumeComponent* A = SpawnVolume(First);
	UAmbientLightingVolumeComponent* B = SpawnRuntimeCapture(Second);
	UTEST_NOT_NULL(TEXT("The first world's volume spawns"), A);
	UTEST_NOT_NULL(TEXT("The second world's volume spawns"), B);
	TestTrue(TEXT("The first world has its volume only"), UpdateAndReadStream(First).TintIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*A) });
	const FStreamState SecondState = UpdateAndReadStream(Second);
	TestTrue(TEXT("The second world has its volume only, registered"), SecondState.TintIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*B) }
		&& SecondState.RegisteredIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*B) });

	// Teardown with a registered capture and one still waiting for its proxy.
	UAmbientLightingVolumeComponent* Pending = SpawnRuntimeCapture(Second);
	UTEST_NOT_NULL(TEXT("The pending volume actor spawns"), Pending);
	Second.GetWorld()->SendAllEndOfFrameUpdates();
	TestEqual(TEXT("The second volume waits for its proxy"), ReadStream(Second).NumPending, 1);
	Second.Destroy();
	TestTrue(TEXT("Tearing the second world down keeps the first world's volume"), UpdateAndReadStream(First).TintIds == TArray<FAmbientLightingVolumeCaptureId>{ GetCaptureId(*A) });
	return true;
}

// Without a renderer scene a volume creates no entity and its setters write nothing.
UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST(FAmbientLightingVolumeStreamNoRendererSceneTest, "NoRendererScene")
bool FAmbientLightingVolumeStreamNoRendererSceneTest::RunTest(const FString& Parameters)
{
	using namespace AmbientLightingVolumeTests;
	// Its own package: in the editor CleanupWorld clears RF_Standalone on every object of the world's package.
	UPackage* Package = NewObject<UPackage>(nullptr, MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/AmbientLightingVolumeNoSceneWorld")), RF_Transient);
	UWorld* World = NewObject<UWorld>(Package, NAME_None, RF_Transient);
	World->WorldType = EWorldType::EditorPreview;
	World->InitializeNewWorld(UWorld::InitializationValues().InitializeScenes(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false));
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
	};
	UTEST_NULL(TEXT("The world has no scene"), World->Scene);

	UAmbientLightingVolumeComponent* Volume = NewObject<UAmbientLightingVolumeComponent>(World);
	Volume->CaptureSource = EAmbientLightingVolumeCaptureSource::RuntimeCapture;
	Volume->RegisterComponentWithWorld(World);
	UTEST_TRUE(TEXT("The volume registers"), Volume->IsRegistered());
	TestFalse(TEXT("Without a renderer scene the volume has no entity"), HasEntity(*Volume));
	Volume->SetDiffuseTint(FLinearColor::Red);
	Volume->SetWorldLocation(FVector(100.0));
	World->SendAllEndOfFrameUpdates();
	TestFalse(TEXT("Setters create no entity"), HasEntity(*Volume));
	Volume->UnregisterComponent();
	return true;
}

#undef UE_IMPLEMENT_AMBIENT_LIGHTING_VOLUME_STREAM_TEST

#undef UE_AMBIENT_LIGHTING_VOLUME_TEST_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
