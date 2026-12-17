// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Engine.h"
#include "Engine/Texture.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_LIVE_CODING
#include "ILiveCodingModule.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS && WITH_LIVE_CODING

namespace UE::UnrealEd::Tests::ScriptPackageLiveCoding
{
	static const TCHAR* ClassPath = TEXT("/Script/Engine.ScriptPackageTestObject");

	/** Calls UScriptPackageTestObject::Twice on the class default object through reflection */
	static int32 CallTwice(UClass* Class, int32 Value)
	{
		UFunction* Function = Class->FindFunctionByName(TEXT("Twice"));
		if (!Function)
		{
			return INDEX_NONE;
		}
		struct FParams
		{
			int32 InValue;
			int32 ReturnValue;
		};
		FParams Params{ Value, INDEX_NONE };
		Class->GetDefaultObject()->ProcessEvent(Function, &Params);
		return Params.ReturnValue;
	}

	/** One Live Coding compile of an edited test types header, which is put back when the compile ends */
	struct FCompile
	{
		FString HeaderPath;
		FString Original;
		FDelegateHandle FinishedHandle;
		TOptional<ELiveCodingCompileResult> Result;
		double StartSeconds = 0.0;
	};

	/** The longest a compile may take, broker startup included, before the test gives up on it */
	static constexpr double CompileTimeLimitSeconds = 30.0 * 60.0;

	/**
	 * Writes Text to the header and starts a compile without waiting for it: a waiting compile runs a modal dialog that
	 * an unattended editor never closes. The result arrives through the compile finished delegate while the editor ticks.
	 */
	static void StartCompile(const TSharedRef<FCompile>& Compile, const FString& Text)
	{
		Compile->Result.Reset();
		Compile->StartSeconds = FPlatformTime::Seconds();
		ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
		if (!LiveCoding || !FFileHelper::SaveStringToFile(Text, *Compile->HeaderPath))
		{
			Compile->Result = ELiveCodingCompileResult::NotStarted;
			return;
		}
		Compile->FinishedHandle = LiveCoding->GetOnCompileFinishedDelegate().AddLambda([Compile](ELiveCodingCompileResult Result)
		{
			Compile->Result = Result;
		});
		ELiveCodingCompileResult StartResult = ELiveCodingCompileResult::NotStarted;
		if (!LiveCoding->Compile(ELiveCodingCompileFlags::None, &StartResult))
		{
			Compile->Result = StartResult;
		}
	}

	/** True once the compile has ended; then the header is the original again */
	static bool HasCompileEnded(const TSharedRef<FCompile>& Compile)
	{
		if (!Compile->Result.IsSet())
		{
			if (FPlatformTime::Seconds() - Compile->StartSeconds < CompileTimeLimitSeconds)
			{
				return false;
			}
			Compile->Result = ELiveCodingCompileResult::Cancelled;
		}
		if (ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME))
		{
			LiveCoding->GetOnCompileFinishedDelegate().Remove(Compile->FinishedHandle);
		}
		FFileHelper::SaveStringToFile(Compile->Original, *Compile->HeaderPath);
		return true;
	}
}

