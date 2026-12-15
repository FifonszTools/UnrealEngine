// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Containers/Ticker.h"
#include "Editor.h"
#include "MetaSoundDiscoveryToolset.h"
#include "MetaSoundToolsetNodeClassSearch.h"
#include "MetasoundEditorModule.h"
#include "MetasoundEditorSubsystem.h"
#include "Modules/ModuleManager.h"
#include "UObject/StrongObjectPtr.h"

BEGIN_DEFINE_SPEC(
	FMetaSoundToolsetNodeClassSearchSpec,
	TEXT("Audio.MetaSoundToolset.NodeClassSearch"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	UMetaSoundEditorSubsystem* Subsystem = nullptr;
	bool bWasRestricted = false;

	Metasound::Editor::IMetasoundEditorModule& GetEditorModule() const
	{
		return FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(
			Metasound::Editor::IMetasoundEditorModule::ModuleName);
	}

	FString CaptureErrors(TFunction<void()>&& Call)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		return Capture.GetCapturedMessage();
	}

	// Polls rather than binding OnCompleted, which is a dynamic delegate and needs a UFUNCTION target.
	void WhenComplete(UMetaSoundNodeClassSearchAsyncResult* Result, const FDoneDelegate& Done, TFunction<void(const UMetaSoundNodeClassSearchAsyncResult&)>&& Check)
	{
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
			[Pending = TStrongObjectPtr<UMetaSoundNodeClassSearchAsyncResult>(Result), Done, Check = MoveTemp(Check)](float) -> bool
			{
				if (!Pending->bIsComplete)
				{
					return true;
				}
				Check(*Pending);
				Done.Execute();
				return false;
			}));
	}

END_DEFINE_SPEC(FMetaSoundToolsetNodeClassSearchSpec)

