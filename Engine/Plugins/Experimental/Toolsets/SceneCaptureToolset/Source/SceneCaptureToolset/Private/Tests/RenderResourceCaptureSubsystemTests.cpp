// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "RenderResourceCaptureSubsystem.h"

#include "AsyncFunctionResult/AsyncFunctionResultContext.h"
#include "AsyncFunctionResult/AsyncFunctionResultFutureHandler.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "Tasks/Task.h"
#include "TextureResource.h"
#include "ToolsetRegistry/UToolsetRegistry.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::RenderResourceCapture::Private
{
	/** Test access to render-target captures: editor automation has no game viewport, but a scene capture renders on demand. */
	struct FTestAccess
	{
		static URenderResourceCaptureAsyncResult* CaptureRenderTarget(URenderResourceCaptureSubsystem& Subsystem, UWorld* World,
			UTextureRenderTarget2D* Target, const FRenderResourceCaptureRequest& Request)
		{
			return Subsystem.StartCapture(World, Target, Request);
		}
	};
}

namespace UE::RenderResourceCapture::Private::Tests
{
	/** Render target size used by every scene capture in these tests. */
	constexpr int32 TargetSize = 64;

	/** A world with a scene and no game viewport, destroyed with its scene when the test ends. */
	TStrongObjectPtr<UWorld> CreateTestWorld()
	{
		TStrongObjectPtr<UWorld> World(NewObject<UWorld>(GetTransientPackage(), NAME_None, RF_Transient));
		World->WorldType = EWorldType::EditorPreview;
		World->InitializeNewWorld(UWorld::InitializationValues()
			.AllowAudioPlayback(false)
			.CreatePhysicsScene(false)
			.CreateNavigation(false)
			.CreateAISystem(false)
			.ShouldSimulatePhysics(false)
			.CreateFXSystem(false)
			.SetTransactional(false));

		return World;
	}

	void DestroyTestWorld(TStrongObjectPtr<UWorld>& World)
	{
		if (World)
		{
			World->CleanupWorld();
			if (World->Scene)
			{
				World->Scene->Release();
				World->Scene = nullptr;
			}

			FlushRenderingCommands();
			World.Reset();
		}
	}

	/** An initialized 8-bit color render target, Size pixels square. */
	TStrongObjectPtr<UTextureRenderTarget2D> CreateTarget(int32 Size = TargetSize)
	{
		TStrongObjectPtr<UTextureRenderTarget2D> Target(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
		Target->RenderTargetFormat = RTF_RGBA8;
		Target->InitAutoFormat(Size, Size);
		Target->UpdateResourceImmediate(true);

		return Target;
	}

	/** A scene capture that renders World into Target only when asked. FinalColor sources resolve the view family output that FinalColor reads. */
	TStrongObjectPtr<USceneCaptureComponent2D> CreateSceneCapture(UWorld& World, UTextureRenderTarget2D& Target, ESceneCaptureSource Source = SCS_FinalColorLDR)
	{
		TStrongObjectPtr<USceneCaptureComponent2D> Capture(NewObject<USceneCaptureComponent2D>(GetTransientPackage(), NAME_None, RF_Transient));
		Capture->TextureTarget = &Target;
		Capture->CaptureSource = Source;
		Capture->bCaptureEveryFrame = false;
		Capture->bCaptureOnMovement = false;
		Capture->RegisterComponentWithWorld(&World);

		return Capture;
	}

	/** Add an output to Request: the one named Name, or the endpoint's only output when Name is None. */
	FRenderResourceCaptureOutputRequest& AddOutput(FRenderResourceCaptureRequest& Request, FName Name = NAME_None)
	{
		FRenderResourceCaptureOutputRequest& Output = Request.Outputs.AddDefaulted_GetRef();
		Output.Name = Name;

		return Output;
	}

	/** Tick the subsystem and drain render work until Done returns true or TimeoutSeconds pass. Returns whether Done was reached. */
	bool PumpUntil(URenderResourceCaptureSubsystem& Subsystem, TFunctionRef<bool()> Done, double TimeoutSeconds = 10.0)
	{
		const double EndTime = FPlatformTime::Seconds() + TimeoutSeconds;
		while (!Done())
		{
			if (FPlatformTime::Seconds() > EndTime)
			{
				return false;
			}

			Subsystem.Tick(0.0f);
			FlushRenderingCommands();
			FPlatformProcess::Sleep(0.001f);
		}

		return true;
	}

	/** Pump until the result completes. */
	bool WaitForResult(URenderResourceCaptureSubsystem& Subsystem, const URenderResourceCaptureAsyncResult& Result)
	{
		return PumpUntil(Subsystem, [&Result]() { return Result.bIsComplete; });
	}

	/** Pump until no capture is in flight, including abandoned ones whose readback is draining. */
	bool WaitForIdle(URenderResourceCaptureSubsystem& Subsystem)
	{
		return PumpUntil(Subsystem, [&Subsystem]() { return !Subsystem.IsTickable(); });
	}
}

BEGIN_DEFINE_SPEC(FRenderResourceCaptureSubsystemSpec, "System.Renderer.RenderResourceCapture",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

	URenderResourceCaptureSubsystem* Subsystem = nullptr;
	TStrongObjectPtr<UWorld> World;

	/** Tag of the test's temporary console variable values. */
	const FName CVarOverrideTag = TEXT("RenderResourceCaptureSubsystemSpec");
	/** Console variables this test set temporary values for, which AfterEach removes. */
	TArray<IConsoleVariable*> OverriddenCVars;

	/** Set a console variable for this test only. Returns false when a higher-priority setting keeps another value. */
	bool OverrideCVar(const TCHAR* Name, float Value)
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		if (!TestNotNull(FString::Printf(TEXT("%s exists"), Name), CVar))
		{
			return false;
		}

		CVar->Set(*LexToString(Value), ECVF_SetByTemp, CVarOverrideTag);
		OverriddenCVars.AddUnique(CVar);

		return TestEqual(FString::Printf(TEXT("%s override applies"), Name), CVar->GetFloat(), Value);
	}