/**
 * Live Coding patches RenderAssets' types that are in /Script/Engine (ScriptPackage=Engine): a function body
 * change without reinstancing, then a layout change that reinstances them. Engine's package and types stay as they were.
 * Edits Engine/Source/Runtime/RenderAssets/Private/ScriptPackageTestTypes.h and restores it. Run with -LiveCoding.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScriptPackageLiveCodingTest, "Editor.ScriptPackage.LiveCoding", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FScriptPackageLiveCodingTest::RunTest(const FString& Parameters)
{
	using namespace UE::UnrealEd::Tests::ScriptPackageLiveCoding;

	ILiveCodingModule* LiveCoding = FModuleManager::LoadModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
	if (!LiveCoding || !LiveCoding->IsEnabledForSession())
	{
		AddInfo(TEXT("Skipped: Live Coding isn't enabled for this session; run with -LiveCoding to run this test"));
		return true;
	}

	TSharedRef<FCompile> Compile = MakeShared<FCompile>();
	Compile->HeaderPath = FPaths::ConvertRelativePathToFull(FPaths::EngineSourceDir() / TEXT("Runtime/RenderAssets/Private/ScriptPackageTestTypes.h"));
	if (!TestTrue(TEXT("Read the test types header"), FFileHelper::LoadFileToString(Compile->Original, *Compile->HeaderPath)))
	{
		return false;
	}

	// A function body change: patched in place
	const FString BodyChange = Compile->Original.Replace(TEXT("return InValue * 2;"), TEXT("return InValue * 3;"));
	// A layout change on top of it: the struct and the class are reinstanced
	const FString LayoutChange = BodyChange.Replace(
		TEXT("EScriptPackageTestEnum Enum = EScriptPackageTestEnum::First;"),
		TEXT("EScriptPackageTestEnum Enum = EScriptPackageTestEnum::First;\n\n\tUPROPERTY()\n\tint32 AddedByLiveCoding = 7;"));
	if (!TestTrue(TEXT("The body change applies to the header"), BodyChange != Compile->Original)
		|| !TestTrue(TEXT("The layout change applies to the header"), LayoutChange != BodyChange))
	{
		return false;
	}

	UPackage* EnginePackage = UEngine::StaticClass()->GetOutermost();
	UClass* const EngineClass = UEngine::StaticClass();
	FGuid EngineGuid;
#if WITH_EDITORONLY_DATA
	EngineGuid = EnginePackage->GetPersistentGuid();
#endif
	UClass* OriginalClass = FindObject<UClass>(nullptr, ClassPath);
	if (!TestNotNull(TEXT("The test class is at its Engine path"), OriginalClass))
	{
		return false;
	}
	TestEqual(TEXT("Twice doubles before the patch"), CallTwice(OriginalClass, 5), 10);

	// The broker loads the modules first; a compile requested before that waits for it
	const double WaitStartSeconds = FPlatformTime::Seconds();
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Compile, BodyChange, WaitStartSeconds]()
	{
		ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
		if (LiveCoding && !LiveCoding->IsReadyForReload() && FPlatformTime::Seconds() - WaitStartSeconds < CompileTimeLimitSeconds)
		{
			return false;
		}
		TestTrue(TEXT("Live Coding is ready to compile"), LiveCoding && LiveCoding->IsReadyForReload());
		StartCompile(Compile, BodyChange);
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Compile, OriginalClass, LayoutChange]()
	{
		if (!HasCompileEnded(Compile))
		{
			return false;
		}
		TestEqual(TEXT("The body change compiles and patches"), (int32)Compile->Result.GetValue(), (int32)ELiveCodingCompileResult::Success);
		UClass* PatchedClass = FindObject<UClass>(nullptr, ClassPath);
		TestTrue(TEXT("A body change keeps the class object"), PatchedClass == OriginalClass);
		if (PatchedClass)
		{
			TestEqual(TEXT("Twice runs the patched body"), CallTwice(PatchedClass, 5), 15);
		}
		StartCompile(Compile, LayoutChange);
		return true;
	}));

	// A local, not a macro argument: the macro can't take its #if
	auto CheckLayoutChange = [this, Compile, EnginePackage, EngineClass, EngineGuid]()
	{
		if (!HasCompileEnded(Compile))
		{
			return false;
		}
		TestEqual(TEXT("The layout change compiles and patches"), (int32)Compile->Result.GetValue(), (int32)ELiveCodingCompileResult::Success);

		UScriptStruct* Struct = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ScriptPackageTestStruct"));
		if (TestNotNull(TEXT("The struct is at its Engine path after reinstancing"), Struct))
		{
			TestNotNull(TEXT("The reinstanced struct has the new property"), Struct->FindPropertyByName(TEXT("AddedByLiveCoding")));
			TestTrue(TEXT("The reinstanced struct is in Engine's package"), Struct->GetOutermost() == EnginePackage);
		}
		UClass* ReinstancedClass = FindObject<UClass>(nullptr, ClassPath);
		if (TestNotNull(TEXT("The class is at its Engine path after reinstancing"), ReinstancedClass))
		{
			TestTrue(TEXT("The reinstanced class is in Engine's package"), ReinstancedClass->GetOutermost() == EnginePackage);
			TestEqual(TEXT("The reinstanced class runs the patched body"), CallTwice(ReinstancedClass, 5), 15);
		}
		TestNull(TEXT("Nothing appears at the RenderAssets path"), FindObject<UClass>(nullptr, TEXT("/Script/RenderAssets.ScriptPackageTestObject")));

		// Engine's own types and package are untouched
		TestTrue(TEXT("UEngine is the same class"), UEngine::StaticClass() == EngineClass);
		TestTrue(TEXT("Engine's package is the same object"), UEngine::StaticClass()->GetOutermost() == EnginePackage);
		TestTrue(TEXT("RenderAssets' own types stay in its package"), UTexture::StaticClass()->GetOutermost()->GetFName() == FName(TEXT("/Script/RenderAssets")));
#if WITH_EDITORONLY_DATA
		TestEqual(TEXT("Engine's package GUID is unchanged"), EnginePackage->GetPersistentGuid(), EngineGuid);
#endif
		return true;
	};
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand(MoveTemp(CheckLayoutChange)));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_LIVE_CODING