void FMetaSoundToolsetNodeClassSearchSpec::Define()
{
	BeforeEach([this]()
	{
		Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMetaSoundEditorSubsystem>() : nullptr;
		TestNotNull(TEXT("Subsystem"), Subsystem);
		bWasRestricted = GetEditorModule().IsRestrictedMode();
		GetEditorModule().SetRestrictedMode(false);
	});

	AfterEach([this]()
	{
		GetEditorModule().SetRestrictedMode(bWasRestricted);
	});

	LatentIt(TEXT("ranks the node a query names first"), [this](const FDoneDelegate& Done)
	{
		WhenComplete(UMetaSoundDiscoveryToolset::FindNodeClasses(TEXT("Wave Player"), {}, {}), Done, [this](const UMetaSoundNodeClassSearchAsyncResult& Result)
		{
			TestEqual(TEXT("Error"), Result.Error, FString());
			if (TestFalse(TEXT("Has results"), Result.Value.Results.IsEmpty()))
			{
				const FMetaSoundNodeClassGroup& Best = Result.Value.Results[0];
				TestEqual(TEXT("Best match"), Best.Name, FString(TEXT("Wave Player")));
				if (!TestFalse(TEXT("Has variants"), Best.Variants.IsEmpty()))
				{
					return;
				}

				const TOptional<FMetasoundFrontendClass> Highest = Subsystem->FindOrRegisterHighestClass(
					FMetasoundFrontendClassName(*Best.Namespace, *Best.Name, *Best.Variants[0]));
				if (TestTrue(TEXT("Best variant resolves"), Highest.IsSet()))
				{
					TestEqual(TEXT("MajorVersion"), Best.MajorVersion, Highest->Metadata.GetVersion().Major);
					TestEqual(TEXT("MinorVersion"), Best.MinorVersion, Highest->Metadata.GetVersion().Minor);
				}
			}
		});
	});

	LatentIt(TEXT("lists one class name per variant"), [this](const FDoneDelegate& Done)
	{
		WhenComplete(UMetaSoundDiscoveryToolset::FindNodeClasses(TEXT("Wave Player"), {}, {}), Done, [this](const UMetaSoundNodeClassSearchAsyncResult& Result)
		{
			if (!TestFalse(TEXT("Has results"), Result.Value.Results.IsEmpty()))
			{
				return;
			}
			const FMetaSoundNodeClassGroup& Best = Result.Value.Results[0];
			if (!TestEqual(TEXT("One class name per variant"), Best.ClassNames.Num(), Best.Variants.Num()))
			{
				return;
			}
			for (int32 Index = 0; Index < Best.ClassNames.Num(); ++Index)
			{
				const FMetasoundFrontendClassName& ClassName = Best.ClassNames[Index];
				TestEqual(TEXT("Name"), ClassName.Name.ToString(), Best.Name);
				TestEqual(TEXT("Variant"), ClassName.Variant.IsNone() ? FString() : ClassName.Variant.ToString(), Best.Variants[Index]);
			}
		});
	});

	LatentIt(TEXT("lists class names a suffix group's classes resolve by"), [this](const FDoneDelegate& Done)
	{
		WhenComplete(UMetaSoundDiscoveryToolset::FindNodeClasses(TEXT("Audio Mixer"), {}, {}, false, 0, 0, 0), Done, [this](const UMetaSoundNodeClassSearchAsyncResult& Result)
		{
			const FMetaSoundNodeClassGroup* Mixers = Result.Value.Results.FindByPredicate([](const FMetaSoundNodeClassGroup& Group)
			{
				return Group.Namespace == TEXT("AudioMixer") && Group.Name == TEXT("Audio Mixer");
			});
			if (!TestNotNull(TEXT("Audio Mixer group"), Mixers)
				|| !TestEqual(TEXT("One class name per suffix"), Mixers->ClassNames.Num(), Mixers->Suffixes.Num())
				|| !TestTrue(TEXT("Lists the mono and stereo mixers"), Mixers->ClassNames.Num() > 1))
			{
				return;
			}
			for (int32 Index = 0; Index < Mixers->ClassNames.Num(); ++Index)
			{
				const FMetasoundFrontendClassName& ClassName = Mixers->ClassNames[Index];
				TestEqual(TEXT("Name is prefix and suffix"), ClassName.Name.ToString(), FString::Printf(TEXT("Audio Mixer %s"), *Mixers->Suffixes[Index]));

				FMetaSoundNodeClassPins Pins;
				const FString Raised = CaptureErrors([&Pins, &ClassName]() { Pins = UMetaSoundEditorSubsystem::DescribeNodeClass(ClassName); });
				TestEqual(*FString::Printf(TEXT("'%s' describes without raising"), *ClassName.ToString()), Raised, FString());
				TestFalse(*FString::Printf(TEXT("'%s' has inputs"), *ClassName.ToString()), Pins.Inputs.IsEmpty());
			}
		});
	});

	LatentIt(TEXT("reports the category a class declares"), [this](const FDoneDelegate& Done)
	{
		WhenComplete(UMetaSoundDiscoveryToolset::FindNodeClasses(TEXT("Noise"), {}, {}), Done, [this](const UMetaSoundNodeClassSearchAsyncResult& Result)
		{
			if (TestFalse(TEXT("Has results"), Result.Value.Results.IsEmpty()))
			{
				const FMetaSoundNodeClassGroup& Best = Result.Value.Results[0];
				TestEqual(TEXT("Best match"), Best.Name, FString(TEXT("Noise")));
				TestEqual(TEXT("Category"), FString::Join(Best.Category, TEXT("|")), FString(TEXT("Generators")));
			}
		});
	});

	LatentIt(TEXT("pages without overlap"), [this](const FDoneDelegate& Done)
	{
		WhenComplete(UMetaSoundDiscoveryToolset::FindNodeClasses(FString(), {}, {}, false, 1, 1), Done, [this](const UMetaSoundNodeClassSearchAsyncResult& Result)
		{
			TestEqual(TEXT("Error"), Result.Error, FString());
			TestEqual(TEXT("FirstResult"), Result.Value.FirstResult, 1);
			TestEqual(TEXT("Slice size"), Result.Value.Results.Num(), 1);
			TestTrue(TEXT("TotalMatches counts past the slice"), Result.Value.TotalMatches > 1);
		});
	});

	LatentIt(TEXT("lists non-addable classes only when asked"), [this](const FDoneDelegate& Done)
	{
		WhenComplete(UMetaSoundDiscoveryToolset::FindNodeClasses(FString(), {}, {}, false, 0), Done, [this](const UMetaSoundNodeClassSearchAsyncResult& Addable)
		{
			if (!TestEqual(TEXT("Addable search error"), Addable.Error, FString()))
			{
				return;
			}
			const UMetaSoundNodeClassSearchAsyncResult* All = UMetaSoundDiscoveryToolset::FindNodeClasses(FString(), {}, {}, true, 0);
			if (TestTrue(TEXT("Complete on return"), All->bIsComplete) && TestEqual(TEXT("All search error"), All->Error, FString()))
			{
				TestTrue(TEXT("Asking for non-addable classes lists more"), All->Value.TotalMatches > Addable.Value.TotalMatches);
			}
		});
	});

	LatentIt(TEXT("completes on return once the listing is ready"), [this](const FDoneDelegate& Done)
	{
		WhenComplete(UMetaSoundDiscoveryToolset::FindNodeClasses(FString(), {}, {}), Done, [this](const UMetaSoundNodeClassSearchAsyncResult&)
		{
			const UMetaSoundNodeClassSearchAsyncResult* Result = UMetaSoundDiscoveryToolset::FindNodeClasses(TEXT("Wave Player"), {}, {});
			if (TestTrue(TEXT("Complete on return"), Result->bIsComplete))
			{
				TestFalse(TEXT("Has results"), Result->Value.Results.IsEmpty());
			}
		});
	});

	It(TEXT("reports the listing's error in restricted mode"), [this]()
	{
		GetEditorModule().SetRestrictedMode(true);
		const UMetaSoundNodeClassSearchAsyncResult* Result = UMetaSoundDiscoveryToolset::FindNodeClasses(FString(), {}, {});
		TestTrue(TEXT("Complete"), Result->bIsComplete);
		TestTrue(TEXT("Error names restricted mode"), Result->Error.Contains(TEXT("restricted")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