	bool OverrideRetainedOutputBytes(int64 Value)
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RenderResourceCapture.MaxRetainedOutputBytes"));
		if (!TestNotNull(TEXT("Retained output byte CVar exists"), CVar))
		{
			return false;
		}
		const FString Text = LexToString(Value);
		CVar->Set(*Text, ECVF_SetByTemp, CVarOverrideTag);
		OverriddenCVars.AddUnique(CVar);
		const bool bApplied = TestEqual(TEXT("Byte override applies exactly"), CVar->GetString(), Text);
		const bool bAtTempPriority = TestEqual(TEXT("Byte override is active at ECVF_SetByTemp"),
			EConsoleVariableFlags(CVar->GetFlags() & ECVF_SetByMask), ECVF_SetByTemp);
		return bApplied && bAtTempPriority;
	}

	/** Remove the test's temporary console variable values, restoring the previous ones. */
	void RestoreCVars()
	{
		for (IConsoleVariable* CVar : OverriddenCVars)
		{
			CVar->Unset(ECVF_SetByTemp, CVarOverrideTag);
		}

		OverriddenCVars.Reset();
	}

	/** Test that Result completed with exactly this error message. */
	void TestFailedWith(const FString& What, const URenderResourceCaptureAsyncResult* Result, const FString& ExpectedError)
	{
		if (TestNotNull(What + TEXT(": result"), Result))
		{
			TestTrue(What + TEXT(": complete"), Result->bIsComplete);
			TestEqual(What + TEXT(": error"), Result->Error, ExpectedError);
		}
	}

	/** Test that Result completed with an error whose message starts with this result code, such as "[NotFound]". */
	void TestFailedWithCode(const FString& What, const URenderResourceCaptureAsyncResult* Result, const FString& ExpectedCode)
	{
		if (TestNotNull(What + TEXT(": result"), Result))
		{
			TestTrue(What + TEXT(": complete"), Result->bIsComplete);
			TestTrue(FString::Printf(TEXT("%s: error \"%s\" starts with %s"), *What, *Result->Error, *ExpectedCode), Result->Error.StartsWith(ExpectedCode));
		}
	}

	/** Start a capture of the test world's next render into Target, which the test schedules. */
	URenderResourceCaptureAsyncResult* CaptureTarget(UTextureRenderTarget2D* Target, const FRenderResourceCaptureRequest& Request)
	{
		return UE::RenderResourceCapture::Private::FTestAccess::CaptureRenderTarget(*Subsystem, World.Get(), Target, Request);
	}

	/** Start a render-target capture of Target, render Target once, and wait for the result. */
	TStrongObjectPtr<URenderResourceCaptureAsyncResult> CaptureRendered(UTextureRenderTarget2D& Target, const FRenderResourceCaptureRequest& Request,
		ESceneCaptureSource Source = SCS_FinalColorLDR)
	{
		TStrongObjectPtr<USceneCaptureComponent2D> SceneCapture = UE::RenderResourceCapture::Private::Tests::CreateSceneCapture(*World, Target, Source);
		TStrongObjectPtr<URenderResourceCaptureAsyncResult> Result(CaptureTarget(&Target, Request));
		SceneCapture->CaptureScene();
		TestTrue(TEXT("Result completes"), UE::RenderResourceCapture::Private::Tests::WaitForResult(*Subsystem, *Result));
		SceneCapture->UnregisterComponent();

		return Result;
	}

	/** Check a successful single-output capture before inspecting its output. */
	const FRenderResourceCaptureOutput* TestCaptureOutput(const URenderResourceCaptureAsyncResult& Result)
	{
		if (!TestTrue(FString::Printf(TEXT("Capture succeeds: %s"), *Result.Error), Result.Error.IsEmpty())
			|| !TestEqual(TEXT("One output"), Result.Value.Outputs.Num(), 1))
		{
			return nullptr;
		}
		return &Result.Value.Outputs[0];
	}

