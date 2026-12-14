// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "PlayCheckCameraToolset.h"
#include "PlayCheckCaptureToolset.h"
#include "PlayCheckDriveManager.h"
#include "PlayCheckDriveToolset.h"
#include "PlayCheckPlayers.h"
#include "PlayCheckSessionToolset.h"

#include "Containers/Ticker.h"
#include "Engine/TextureRenderTarget2D.h"
#include "GameFramework/Character.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "InputAction.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "ToolsetRegistry/ToolCallExceptionHandler.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "ToolsetRegistry/UToolsetRegistry.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include <limits>

BEGIN_DEFINE_SPEC(FPlayCheckToolsetSpec,
	"AIAssistant.Toolsets.PlayCheck.PlayCheckToolsetSpec",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	TArray<TStrongObjectPtr<UObject>> OwnedObjects;

	// Each action gets its own package so it is named exactly as asked, which the role matching reads.
	const UInputAction* MakeAction(const TCHAR* Name, const EInputActionValueType ValueType)
	{
		UPackage* const Package = NewObject<UPackage>(nullptr, MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/PlayCheckToolsetTest")), RF_Transient);
		OwnedObjects.Emplace(Package);
		UInputAction* const Action = NewObject<UInputAction>(Package, Name);
		Action->ValueType = ValueType;
		OwnedObjects.Emplace(Action);
		return Action;
	}

	FPlayCheckInputAction MakeMapped(const TCHAR* Name, const EInputActionValueType ValueType, const bool bBound = true)
	{
		FPlayCheckInputAction Mapped;
		Mapped.Action = MakeAction(Name, ValueType);
		Mapped.bBound = bBound;
		return Mapped;
	}

	void TestResolves(const TCHAR* What, const FString& Role, const TArray<FPlayCheckInputAction>& Actions, const FPlayCheckInputAction& Expected)
	{
		FString Error;
		const UInputAction* const Resolved = FPlayCheckDriveManager::ResolveAction(Role, Actions, Error);
		TestEqual(FString::Printf(TEXT("%s: resolves (error: %s)"), What, *Error), Resolved, Expected.Action);
	}

	void TestResolveFails(const TCHAR* What, const FString& Role, const TArray<FPlayCheckInputAction>& Actions, const TCHAR* ExpectedSubstring)
	{
		FString Error;
		const UInputAction* const Resolved = FPlayCheckDriveManager::ResolveAction(Role, Actions, Error);
		TestNull(FString::Printf(TEXT("%s: nothing resolves"), What), Resolved);
		TestTrue(FString::Printf(TEXT("%s: error mentions '%s' (got: %s)"), What, ExpectedSubstring, *Error), Error.Contains(ExpectedSubstring));
	}

	void TestRaises(const TCHAR* What, TFunction<void()> Call, const TCHAR* ExpectedSubstring)
	{
		UE::ToolsetRegistry::FToolCallExceptionHandler Handler;
		Handler.CaptureErrorsIn(MoveTemp(Call));
		TestTrue(FString::Printf(TEXT("%s: error mentions '%s' (got: %s)"), What, ExpectedSubstring, *Handler.GetException()),
			Handler.GetException().Contains(ExpectedSubstring));
	}

END_DEFINE_SPEC(FPlayCheckToolsetSpec)

void FPlayCheckToolsetSpec::Define()
{
	AfterEach([this]()
	{
		OwnedObjects.Reset();
	});

	Describe("Registration", [this]()
	{
		It("registers the capture, camera, drive and session toolsets", [this]()
		{
			TestTrue(TEXT("capture"), UToolsetRegistry::IsToolsetRegistered(TEXT("PlayCheckToolset.PlayCheckCaptureToolset")));
			TestTrue(TEXT("camera"), UToolsetRegistry::IsToolsetRegistered(TEXT("PlayCheckToolset.PlayCheckCameraToolset")));
			TestTrue(TEXT("drive"), UToolsetRegistry::IsToolsetRegistered(TEXT("PlayCheckToolset.PlayCheckDriveToolset")));
			TestTrue(TEXT("session"), UToolsetRegistry::IsToolsetRegistered(TEXT("PlayCheckToolset.PlayCheckSessionToolset")));
		});

		It("adds its line to every connected agent's instructions, naming the skills to load", [this]()
		{
			UE::ToolsetRegistry::FToolsetRegistry* const Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("the toolset registry is loaded"), Registry))
			{
				return;
			}
			const TArray<FString> Instructions = Registry->GatherInstructions();
			const FString* const PlayCheckLine = Instructions.FindByPredicate([](const FString& Instruction) { return Instruction.StartsWith(TEXT("PlayCheck is available")); });
			if (TestNotNull(TEXT("PlayCheck's instruction is gathered"), PlayCheckLine))
			{
				TestTrue(TEXT("it names the skill to load"), PlayCheckLine->Contains(TEXT("skill://PlayCheck/playcheck ")));
				TestTrue(TEXT("it names the hygiene skill"), PlayCheckLine->Contains(TEXT("skill://PlayCheck/playcheck-hygiene ")));
				TestTrue(TEXT("it asks agents sharing the editor to name themselves"), PlayCheckLine->Contains(TEXT("GetSessionStatus")) && PlayCheckLine->Contains(TEXT("owner name")));
				TestEqual(TEXT("it is gathered once"), Instructions.FilterByPredicate([](const FString& Instruction) { return Instruction.StartsWith(TEXT("PlayCheck is available")); }).Num(), 1);
			}
		});

		It("ships the bundles of the skills its instruction names", [this]()
		{
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("PlayCheck"));
			if (!TestTrue(TEXT("the PlayCheck plugin is found"), Plugin.IsValid()))
			{
				return;
			}

			for (const TCHAR* SkillName : { TEXT("playcheck"), TEXT("playcheck-hygiene") })
			{
				const FString SkillFile = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Skills"), SkillName, TEXT("SKILL.md"));
				TestTrue(FString::Printf(TEXT("%s/SKILL.md exists"), SkillName), IFileManager::Get().FileExists(*SkillFile));
			}
		});
	});

	Describe("ListPlayers", [this]()
	{
		It("reports nothing playing, rather than failing, when no play session is live", [this]()
		{
			if (!UE::PlayCheck::ListLivePlayers().IsEmpty())
			{
				AddError(FString::Printf(TEXT("a play session is live (%s) -- run this with no PIE session open"), *UE::PlayCheck::DescribeLivePlayers()));
				return;
			}
			const FPlayCheckPlayerList PlayerList = UPlayCheckSessionToolset::ListPlayers();
			TestFalse(TEXT("bHasPlayWorld"), PlayerList.bHasPlayWorld);
			TestTrue(FString::Printf(TEXT("no players (got %d)"), PlayerList.Players.Num()), PlayerList.Players.IsEmpty());
			TestEqual(TEXT("DefaultPlayer"), PlayerList.DefaultPlayer, static_cast<int32>(INDEX_NONE));
		});
	});

	Describe("ResolveAction", [this]()
	{
		It("matches an action's own name case-insensitively", [this]()
		{
			const TArray<FPlayCheckInputAction> Actions = { MakeMapped(TEXT("IA_Move"), EInputActionValueType::Axis2D) };
			TestResolves(TEXT("own name"), Actions[0].Action->GetName().ToLower(), Actions, Actions[0]);
		});

		It("matches a role to the action named after it without the IA_ prefix", [this]()
		{
			const TArray<FPlayCheckInputAction> Actions = {
				MakeMapped(TEXT("IA_Jump"), EInputActionValueType::Boolean),
				MakeMapped(TEXT("IA_Move"), EInputActionValueType::Axis2D),
			};
			TestResolves(TEXT("move"), TEXT("move"), Actions, Actions[1]);
			TestResolves(TEXT("jump"), TEXT("jump"), Actions, Actions[0]);
		});

		It("prefers the exact stem over a word match, as the third-person template needs", [this]()
		{
			const TArray<FPlayCheckInputAction> Actions = {
				MakeMapped(TEXT("IA_MouseLook"), EInputActionValueType::Axis2D),
				MakeMapped(TEXT("IA_Look"), EInputActionValueType::Axis2D),
			};
			TestResolves(TEXT("look"), TEXT("look"), Actions, Actions[1]);
		});

		It("only matches move and look to axis actions, and jump to a Boolean one", [this]()
		{
			const TArray<FPlayCheckInputAction> Actions = {
				MakeMapped(TEXT("IA_Jump_Height"), EInputActionValueType::Axis1D),
				MakeMapped(TEXT("IA_Jump_Button"), EInputActionValueType::Boolean),
				MakeMapped(TEXT("IA_Look_Toggle"), EInputActionValueType::Boolean),
				MakeMapped(TEXT("IA_Look_Stick"), EInputActionValueType::Axis2D),
			};
			TestResolves(TEXT("jump by word"), TEXT("jump"), Actions, Actions[1]);
			TestResolves(TEXT("look by word"), TEXT("look"), Actions, Actions[3]);
		});

		It("lets a bound action break a tie, and reports an ambiguity it cannot break", [this]()
		{
			const TArray<FPlayCheckInputAction> OneBound = {
				MakeMapped(TEXT("IA_Look_Mouse"), EInputActionValueType::Axis2D, false),
				MakeMapped(TEXT("IA_Look_Stick"), EInputActionValueType::Axis2D, true),
			};
			TestResolves(TEXT("bound wins"), TEXT("look"), OneBound, OneBound[1]);

			const TArray<FPlayCheckInputAction> BothBound = {
				MakeMapped(TEXT("IA_Look_Mouse"), EInputActionValueType::Axis2D),
				MakeMapped(TEXT("IA_Look_Stick"), EInputActionValueType::Axis2D),
			};
			TestResolveFails(TEXT("ambiguous"), TEXT("look"), BothBound, TEXT("ambiguous"));
		});

		It("lists every mapped action when nothing matches", [this]()
		{
			const TArray<FPlayCheckInputAction> Actions = { MakeMapped(TEXT("IA_Move"), EInputActionValueType::Axis2D) };
			TestResolveFails(TEXT("unknown role"), TEXT("fly"), Actions, TEXT("no mapped action matches 'fly'"));
			TestResolveFails(TEXT("lists mapped"), TEXT("fly"), Actions, TEXT("Axis2D"));
		});

		It("points a pawn without Enhanced Input at its keys first, and at DriveDirect only as the fallback", [this]()
		{
			TestResolveFails(TEXT("no mappings, keys"), TEXT("move"), {}, TEXT("HoldKey"));
			TestResolveFails(TEXT("no mappings, fallback"), TEXT("move"), {}, TEXT("DriveDirect"));
		});
	});

	Describe("ValueFromComponents", [this]()
	{
		It("presses a Boolean action on a non-zero X and refuses a zero one", [this]()
		{
			const UInputAction* const Jump = MakeAction(TEXT("IA_Jump"), EInputActionValueType::Boolean);
			FVector Value;
			FString Error;
			TestTrue(TEXT("pressed"), FPlayCheckDriveManager::ValueFromComponents(*Jump, FVector(0.5, 0.0, 0.0), Value, Error));
			TestEqual(TEXT("pressed value"), Value, FVector(1.0, 0.0, 0.0));
			TestFalse(TEXT("zero refused"), FPlayCheckDriveManager::ValueFromComponents(*Jump, FVector::ZeroVector, Value, Error));
			TestTrue(TEXT("zero error"), Error.Contains(TEXT("x != 0")));
		});

		It("refuses a non-zero component the action does not have", [this]()
		{
			const UInputAction* const Move = MakeAction(TEXT("IA_Move"), EInputActionValueType::Axis2D);
			const UInputAction* const Zoom = MakeAction(TEXT("IA_Zoom"), EInputActionValueType::Axis1D);
			FVector Value;
			FString Error;
			TestTrue(TEXT("axis2d xy"), FPlayCheckDriveManager::ValueFromComponents(*Move, FVector(0.0, 1.0, 0.0), Value, Error));
			TestFalse(TEXT("axis2d z"), FPlayCheckDriveManager::ValueFromComponents(*Move, FVector(0.0, 1.0, 1.0), Value, Error));
			TestTrue(TEXT("axis2d z error"), Error.Contains(TEXT("has no z")));
			TestFalse(TEXT("axis1d y"), FPlayCheckDriveManager::ValueFromComponents(*Zoom, FVector(1.0, 1.0, 0.0), Value, Error));
			TestTrue(TEXT("axis1d y error"), Error.Contains(TEXT("has no y")));
			TestFalse(TEXT("nan"), FPlayCheckDriveManager::ValueFromComponents(*Move, FVector(std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0), Value, Error));
			TestTrue(TEXT("nan error"), Error.Contains(TEXT("finite")));
		});
	});

	Describe("ResolveKey", [this]()
	{
		It("resolves a key name case-insensitively to the engine's own key", [this]()
		{
			FKey Key;
			FString Error;
			const bool bResolved = FPlayCheckDriveManager::ResolveKey(TEXT("mousex"), Key, Error);
			TestTrue(FString::Printf(TEXT("mousex resolves (error: %s)"), *Error), bResolved);
			TestTrue(TEXT("MouseX"), Key == EKeys::MouseX);
			TestEqual(TEXT("engine casing"), Key.GetFName().ToString(), FString(TEXT("MouseX")));
			TestTrue(TEXT("SpaceBar resolves"), FPlayCheckDriveManager::ResolveKey(TEXT("SpaceBar"), Key, Error));
			TestTrue(TEXT("SpaceBar"), Key == EKeys::SpaceBar);
		});

		It("refuses a name that is no key, a paired axis, a touch key and AnyKey", [this]()
		{
			FKey Key;
			FString Error;
			TestFalse(TEXT("unknown"), FPlayCheckDriveManager::ResolveKey(TEXT("NotAKey"), Key, Error));
			TestTrue(FString::Printf(TEXT("unknown error (got: %s)"), *Error), Error.Contains(TEXT("is not a key")));
			TestFalse(TEXT("empty"), FPlayCheckDriveManager::ResolveKey(TEXT(""), Key, Error));
			TestFalse(TEXT("Mouse2D"), FPlayCheckDriveManager::ResolveKey(TEXT("Mouse2D"), Key, Error));
			TestTrue(FString::Printf(TEXT("paired axis error names its axis keys (got: %s)"), *Error),
				Error.Contains(TEXT("paired axis")) && Error.Contains(TEXT("MouseX")) && Error.Contains(TEXT("MouseY")));
			TestFalse(TEXT("Tilt"), FPlayCheckDriveManager::ResolveKey(TEXT("Tilt"), Key, Error));
			TestTrue(FString::Printf(TEXT("motion key error (got: %s)"), *Error), Error.Contains(TEXT("carries a vector")));
			TestFalse(TEXT("touch"), FPlayCheckDriveManager::ResolveKey(TEXT("Touch1"), Key, Error));
			TestTrue(FString::Printf(TEXT("touch error (got: %s)"), *Error), Error.Contains(TEXT("touch")));
			TestFalse(TEXT("gesture"), FPlayCheckDriveManager::ResolveKey(TEXT("Gesture_Pinch"), Key, Error));
			TestTrue(FString::Printf(TEXT("gesture error (got: %s)"), *Error), Error.Contains(TEXT("gesture")));
			TestFalse(TEXT("AnyKey"), FPlayCheckDriveManager::ResolveKey(TEXT("AnyKey"), Key, Error));
			TestTrue(FString::Printf(TEXT("AnyKey error (got: %s)"), *Error), Error.Contains(TEXT("stands for every key")));
		});

		It("refuses None, a name with stray whitespace, and a virtual key", [this]()
		{
			FKey Key;
			FString Error;
			TestFalse(TEXT("None"), FPlayCheckDriveManager::ResolveKey(TEXT("None"), Key, Error));
			TestTrue(FString::Printf(TEXT("None error (got: %s)"), *Error), Error.Contains(TEXT("is not a key")));
			TestFalse(TEXT("trailing space"), FPlayCheckDriveManager::ResolveKey(TEXT("W "), Key, Error));
			TestTrue(FString::Printf(TEXT("trailing space error (got: %s)"), *Error), Error.Contains(TEXT("is not a key")));
			TestFalse(TEXT("virtual"), FPlayCheckDriveManager::ResolveKey(EKeys::Virtual_Gamepad_Accept.GetFName().ToString(), Key, Error));
			TestTrue(FString::Printf(TEXT("virtual error (got: %s)"), *Error), Error.Contains(TEXT("virtual key")));
		});
	});

	Describe("KeyValueFromComponents", [this]()
	{
		It("gives an axis key its X, zero and negative included, and presses a button on a non-zero X", [this]()
		{
			FVector Value;
			FString Error;
			TestTrue(TEXT("axis"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::MouseX, FVector(-2.5, 0.0, 0.0), Value, Error));
			TestEqual(TEXT("axis value"), Value, FVector(-2.5, 0.0, 0.0));
			Value = FVector(9.0, 9.0, 9.0);
			TestTrue(TEXT("axis at zero"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::Gamepad_RightX, FVector::ZeroVector, Value, Error));
			TestEqual(TEXT("axis at zero value"), Value, FVector::ZeroVector);
			TestTrue(TEXT("button"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::SpaceBar, FVector(0.3, 0.0, 0.0), Value, Error));
			TestEqual(TEXT("button pressed"), Value, FVector(1.0, 0.0, 0.0));
		});

		It("refuses a button at zero, a Y or Z, a non-finite X and one a float cannot hold", [this]()
		{
			FVector Value;
			FString Error;
			TestFalse(TEXT("button at zero"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::SpaceBar, FVector::ZeroVector, Value, Error));
			TestTrue(TEXT("button error"), Error.Contains(TEXT("x != 0")));
			TestFalse(TEXT("y"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::MouseX, FVector(1.0, 1.0, 0.0), Value, Error));
			TestTrue(TEXT("y error"), Error.Contains(TEXT("one value in x")));
			TestFalse(TEXT("z"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::SpaceBar, FVector(1.0, 0.0, -1.0), Value, Error));
			TestTrue(TEXT("z error"), Error.Contains(TEXT("one value in x")));
			TestFalse(TEXT("nan"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::MouseX, FVector(std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0), Value, Error));
			TestTrue(TEXT("nan error"), Error.Contains(TEXT("finite")));
			TestFalse(TEXT("inf"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::MouseX, FVector(std::numeric_limits<double>::infinity(), 0.0, 0.0), Value, Error));
			TestTrue(TEXT("inf error"), Error.Contains(TEXT("finite")));
			TestFalse(TEXT("huge"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::MouseX, FVector(-1.0e39, 0.0, 0.0), Value, Error));
			TestTrue(FString::Printf(TEXT("huge error (got: %s)"), *Error), Error.Contains(TEXT("fit a float")));
			TestTrue(TEXT("largest float"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::MouseX, FVector(TNumericLimits<float>::Max(), 0.0, 0.0), Value, Error));
		});
	});

	Describe("ValidateBudget", [this]()
	{
		It("needs a positive budget within the ceilings", [this]()
		{
			FString Error;
			TestTrue(TEXT("frames"), FPlayCheckDriveManager::ValidateBudget(TEXT("t"), 0.0, 10, Error));
			TestTrue(TEXT("seconds"), FPlayCheckDriveManager::ValidateBudget(TEXT("t"), 1.5, 0, Error));
			TestFalse(TEXT("neither"), FPlayCheckDriveManager::ValidateBudget(TEXT("t"), 0.0, 0, Error));
			TestFalse(TEXT("negative seconds"), FPlayCheckDriveManager::ValidateBudget(TEXT("t"), -1.0, 10, Error));
			TestFalse(TEXT("negative frames"), FPlayCheckDriveManager::ValidateBudget(TEXT("t"), 0.0, -1, Error));
			TestFalse(TEXT("seconds ceiling"), FPlayCheckDriveManager::ValidateBudget(TEXT("t"), FPlayCheckDriveManager::MaxDriveSeconds + 1.0, 0, Error));
			TestFalse(TEXT("frames ceiling"), FPlayCheckDriveManager::ValidateBudget(TEXT("t"), 0.0, FPlayCheckDriveManager::MaxDriveFrames + 1, Error));
		});
	});

	Describe("Tools refuse bad arguments by name", [this]()
	{
		It("refuses a staged shot with no budget, or a budget past the ceiling", [this]()
		{
			TestRaises(TEXT("no budget"), []() { UPlayCheckCameraToolset::StageCamera(ACharacter::StaticClass(), FVector(-400.0, 0.0, 80.0)); }, TEXT("needs a budget"));
			TestRaises(TEXT("frames ceiling"), []() { UPlayCheckCameraToolset::StageCamera(ACharacter::StaticClass(), FVector(-400.0, 0.0, 80.0), TEXT(""), TEXT(""), 7201); }, TEXT("7200"));
		});

		It("refuses a zero lens value and an orbit past the pole", [this]()
		{
			TestRaises(TEXT("zero fov"), []() { UPlayCheckCameraToolset::SetLens(0.0); }, TEXT("must not be 0"));
			TestRaises(TEXT("elevation"), []() { UPlayCheckCameraToolset::OrbitSubject(300.0, 0.0, 90.0); }, TEXT("89"));
			TestRaises(TEXT("radius"), []() { UPlayCheckCameraToolset::OrbitSubject(0.0, 0.0); }, TEXT("greater than 0"));
		});

		It("refuses a capture image outside the capture directory", [this]()
		{
			TestRaises(TEXT("outside root"), []() { UPlayCheckCaptureToolset::GetCaptureImage(TEXT("C:/Windows/win.ini")); }, TEXT("not under the capture directory"));
			TestRaises(TEXT("escape"), []() { UPlayCheckCaptureToolset::GetCaptureImage(FPaths::ProjectSavedDir() / TEXT("Capture/../Config/x.png")); }, TEXT("not under the capture directory"));
		});

		It("refuses a drive budget and an animation debug name it does not know", [this]()
		{
			TestRaises(TEXT("hold budget"), []() { UPlayCheckDriveToolset::HoldInput(TEXT("move"), FVector(0.0, 1.0, 0.0)); }, TEXT("seconds > 0"));
			TestRaises(TEXT("key budget"), []() { UPlayCheckDriveToolset::HoldKey(TEXT("MouseX"), 2.0f); }, TEXT("seconds > 0"));
			TestRaises(TEXT("key name"), []() { UPlayCheckDriveToolset::HoldKey(TEXT("NotAKey"), 1.0f, 0.0f, 10); }, TEXT("is not a key"));
			TestRaises(TEXT("button at zero"), []() { UPlayCheckDriveToolset::HoldKey(TEXT("SpaceBar"), 0.0f, 0.0f, 10); }, TEXT("x != 0"));
			TestRaises(TEXT("anim debug"), []() { UPlayCheckDriveToolset::ArmAnimationDebug({ TEXT("Montage") }); }, TEXT("not an animation debug sub-category"));
			TestRaises(TEXT("time dilation"), []() { UPlayCheckDriveToolset::SetTimeDilation(0.0f); }, TEXT("Dilation must be in"));
		});

		It("refuses a player set on a tool that reports one player's facts, and DriveInputs given both input forms or neither", [this]()
		{
			TestRaises(TEXT("one player"), []() { UPlayCheckDriveToolset::ListInputActions(TOptional<TArray<int32>>(TArray<int32>{ 1, 2 })); },
				TEXT("call it once per player"));
			TestRaises(TEXT("both input forms"), []()
				{
					UPlayCheckDriveToolset::DriveInputs(TOptional<TArray<FPlayCheckDriveInput>>(TArray<FPlayCheckDriveInput>{ FPlayCheckDriveInput() }), 0.0f, 10,
						TOptional<TArray<int32>>(), TOptional<TArray<FPlayCheckPlayerInputs>>(TArray<FPlayCheckPlayerInputs>{ FPlayCheckPlayerInputs() }));
				}, TEXT("not both"));
			TestRaises(TEXT("neither input form"), []() { UPlayCheckDriveToolset::DriveInputs(TOptional<TArray<FPlayCheckDriveInput>>(), 0.0f, 10); },
				TEXT("pass Inputs"));
		});

		It("fails a wait at once rather than leaving it pending", [this]()
		{
			const UPlayCheckFrameAsyncResult* const Frames = UPlayCheckDriveToolset::WaitFrames(0);
			TestTrue(TEXT("frames complete"), Frames->bIsComplete);
			TestTrue(TEXT("frames error"), Frames->Error.Contains(TEXT("1..7200")));
			const UPlayCheckDriveAsyncResult* const Drive = UPlayCheckDriveToolset::WaitForDrive(-1);
			TestTrue(TEXT("drive complete"), Drive->bIsComplete);
			TestTrue(TEXT("drive error"), Drive->Error.Contains(TEXT("No running or recently finished drive")));
		});

		It("fails a screenshot at once for a bad tag, timeout or render target, and with nothing playing", [this]()
		{
			const UPlayCheckScreenshotAsyncResult* const NoTag = UPlayCheckCaptureToolset::Screenshot(TEXT(""));
			TestTrue(FString::Printf(TEXT("empty tag (got: %s)"), *NoTag->Error), NoTag->bIsComplete && NoTag->Error.Contains(TEXT("Tag must not be empty")));
			const UPlayCheckScreenshotAsyncResult* const NoTimeout = UPlayCheckCaptureToolset::Screenshot(TEXT("t"), TOptional<TArray<int32>>(), false, 0.0f);
			TestTrue(FString::Printf(TEXT("zero timeout (got: %s)"), *NoTimeout->Error), NoTimeout->bIsComplete && NoTimeout->Error.Contains(TEXT("TimeoutSeconds must be in")));
			const UPlayCheckScreenshotAsyncResult* const LongTimeout = UPlayCheckCaptureToolset::ScreenshotRenderTarget(TEXT("t"), TEXT("/Engine/X.X"), 61.0f);
			TestTrue(FString::Printf(TEXT("long timeout (got: %s)"), *LongTimeout->Error), LongTimeout->bIsComplete && LongTimeout->Error.Contains(TEXT("TimeoutSeconds must be in")));
			const UPlayCheckScreenshotAsyncResult* const NoObject = UPlayCheckCaptureToolset::ScreenshotRenderTarget(TEXT("t"), TEXT("/Engine/NoSuchPackage.NoSuchTarget"));
			TestTrue(FString::Printf(TEXT("no object (got: %s)"), *NoObject->Error), NoObject->bIsComplete && NoObject->Error.Contains(TEXT("no loaded object has the path")));
			const UPlayCheckScreenshotAsyncResult* const WrongClass = UPlayCheckCaptureToolset::ScreenshotRenderTarget(TEXT("t"), TEXT("/Script/Engine.Actor"));
			TestTrue(FString::Printf(TEXT("wrong class (got: %s)"), *WrongClass->Error), WrongClass->bIsComplete && WrongClass->Error.Contains(TEXT("not a UTextureRenderTarget2D")));
			if (UE::PlayCheck::ListLivePlayers().IsEmpty())
			{
				const UPlayCheckScreenshotAsyncResult* const NotPlaying = UPlayCheckCaptureToolset::Screenshot(TEXT("t"));
				TestTrue(FString::Printf(TEXT("nothing playing (got: %s)"), *NotPlaying->Error), NotPlaying->bIsComplete && NotPlaying->Error.Contains(TEXT("nothing is playing")));
				AddExpectedMessagePlain(TEXT("player 7 is not playing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				const UPlayCheckScreenshotAsyncResult* const NoSuchPlayer = UPlayCheckCaptureToolset::Screenshot(TEXT("t"), TOptional<TArray<int32>>(TArray<int32>{ 7 }));
				TestTrue(FString::Printf(TEXT("no such player (got: %s)"), *NoSuchPlayer->Error), NoSuchPlayer->bIsComplete && NoSuchPlayer->Error.Contains(TEXT("player 7 is not playing")));
			}
		});

		It("fails a stills call at once for a run outside the capture directory", [this]()
		{
			const TOptional<TArray<int32>> FirstFrame(TArray<int32>{ 0 });
			const UPlayCheckStillsAsyncResult* const Outside = UPlayCheckCaptureToolset::ExtractStills(TEXT("C:/Temp"), -1, FirstFrame);
			TestTrue(FString::Printf(TEXT("stills outside the root (got: %s)"), *Outside->Error),
				Outside->bIsComplete && Outside->Error.StartsWith(TEXT("ExtractStills: ")) && Outside->Error.Contains(TEXT("not under the capture directory")));
			const UPlayCheckContactSheetAsyncResult* const SheetOutside = UPlayCheckCaptureToolset::MakeContactSheet(FPaths::ProjectSavedDir() / TEXT("Capture/../Config"));
			TestTrue(FString::Printf(TEXT("a sheet outside the root (got: %s)"), *SheetOutside->Error),
				SheetOutside->bIsComplete && SheetOutside->Error.StartsWith(TEXT("MakeContactSheet: ")) && SheetOutside->Error.Contains(TEXT("not under the capture directory")));
		});

		It("passes the deprecated Stills setting on, and has no setting for the options that went with it", [this]()
		{
			FPlayCheckCaptureOptions Options;
			FPlayCheckCaptureSettings Settings;
			Settings.ApplyTo(Options);
			TestEqual(TEXT("unset keeps None"), Options.Stills, EPlayCheckCaptureStills::None);
			Settings.Stills = EPlayCheckCaptureStills::Sheets;
			Settings.ApplyTo(Options);
			TestEqual(TEXT("Sheets is passed on"), Options.Stills, EPlayCheckCaptureStills::Sheets);
			Settings.Stills.Reset();
			Settings.ApplyTo(Options);
			TestEqual(TEXT("unset keeps what the options held"), Options.Stills, EPlayCheckCaptureStills::Sheets);
			TestNotNull(TEXT("Stills is a setting"), FPlayCheckCaptureSettings::StaticStruct()->FindPropertyByName(TEXT("Stills")));
			for (const TCHAR* const Removed : { TEXT("bTimecode"), TEXT("bCameraTelemetry"), TEXT("SampleEvery"), TEXT("SheetCols"), TEXT("SheetRows"),
				TEXT("TileWidth"), TEXT("TileHeight"), TEXT("OverviewTiles"), TEXT("OverviewTileHeight"), TEXT("OverviewCols") })
			{
				TestNull(FString::Printf(TEXT("%s is not a setting"), Removed), FPlayCheckCaptureSettings::StaticStruct()->FindPropertyByName(Removed));
			}
		});

		It("refuses RemoveClient at once with no play session running", [this]()
		{
			// With a session live it would really take the client out.
			if (!UE::PlayCheck::ListLivePlayers().IsEmpty())
			{
				AddError(FString::Printf(TEXT("a play session is live (%s) -- run this with no PIE session open"), *UE::PlayCheck::DescribeLivePlayers()));
				return;
			}
			FPlayCheckRemoveClientOptions Options;
			Options.Player = 1;
			AddExpectedMessagePlain(TEXT("RemoveClient: refused"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			const UPlayCheckSessionAsyncResult* const Removed = UPlayCheckSessionToolset::RemoveClient(Options);
			TestTrue(TEXT("remove complete"), Removed->bIsComplete);
			TestTrue(FString::Printf(TEXT("remove error names the missing session (got: %s)"), *Removed->Error), Removed->Error.Contains(TEXT("no Play In Editor session is running")));
		});

		It("reports no session and no owner from GetSessionStatus when nothing plays", [this]()
		{
			if (!UE::PlayCheck::ListLivePlayers().IsEmpty())
			{
				AddError(FString::Printf(TEXT("a play session is live (%s) -- run this with no PIE session open"), *UE::PlayCheck::DescribeLivePlayers()));
				return;
			}
			const FPlayCheckSessionStatus Status = UPlayCheckSessionToolset::GetSessionStatus();
			// A play request with no world yet lists no players.
			if (Status.State != EPlayCheckSessionState::None)
			{
				AddError(FString::Printf(TEXT("a play session is %s -- run this with no PIE session open or queued"), *UEnum::GetDisplayValueAsText(Status.State).ToString()));
				return;
			}
			TestFalse(TEXT("bStartedBySession"), Status.bStartedBySession);
			TestTrue(FString::Printf(TEXT("no owner (got '%s')"), *Status.Owner), Status.Owner.IsEmpty() && !Status.bOwnerNamed && Status.StartedUtc.IsEmpty());
			TestFalse(TEXT("bHasPlayWorld"), Status.bHasPlayWorld);
			TestTrue(TEXT("no players"), Status.Players.IsEmpty());
		});

		It("refuses a WaitForCapture whose MaxWaitSeconds is out of range, or whose run is unknown, at once", [this]()
		{
			for (const double MaxWaitSeconds : { -1.0, 240.5, static_cast<double>(std::numeric_limits<float>::quiet_NaN()) })
			{
				const UPlayCheckCaptureAsyncResult* const Waited = UPlayCheckCaptureToolset::WaitForCapture(TOptional<int64>(1), MaxWaitSeconds);
				TestTrue(FString::Printf(TEXT("MaxWaitSeconds %s is refused (got: %s)"), *FString::SanitizeFloat(MaxWaitSeconds), *Waited->Error),
					Waited->bIsComplete && Waited->Error.Contains(TEXT("MaxWaitSeconds must be 0..240")));
			}
			const UPlayCheckCaptureAsyncResult* const Unknown = UPlayCheckCaptureToolset::WaitForCapture(TOptional<int64>(MAX_int64), 0.0);
			TestTrue(FString::Printf(TEXT("an unknown run is refused (got: %s)"), *Unknown->Error),
				Unknown->bIsComplete && Unknown->Error.Contains(TEXT("is neither in flight nor one of the last")));
		});

		It("reports no warm-up from GetCaptureStatus while nothing is filmed", [this]()
		{
			const FPlayCheckCaptureStatus Status = UPlayCheckCaptureToolset::GetCaptureStatus();
			if (Status.ActiveRunToken != 0)
			{
				AddError(FString::Printf(TEXT("run %lld is in flight -- run this with no capture running"), Status.ActiveRunToken));
				return;
			}
			TestFalse(TEXT("bWarmingUp"), Status.bWarmingUp);
			TestEqual(TEXT("WarmupFrames"), Status.WarmupFrames, 0);
			TestEqual(TEXT("WarmupFramesRequested"), Status.WarmupFramesRequested, 0);
		});
	});

	Describe("ScreenshotRenderTarget", [this]()
	{
		LatentIt("writes a live render target under the capture directory, or says nothing can be read back", FTimespan::FromSeconds(90.0),
			[this](const FDoneDelegate& Done)
		{
			const FIntPoint Size(48, 24);
			UTextureRenderTarget2D* const Target = NewObject<UTextureRenderTarget2D>(GetTransientPackage(),
				MakeUniqueObjectName(GetTransientPackage(), UTextureRenderTarget2D::StaticClass(), TEXT("PlayCheckToolsetTestTarget")));
			OwnedObjects.Emplace(Target);
			Target->RenderTargetFormat = RTF_RGBA8;
			Target->ClearColor = FLinearColor(1.0f, 0.0f, 1.0f, 1.0f);
			Target->InitAutoFormat(Size.X, Size.Y);
			Target->UpdateResourceImmediate(/*bClearRenderTarget=*/true);
			UPlayCheckScreenshotAsyncResult* const Result = UPlayCheckCaptureToolset::ScreenshotRenderTarget(TEXT("toolset_spec"), Target->GetPathName());
			OwnedObjects.Emplace(Result);
			// The module's tick completes it on a later engine frame.
			const double DeadlineSeconds = FPlatformTime::Seconds() + 60.0;
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this, Done, Result, Target, Size, DeadlineSeconds](float)
			{
				if (!Result->bIsComplete && FPlatformTime::Seconds() < DeadlineSeconds)
				{
					return true;
				}
				if (!TestTrue(TEXT("the call completes"), Result->bIsComplete))
				{
					Done.Execute();
					return false;
				}
				if (!FApp::CanEverRender())
				{
					TestTrue(FString::Printf(TEXT("with no RHI to read back the tool says so (got: %s)"), *Result->Error),
						Result->Error.StartsWith(TEXT("ScreenshotRenderTarget: ")) && Result->Error.Contains(TEXT("the null RHI reads nothing back")));
					Done.Execute();
					return false;
				}
				if (TestTrue(FString::Printf(TEXT("the render target is written (got: %s)"), *Result->Error), Result->Error.IsEmpty())
					&& TestEqual(TEXT("one screenshot comes back"), Result->Value.Screenshots.Num(), 1))
				{
					const FPlayCheckScreenshotInfo& Info = Result->Value.Screenshots[0];
					TestEqual(TEXT("its source"), Info.Source, FString(TEXT("texture_render_target")));
					TestEqual(TEXT("its render target"), Info.RenderTarget, Target->GetPathName());
					TestEqual(TEXT("it is no player's"), Info.Player, static_cast<int32>(INDEX_NONE));
					TestEqual(TEXT("its size is the target's"), Info.Size, Size);
					TestTrue(TEXT("it names an engine frame no later than this one"), Info.EngineFrame > 0 && Info.EngineFrame <= static_cast<int64>(GFrameCounter));
					const FString ScreenshotDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Capture") / TEXT("_screenshots"));
					const FString Leaf = FPaths::GetCleanFilename(Info.PngPath);
					TestTrue(FString::Printf(TEXT("the PNG is in the capture directory's _screenshots (%s)"), *Info.PngPath),
						FPaths::IsSamePath(FPaths::GetPath(Info.PngPath), ScreenshotDir));
					FString Stem;
					FString Number;
					FPaths::GetBaseFilename(Leaf).Split(TEXT("_"), &Stem, &Number, ESearchCase::CaseSensitive, ESearchDir::FromEnd);
					TestTrue(FString::Printf(TEXT("the PNG is named for the tag, the target and this process, its number last (%s)"), *Leaf),
						Stem.StartsWith(FString::Printf(TEXT("toolset_spec_%s_%u_"), *Target->GetName(), FPlatformProcess::GetCurrentProcessId()))
						&& Number.IsNumeric() && Leaf.EndsWith(TEXT(".png")));
					TestTrue(TEXT("the PNG exists"), IFileManager::Get().FileExists(*Info.PngPath));
					IFileManager::Get().Delete(*Info.PngPath);
				}
				Done.Execute();
				return false;
			}));
		});
	});
}

#endif