END_DEFINE_SPEC(FRenderResourceCaptureSubsystemSpec)

void FRenderResourceCaptureSubsystemSpec::Define()
{
	using namespace UE::RenderResourceCapture::Private::Tests;

	BeforeEach([this]()
	{
		Subsystem = GEngine ? GEngine->GetEngineSubsystem<URenderResourceCaptureSubsystem>() : nullptr;
		if (TestNotNull(TEXT("Render resource capture subsystem"), Subsystem))
		{
			TestTrue(TEXT("No capture in flight before the test"), WaitForIdle(*Subsystem));
		}

		World = CreateTestWorld();
	});

	AfterEach([this]()
	{
		if (Subsystem)
		{
			TestTrue(TEXT("Every capture drains after the test"), WaitForIdle(*Subsystem));
		}

		RestoreCVars();
		DestroyTestWorld(World);
		Subsystem = nullptr;
	});

	Describe(TEXT("Toolset integration"), [this]()
	{
		It(TEXT("registers the shared API and dispatches on the live subsystem"), [this]()
		{
			if (!Subsystem)
			{
				return;
			}
			const URenderResourceCaptureSubsystem* Defaults = GetDefault<URenderResourceCaptureSubsystem>();
			TestTrue(TEXT("Uses instance dispatch"), Defaults->UsesInstanceDispatch());
			TestTrue(TEXT("Dispatch target is the live subsystem"), Defaults->ResolveToolDispatchTarget() == Subsystem);
			TestTrue(TEXT("Registered at plugin startup"), UToolsetRegistry::IsToolsetClassRegistered(URenderResourceCaptureSubsystem::StaticClass()));
			const FString Schema = UToolsetRegistry::GetToolsetJsonSchema(URenderResourceCaptureSubsystem::StaticClass());
			TestTrue(TEXT("File capture is advertised"), Schema.Contains(TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem.CaptureToFiles\"")));
			TestTrue(TEXT("Limits query is advertised"), Schema.Contains(TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem.GetCaptureLimits\"")));
			TestTrue(TEXT("Limits setter is advertised"), Schema.Contains(TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem.SetCaptureLimits\"")));
			TestFalse(TEXT("Inline capture is not advertised"), Schema.Contains(TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem.Capture\"")));

			TStrongObjectPtr<UAsyncFunctionResultString> Result(UToolsetRegistry::ExecuteTool(
				TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem"), TEXT("GetFileDirectory"), TEXT("{}")));
			if (TestNotNull(TEXT("Tool result"), Result.Get()))
			{
				TestTrue(TEXT("Tool completes"), PumpUntil(*Subsystem, [&Result]() { return Result->bIsComplete; }));
				TestTrue(TEXT("Tool succeeds"), Result->Error.IsEmpty());
				TestTrue(TEXT("Tool returns the capture directory"), Result->Value.Contains(TEXT("RenderResourceCaptures")));
			}
		});

		It(TEXT("sets the byte limit through MCP and rejects invalid inputs without changes"), [this]()
		{
			if (!OverrideRetainedOutputBytes(1024 * 1024))
			{
				return;
			}
			TStrongObjectPtr<UAsyncFunctionResultString> Result(UToolsetRegistry::ExecuteTool(
				TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem"), TEXT("SetCaptureLimits"),
				TEXT("{\"maxRetainedOutputBytes\":3221225473}")));
			if (TestNotNull(TEXT("Setter result"), Result.Get()))
			{
				TestTrue(TEXT("Setter completes"), PumpUntil(*Subsystem, [&Result]() { return Result->bIsComplete; }));
				TestTrue(TEXT("Setter succeeds"), Result->Error.IsEmpty());
				TestEqual(TEXT("Setter returns exact scalar byte limit"), Result->Value.TrimStartAndEnd(), FString(TEXT("{\"returnValue\":3221225473}")));
			}
			const int64 Limits = Subsystem->GetCaptureLimits();
			TestEqual(TEXT("MCP sets exact 64-bit byte limit"), Limits, int64(3221225473));
			TStrongObjectPtr<UAsyncFunctionResultString> Invalid(UToolsetRegistry::ExecuteTool(
				TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem"), TEXT("SetCaptureLimits"),
				TEXT("{\"maxRetainedOutputBytes\":-1}")));
			if (TestNotNull(TEXT("Invalid setter result"), Invalid.Get()))
			{
				TestTrue(TEXT("Invalid setter completes"), PumpUntil(*Subsystem, [&Invalid]() { return Invalid->bIsComplete; }));
				TestTrue(TEXT("Validation error reaches MCP"), Invalid->Error.Contains(TEXT("[BadRequest]")));
			}
			TestEqual(TEXT("Invalid input leaves byte limit unchanged"), Subsystem->GetCaptureLimits(), Limits);
		});

		It(TEXT("resolves a world argument and propagates asynchronous capture errors"), [this]()
		{
			if (!Subsystem || !World)
			{
				return;
			}
			const TCHAR* AccessInputs[] = { TEXT(""), TEXT("\"acceptedAccess\":\"Private\",") };
			for (const TCHAR* AccessInput : AccessInputs)
			{
				const FString JsonInput = FString::Printf(TEXT("{\"world\":{\"refPath\":\"%s\"},\"request\":{%s\"outputs\":[{\"filePath\":\"Capture.bin\"}]}}"), *World->GetPathName(), AccessInput);
				TStrongObjectPtr<UAsyncFunctionResultString> Result(UToolsetRegistry::ExecuteTool(
					TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem"), TEXT("CaptureToFiles"), JsonInput));
				if (TestNotNull(TEXT("Tool result"), Result.Get()))
				{
					TestTrue(TEXT("Tool completes"), PumpUntil(*Subsystem, [&Result]() { return Result->bIsComplete; }));
					FRenderResourceCaptureRequest Request;
					Request.AcceptedAccess = *AccessInput ? ERenderEndpointAccess::Private : ERenderEndpointAccess::Public;
					AddOutput(Request).FilePath = TEXT("Capture.bin");
					const TStrongObjectPtr<URenderResourceCaptureAsyncResult> DirectResult(Subsystem->CaptureToFiles(World.Get(), Request));
					TestFalse(TEXT("World without a game viewport fails"), DirectResult->Error.IsEmpty());
					TestTrue(TEXT("The native capture error reaches MCP"), Result->Error.Contains(DirectResult->Error));
				}
			}
		});

		It(TEXT("rejects inline outputs through the file capture tool"), [this]()
		{
			if (!Subsystem || !World)
			{
				return;
			}
			const FString ExpectedError = TEXT("[BadRequest] CaptureToFiles requires at least one output and a FilePath for every output.");
			FRenderResourceCaptureRequest Request;
			TestFailedWith(TEXT("Implicit inline output"), Subsystem->CaptureToFiles(nullptr, Request), ExpectedError);
			AddOutput(Request);
			TestFailedWith(TEXT("Explicit inline output"), Subsystem->CaptureToFiles(nullptr, Request), ExpectedError);
			AddOutput(Request, TEXT("Depth")).FilePath = TEXT("Depth.bin");
			TestFailedWith(TEXT("Mixed file and inline outputs"), Subsystem->CaptureToFiles(nullptr, Request), ExpectedError);

			const FString JsonInput = FString::Printf(TEXT("{\"world\":{\"refPath\":\"%s\"},\"request\":{}}"), *World->GetPathName());
			TStrongObjectPtr<UAsyncFunctionResultString> Result(UToolsetRegistry::ExecuteTool(
				TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem"), TEXT("CaptureToFiles"), JsonInput));
			if (TestNotNull(TEXT("Tool result"), Result.Get()))
			{
				TestTrue(TEXT("Tool completes"), PumpUntil(*Subsystem, [&Result]() { return Result->bIsComplete; }));
				TestTrue(TEXT("File requirement reaches MCP"), Result->Error.Contains(ExpectedError));
			}
		});

		LatentIt(TEXT("lists private endpoints through MCP"), [this](const FDoneDelegate& Done)
		{
			if (!Subsystem->IsEndpointDiscoverySupported())
			{
				AddInfo(TEXT("Endpoint discovery is disabled in this build."));
				Done.Execute();
				return;
			}

			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<USceneCaptureComponent2D> SceneCapture = CreateSceneCapture(*World, *Target);
			TStrongObjectPtr<UAsyncFunctionResultString> Result(UToolsetRegistry::ExecuteTool(
				TEXT("SceneCaptureToolset.RenderResourceCaptureSubsystem"), TEXT("ListEndpoints"), TEXT("{\"acceptedAccess\":\"Private\"}")));
			const double StartTime = FPlatformTime::Seconds();
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this, Done, SceneCapture, Result, StartTime](float)
			{
				SceneCapture->CaptureScene();
				Subsystem->Tick(0.0f);
				if (!Result->bIsComplete && FPlatformTime::Seconds() - StartTime < 10.0)
				{
					return true;
				}
				TestTrue(TEXT("MCP listing completes"), Result->bIsComplete);
				TestTrue(TEXT("MCP listing succeeds"), Result->Error.IsEmpty());
				TestTrue(TEXT("Private depth endpoint is discoverable"), Result->Value.Contains(TEXT("RDG.Texture.SceneDepthZ")));
				SceneCapture->UnregisterComponent();
				Done.Execute();
				return false;
			}));
		});
	});

	Describe(TEXT("Request validation"), [this]()
	{
		It(TEXT("rejects an invalid endpoint discovery access level"), [this]()
		{
			TStrongObjectPtr<URenderResourceCaptureEndpointsAsyncResult> Result(
				Subsystem->ListEndpoints(static_cast<ERenderEndpointAccess>(255)));
			TestTrue(TEXT("Listing completes"), Result->bIsComplete);
			TestEqual(TEXT("Invalid discovery access error"), Result->Error,
				FString(TEXT("[BadRequest] AcceptedAccess must be Public, Internal, or Private.")));
		});

		It(TEXT("rejects each invalid setting with its reason"), [this]()
		{
			struct FCase
			{
				const TCHAR* Name;
				TFunction<void(FRenderResourceCaptureRequest&)> Edit;
				const TCHAR* ExpectedError;
			};

			const FCase Cases[] =
			{
				{ TEXT("Invalid access level"), [](FRenderResourceCaptureRequest& R) { R.AcceptedAccess = static_cast<ERenderEndpointAccess>(255); },
					TEXT("[BadRequest] AcceptedAccess must be Public, Internal, or Private.") },
				{ TEXT("Unnamed endpoint"), [](FRenderResourceCaptureRequest& R) { R.Endpoint = NAME_None; },
					TEXT("[BadRequest] Endpoint must be named, and ViewIndex must be nonnegative.") },
				{ TEXT("Negative view index"), [](FRenderResourceCaptureRequest& R) { R.ViewIndex = -1; },
					TEXT("[BadRequest] Endpoint must be named, and ViewIndex must be nonnegative.") },
				{ TEXT("Empty crop"), [](FRenderResourceCaptureRequest& R) { AddOutput(R).Texture.CropMin = FVector2D(0.5, 0.5); R.Outputs[0].Texture.CropMax = FVector2D(0.5, 1.0); },
					TEXT("[BadRequest] Crop must be finite, nonempty, and inside normalized [0, 1] output coordinates.") },
				{ TEXT("Crop outside the output"), [](FRenderResourceCaptureRequest& R) { AddOutput(R).Texture.CropMax = FVector2D(1.5, 1.0); },
					TEXT("[BadRequest] Crop must be finite, nonempty, and inside normalized [0, 1] output coordinates.") },
				{ TEXT("Zero scale"), [](FRenderResourceCaptureRequest& R) { AddOutput(R).Texture.Scale = 0.0f; },
					TEXT("[BadRequest] Scale must be finite and in (0, 1].") },
				{ TEXT("Scale above 1"), [](FRenderResourceCaptureRequest& R) { AddOutput(R).Texture.Scale = 1024.0f; },
					TEXT("[BadRequest] Scale must be finite and in (0, 1].") },
				{ TEXT("Unsupported file extension"), [](FRenderResourceCaptureRequest& R) { AddOutput(R).FilePath = TEXT("RenderResourceCaptureTests/Capture.jpg"); },
					TEXT("[BadRequest] FilePath must name a .bin, .png, or .exr file.") },
				{ TEXT("Output requested twice"), [](FRenderResourceCaptureRequest& R) { AddOutput(R, TEXT("Color")); AddOutput(R, TEXT("Color")); },
					TEXT("[BadRequest] Output Color is requested more than once.") },
				{ TEXT("Unnamed output among named ones"), [](FRenderResourceCaptureRequest& R) { AddOutput(R); AddOutput(R, TEXT("Color")); },
					TEXT("[BadRequest] An unnamed output selects the endpoint's only output, so it must be the only output requested.") },
			};

			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			for (const FCase& Case : Cases)
			{
				FRenderResourceCaptureRequest Request;
				Case.Edit(Request);
				TestFailedWith(Case.Name, CaptureTarget(Target.Get(), Request), Case.ExpectedError);
			}
		});

		It(TEXT("rejects a file path that is absolute or leaves the capture directory"), [this]()
		{
			const FString Directory = Subsystem->GetFileDirectory();
			TestTrue(TEXT("Capture directory is Saved/RenderResourceCaptures"), Directory.EndsWith(TEXT("Saved/RenderResourceCaptures")));

			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();

			FRenderResourceCaptureRequest Absolute;
			AddOutput(Absolute).FilePath = Directory / TEXT("Absolute.bin");
			TestFailedWith(TEXT("Absolute path"), CaptureTarget(Target.Get(), Absolute),
				FString::Printf(TEXT("[BadRequest] FilePath must be relative to %s."), *Directory));

			FRenderResourceCaptureRequest Escaping;
			AddOutput(Escaping).FilePath = TEXT("../Outside.bin");
			TestFailedWith(TEXT("Path above the capture directory"), CaptureTarget(Target.Get(), Escaping),
				FString::Printf(TEXT("[BadRequest] FilePath must stay inside %s."), *Directory));

			FRenderResourceCaptureRequest SameFile;
			AddOutput(SameFile, TEXT("Color")).FilePath = TEXT("Same.bin");
			AddOutput(SameFile, TEXT("Depth")).FilePath = TEXT("same.BIN");
			TestFailedWith(TEXT("Two outputs, one file"), CaptureTarget(Target.Get(), SameFile),
				FString::Printf(TEXT("[BadRequest] Outputs must write to different files; %s is named more than once."), *(Directory / TEXT("same.BIN"))));
		});
	});

	Describe(TEXT("Starting a capture"), [this]()
	{
		It(TEXT("sets the exact byte limit through the native API and existing CVar"), [this]()
		{
			if (!OverrideRetainedOutputBytes(1024 * 1024))
			{
				return;
			}
			IConsoleVariable* ByteCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RenderResourceCapture.MaxRetainedOutputBytes"));
			const int64 Limits = Subsystem->SetCaptureLimits(MAX_int64);
			TestEqual(TEXT("Setter returns exact 64-bit maximum"), Limits, MAX_int64);
			TestEqual(TEXT("Getter preserves exact 64-bit maximum"), Subsystem->GetCaptureLimits(), MAX_int64);
			TestEqual(TEXT("Setter updates byte CVar"), ByteCVar->GetString(), LexToString(MAX_int64));
			const int64 Disabled = Subsystem->SetCaptureLimits(0);
			TestEqual(TEXT("Zero disables output admission"), Disabled, int64(0));
			const TPair<const TCHAR*, int64> CVarCases[] = {
				{ TEXT("4096"), 4096 },
				{ TEXT(" +4096 "), 4096 },
				{ TEXT("-1"), 0 },
				{ TEXT("9223372036854775808"), 0 },
				{ TEXT("-9223372036854775809"), 0 },
				{ TEXT("4096junk"), 0 },
				{ TEXT(""), 0 },
				{ TEXT("+"), 0 }
			};
			for (const auto& Case : CVarCases)
			{
				// Reset to a nonzero limit before each invalid/zero case so it proves the case actively disables admission.
				if (Case.Value == 0)
				{
					ByteCVar->ReplaceCurrentPriorityAndTag(TEXT("4096"));
					TestEqual(TEXT("Baseline nonzero limit applied"), Subsystem->GetCaptureLimits(), int64(4096));
				}
				ByteCVar->ReplaceCurrentPriorityAndTag(Case.Key);
				TestEqual(FString::Printf(TEXT("CVar value '%s'"), Case.Key), Subsystem->GetCaptureLimits(), Case.Value);
			}
		});

		It(TEXT("rejects the byte limit and recovers after responses release"), [this]()
		{
			if (!OverrideRetainedOutputBytes(1))
			{
				return;
			}
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			for (int64 Limit : { int64(0), int64(1) })
			{
				Subsystem->SetCaptureLimits(Limit);
				TStrongObjectPtr<URenderResourceCaptureAsyncResult> Rejected = CaptureRendered(*Target, FRenderResourceCaptureRequest());
				TestFailedWithCode(TEXT("Byte budget"), Rejected.Get(), TEXT("[Unavailable]"));
				TestTrue(TEXT("Error identifies estimated-byte limit"), Rejected->Error.Contains(TEXT("estimated-byte")));
				TestTrue(TEXT("Oversized charge cannot wait"), Rejected->Error.Contains(TEXT("waiting cannot")));
				TestTrue(TEXT("Rejection drains"), WaitForIdle(*Subsystem));
			}
			uint64 TargetBytes = 0;
			FTextureResource* TargetResource = Target->GetResource();
			FRHITexture* TargetTextureRHI = TargetResource ? TargetResource->GetTextureRHI().GetReference() : nullptr;
			if (TestNotNull(TEXT("Target has RHI texture"), TargetTextureRHI))
			{
				TestTrue(TEXT("Target texture estimate succeeds"),
					UE::Renderer::Requests::FOutputResourceBudget::EstimateTextureBytes(TargetTextureRHI->GetDesc(), TargetBytes));
			}
			Subsystem->SetCaptureLimits(int64(TargetBytes));
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Next = CaptureRendered(*Target, FRenderResourceCaptureRequest());
			TestCaptureOutput(*Next);
			TestTrue(TEXT("Successful capture releases allowance"), WaitForIdle(*Subsystem));
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Reused = CaptureRendered(*Target, FRenderResourceCaptureRequest());
			TestCaptureOutput(*Reused);
			TestTrue(TEXT("Reused allowance drains"), WaitForIdle(*Subsystem));
		});

		It(TEXT("fails a game-viewport capture of a world without a game viewport"), [this]()
		{
			TestFailedWith(TEXT("Editor preview world"), Subsystem->Capture(World.Get(), FRenderResourceCaptureRequest()),
				TEXT("[Unavailable] World has no live Game/PIE viewport."));
		});

		It(TEXT("lets a completion callback start a capture"), [this]()
		{
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<USceneCaptureComponent2D> SceneCapture = CreateSceneCapture(*World, *Target);
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> First(CaptureTarget(Target.Get(), FRenderResourceCaptureRequest()));
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Next;

			// The handler's future resolves inside the completion broadcast, so its continuation runs as a completion callback.
			TStrongObjectPtr<UAsyncFunctionResultFutureHandler> Handler = UAsyncFunctionResultFutureHandler::Create(First.Get());
			Handler->GetValueAsJson().Then([this, &First, &Next, &Target](auto)
			{
				if (First->bIsComplete && !Next)
				{
					Next.Reset(CaptureTarget(Target.Get(), FRenderResourceCaptureRequest()));
				}
			});

			SceneCapture->CaptureScene();
			TestTrue(TEXT("First capture completes"), WaitForResult(*Subsystem, *First));
			Handler->Unsubscribe();
			SceneCapture->UnregisterComponent();
			TestTrue(FString::Printf(TEXT("First capture succeeds (error: \"%s\")"), *First->Error), First->Error.IsEmpty());

			if (TestNotNull(TEXT("The callback started the next capture"), Next.Get()))
			{
				TestFalse(FString::Printf(TEXT("The next capture is pending (error: \"%s\")"), *Next->Error), Next->bIsComplete);
				Next->SetError(TEXT("Stopped by the test."));
			}
		});

	});

	Describe(TEXT("Render-target capture"), [this]()
	{
		It(TEXT("captures a private RDG texture only when private access is accepted"), [this]()
		{
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			FRenderResourceCaptureRequest Request;
			Request.Endpoint = FName("RDG.Texture.SceneDepthZ");
			AddOutput(Request, FName("Texture"));

			TestTrue(TEXT("Default access is public"), Request.AcceptedAccess == ERenderEndpointAccess::Public);
			TestFailedWithCode(TEXT("Public access"), CaptureRendered(*Target, Request).Get(), TEXT("[NotFound]"));
			Request.AcceptedAccess = ERenderEndpointAccess::Private;
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Result = CaptureRendered(*Target, Request);
			if (const FRenderResourceCaptureOutput* Output = TestCaptureOutput(*Result))
			{
				TestTrue(TEXT("Depth copied as float"), Output->Texture.Format == PF_R32_FLOAT);
				TestTrue(TEXT("Readback contains pixels"), Output->Data.Num() > 0);
			}
		});

		It(TEXT("returns the final color of the next render into the target"), [this]()
		{
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Result = CaptureRendered(*Target, FRenderResourceCaptureRequest());
			const FRenderResourceCaptureOutput* Captured = TestCaptureOutput(*Result);
			if (!Captured)
			{
				return;
			}

			TestTrue(TEXT("Frame number is set"), Result->Value.FrameNumber >= 0);
			const FRenderResourceCaptureOutput& Output = *Captured;
			const FRenderResourceCaptureTexture& Texture = Output.Texture;
			TestEqual(TEXT("Output name"), Output.Name, FName(TEXT("Color")));
			TestTrue(TEXT("Output is a texture"), Output.Kind == ERenderResourceCaptureOutputKind::Texture);
			TestEqual(TEXT("Size"), Texture.Size, FIntPoint(TargetSize, TargetSize));
			TestEqual(TEXT("Pixel format"), Texture.PixelFormat, FString(TEXT("B8G8R8A8")));
			TestEqual(TEXT("Pixel format enum"), Texture.Format.GetValue(), PF_B8G8R8A8);
			TestEqual(TEXT("Row stride"), Texture.RowStrideBytes, TargetSize * 4);
			TestEqual(TEXT("Data size"), Output.Data.Num(), TargetSize * TargetSize * 4);
			TestEqual(TEXT("Crop min"), Texture.CropMin, FVector2D::ZeroVector);
			TestEqual(TEXT("Crop max"), Texture.CropMax, FVector2D::UnitVector);
			TestEqual(TEXT("Scale"), Texture.Scale, 1.0f);
			TestTrue(TEXT("No file without a FilePath"), Output.FilePath.IsEmpty());
		});

		It(TEXT("applies the requested crop and scale"), [this]()
		{
			FRenderResourceCaptureRequest Request;
			FRenderResourceCaptureTextureRequest& Transform = AddOutput(Request).Texture;
			Transform.CropMin = FVector2D(0.5, 0.5);
			Transform.CropMax = FVector2D(1.0, 1.0);
			Transform.Scale = 0.5f;

			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Result = CaptureRendered(*Target, Request);
			const FRenderResourceCaptureOutput* Captured = TestCaptureOutput(*Result);
			if (!Captured)
			{
				return;
			}

			const FRenderResourceCaptureOutput& Output = *Captured;
			const FRenderResourceCaptureTexture& Texture = Output.Texture;
			TestEqual(TEXT("Size of the cropped, half-scale quarter"), Texture.Size, FIntPoint(TargetSize / 4, TargetSize / 4));
			TestEqual(TEXT("Crop min"), Texture.CropMin, Transform.CropMin);
			TestEqual(TEXT("Crop max"), Texture.CropMax, Transform.CropMax);
			TestEqual(TEXT("Scale"), Texture.Scale, Transform.Scale);
			TestEqual(TEXT("Data size"), Output.Data.Num(), Texture.RowStrideBytes * Texture.Size.Y);
		});

		It(TEXT("serves multiple concurrent FinalColor captures from a single render"), [this]()
		{
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<USceneCaptureComponent2D> SceneCapture = CreateSceneCapture(*World, *Target);

			const float Scales[] = { 0.25f, 0.25f, 0.25f, 0.5f };
			TArray<TStrongObjectPtr<URenderResourceCaptureAsyncResult>> Results;
			Results.Reserve(UE_ARRAY_COUNT(Scales));
			for (float Scale : Scales)
			{
				FRenderResourceCaptureRequest Request;
				AddOutput(Request).Texture.Scale = Scale;
				Results.Emplace(CaptureTarget(Target.Get(), Request));
			}

			SceneCapture->CaptureScene();
			for (const TStrongObjectPtr<URenderResourceCaptureAsyncResult>& Result : Results)
			{
				TestTrue(TEXT("Concurrent capture completes"), WaitForResult(*Subsystem, *Result));
			}
			SceneCapture->UnregisterComponent();

			const int64 ExpectedFrame = Results[0]->Value.FrameNumber;
			for (int32 Index = 0; Index < Results.Num(); ++Index)
			{
				if (const FRenderResourceCaptureOutput* Output = TestCaptureOutput(*Results[Index]))
				{
					const int32 ExpectedExtent = FMath::RoundToInt32(TargetSize * Scales[Index]);
					TestEqual(TEXT("Same rendered frame"), Results[Index]->Value.FrameNumber, ExpectedFrame);
					TestEqual(TEXT("Requested scale"), Output->Texture.Scale, Scales[Index]);
					TestEqual(TEXT("Requested size"), Output->Texture.Size, FIntPoint(ExpectedExtent, ExpectedExtent));
				}
			}
		});

		It(TEXT("fails when the render does not resolve the scene into its output"), [this]()
		{
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TestFailedWith(TEXT("Scene color source"), CaptureRendered(*Target, FRenderResourceCaptureRequest(), SCS_SceneColorHDR).Get(),
				TEXT("[Unavailable] This render doesn't resolve the scene into its view family output."));
		});

		It(TEXT("fails for an endpoint the render does not offer"), [this]()
		{
			FRenderResourceCaptureRequest Request;
			Request.Endpoint = TEXT("RenderResourceCaptureTest.Missing");

			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TestFailedWithCode(TEXT("Unknown endpoint"), CaptureRendered(*Target, Request).Get(), TEXT("[NotFound]"));
		});

		It(TEXT("fails when any requested output is one the endpoint does not produce"), [this]()
		{
			FRenderResourceCaptureRequest Request;
			AddOutput(Request, TEXT("Color"));
			AddOutput(Request, TEXT("RenderResourceCaptureTest.Missing"));

			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TestFailedWith(TEXT("Unknown output"), CaptureRendered(*Target, Request).Get(),
				TEXT("[BadRequest] FinalColor has no output RenderResourceCaptureTest.Missing; it returned Color."));
		});

		It(TEXT("ignores renders into other targets and fails at the deadline"), [this]()
		{
			if (!OverrideCVar(TEXT("r.RenderResourceCapture.TimeoutSeconds"), 0.5f))
			{
				return;
			}

			FRenderResourceCaptureRequest Request;
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<UTextureRenderTarget2D> OtherTarget = CreateTarget();
			TStrongObjectPtr<USceneCaptureComponent2D> OtherCapture = CreateSceneCapture(*World, *OtherTarget);

			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Result(CaptureTarget(Target.Get(), Request));
			OtherCapture->CaptureScene();
			TestTrue(TEXT("Result completes"), WaitForResult(*Subsystem, *Result));
			OtherCapture->UnregisterComponent();

			TestFailedWith(TEXT("Render into another target"), Result.Get(),
				TEXT("[Unavailable] No matching render/readback completed before the deadline. Ensure the source is rendering."));
		});
	});

	Describe(TEXT("Ending a capture early"), [this]()
	{
		It(TEXT("fails when the caller cancels"), [this]()
		{
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Result(CaptureTarget(Target.Get(), FRenderResourceCaptureRequest()));

			UE::AsyncFunctionResult::FCancellationSource Source = MakeShared<UE::Tasks::FCancellationToken>();
			UE::AsyncFunctionResult::FAsyncFunctionResultContext Context;
			Context.CancellationToken = Source;
			Result->SetToolCallContext(MoveTemp(Context));
			Source->Cancel();

			TestTrue(TEXT("Result completes"), WaitForResult(*Subsystem, *Result));
			TestFailedWith(TEXT("Cancelled capture"), Result.Get(), TEXT("[Unavailable] Capture was cancelled."));
		});

		It(TEXT("fails when its world is torn down"), [this]()
		{
			TStrongObjectPtr<UTextureRenderTarget2D> Target = CreateTarget();
			TStrongObjectPtr<URenderResourceCaptureAsyncResult> Result(CaptureTarget(Target.Get(), FRenderResourceCaptureRequest()));
			World->BeginTearingDown();

			TestTrue(TEXT("Result completes"), WaitForResult(*Subsystem, *Result));
			TestFailedWith(TEXT("Torn-down world"), Result.Get(), TEXT("[Unavailable] Capture world was destroyed."));
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
