// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Containers/Ticker.h"
#include "Editor.h"
#include "MetasoundEditorModule.h"
#include "MetasoundEditorSubsystem.h"
#include "MetasoundFrontendQuery.h"
#include "MetasoundFrontendSearchEngine.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Modules/ModuleManager.h"
#include "UObject/StrongObjectPtr.h"

#include <atomic>

namespace Metasound::Editor::NodeClassesTestPrivate
{
	class FLogMessageCounter : public FOutputDevice
	{
	public:
		explicit FLogMessageCounter(const TCHAR* InText)
			: Text(InText)
		{
			GLog->AddOutputDevice(this);
		}

		virtual ~FLogMessageCounter() override
		{
			GLog->RemoveOutputDevice(this);
		}

		virtual void Serialize(const TCHAR* InMessage, ELogVerbosity::Type InVerbosity, const FName& InCategory) override
		{
			if (FCString::Strstr(InMessage, Text))
			{
				Num.fetch_add(1);
			}
		}

		virtual bool CanBeUsedOnAnyThread() const override
		{
			return true;
		}

		virtual bool CanBeUsedOnMultipleThreads() const override
		{
			return true;
		}

		int32 GetNum() const
		{
			return Num.load();
		}

	private:
		const TCHAR* Text;
		std::atomic<int32> Num = 0;
	};
}

BEGIN_DEFINE_SPEC(
	FMetaSoundEditorNodeClassQuerySpec,
	TEXT("Audio.Editor.MetaSoundEditorSubsystem.NodeClasses"),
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

	void ExpectRaise(const FString& Expected, TFunction<void()>&& Call)
	{
		AddExpectedMessagePlain(Expected, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		const FString Raised = CaptureErrors(MoveTemp(Call));
		// Expected stays out of the description: the filter above would swallow the failure.
		if (!TestTrue(TEXT("Raised the expected error"), Raised.Contains(Expected)))
		{
			AddInfo(FString::Printf(TEXT("Raised: '%s'"), *Raised));
		}
	}

	// Polls rather than binding OnCompleted, which is a dynamic delegate and needs a UFUNCTION target.
	void WhenComplete(UMetaSoundNodeClassListAsyncResult* Result, const FDoneDelegate& Done, TFunction<void(const UMetaSoundNodeClassListAsyncResult&)>&& Check)
	{
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
			[Pending = TStrongObjectPtr<UMetaSoundNodeClassListAsyncResult>(Result), Done, Check = MoveTemp(Check)](float) -> bool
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

	static const FMetaSoundNodeClassInfo* FindClass(const UMetaSoundNodeClassListAsyncResult& Result, const FMetasoundFrontendClassName& ClassName)
	{
		return Result.Value.FindByPredicate([&ClassName](const FMetaSoundNodeClassInfo& Info) { return Info.ClassName == ClassName; });
	}

	static const FMetaSoundNodeClassPin* FindPin(const TArray<FMetaSoundNodeClassPin>& Pins, const TCHAR* Name)
	{
		return Pins.FindByPredicate([Name = FName(Name)](const FMetaSoundNodeClassPin& Pin) { return Pin.Name == Name; });
	}

END_DEFINE_SPEC(FMetaSoundEditorNodeClassQuerySpec)

void FMetaSoundEditorNodeClassQuerySpec::Define()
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

	Describe(TEXT("GetAllNodeClasses"), [this]()
	{
		LatentIt(TEXT("lists each class once, sorted by class name"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::GetAllNodeClasses(), Done, [this](const UMetaSoundNodeClassListAsyncResult& Result)
			{
				TestEqual(TEXT("Error"), Result.Error, FString());
				if (!TestTrue(TEXT("Lists many classes"), Result.Value.Num() > 100))
				{
					return;
				}
				for (int32 Index = 1; Index < Result.Value.Num(); ++Index)
				{
					const FMetasoundFrontendClassName& Previous = Result.Value[Index - 1].ClassName;
					const FMetasoundFrontendClassName& Current = Result.Value[Index].ClassName;
					const bool bNamespaceInOrder = !Current.Namespace.LexicalLess(Previous.Namespace);
					const bool bSameNamespace = Current.Namespace == Previous.Namespace;
					const bool bNameInOrder = !bSameNamespace || !Current.Name.LexicalLess(Previous.Name);
					const bool bSameName = bSameNamespace && Current.Name == Previous.Name;
					const bool bVariantInOrder = !bSameName || Previous.Variant.LexicalLess(Current.Variant);
					if (!TestTrue(*FString::Printf(TEXT("'%s' sorts after '%s' and is listed once"), *Current.ToString(), *Previous.ToString()), bNamespaceInOrder && bNameInOrder && bVariantInOrder))
					{
						return;
					}
				}
			});
		});

		LatentIt(TEXT("lists each class at its highest version"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::GetAllNodeClasses(), Done, [this](const UMetaSoundNodeClassListAsyncResult& Result)
			{
				if (!TestEqual(TEXT("Error"), Result.Error, FString()))
				{
					return;
				}
				int32 NumChecked = 0;
				for (const FMetaSoundNodeClassInfo& Info : Result.Value)
				{
					Metasound::Frontend::FMetaSoundClassInfo Highest;
					if (!Metasound::Frontend::ISearchEngine::Get().FindClassWithHighestVersion(Info.ClassName, Highest))
					{
						continue;
					}
					++NumChecked;
					const bool bIsHighest = Info.MajorVersion == Highest.Version.Major && Info.MinorVersion == Highest.Version.Minor;
					if (!TestTrue(*FString::Printf(TEXT("'%s' %d.%d is the highest, %s"), *Info.ClassName.ToString(), Info.MajorVersion, Info.MinorVersion, *Highest.Version.ToString()), bIsHighest))
					{
						return;
					}
				}
				TestTrue(TEXT("Checked many classes"), NumChecked > 100);
			});
		});

		LatentIt(TEXT("reports a class's version, label, category and pin types"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::GetAllNodeClasses(), Done, [this](const UMetaSoundNodeClassListAsyncResult& Result)
			{
				const FMetasoundFrontendClassName DivideName(TEXT("UE"), TEXT("Divide"), TEXT("Float"));
				const FMetaSoundNodeClassInfo* Divide = FindClass(Result, DivideName);
				if (!TestNotNull(TEXT("UE.Divide.Float listed"), Divide))
				{
					return;
				}
				TestTrue(TEXT("Addable"), Divide->bIsAddable);
				TestFalse(TEXT("Has a display name"), Divide->DisplayName.IsEmpty());
				TestFalse(TEXT("Has a description"), Divide->Description.IsEmpty());
				TestFalse(TEXT("Has a category"), Divide->Category.IsEmpty());

				const TOptional<FMetasoundFrontendClass> Highest = Subsystem->FindOrRegisterHighestClass(DivideName);
				if (TestTrue(TEXT("Resolves"), Highest.IsSet()))
				{
					TestEqual(TEXT("MajorVersion"), Divide->MajorVersion, Highest->Metadata.GetVersion().Major);
					TestEqual(TEXT("MinorVersion"), Divide->MinorVersion, Highest->Metadata.GetVersion().Minor);
				}

				const FMetaSoundNodeClassPins Pins = UMetaSoundEditorSubsystem::DescribeNodeClass(DivideName);
				if (TestEqual(TEXT("One input type per input"), Divide->InputTypeNames.Num(), Pins.Inputs.Num()))
				{
					for (int32 Index = 0; Index < Pins.Inputs.Num(); ++Index)
					{
						TestEqual(*FString::Printf(TEXT("Input %d type"), Index), Divide->InputTypeNames[Index], Pins.Inputs[Index].TypeName);
					}
				}
				if (TestEqual(TEXT("One output type per output"), Divide->OutputTypeNames.Num(), Pins.Outputs.Num()))
				{
					for (int32 Index = 0; Index < Pins.Outputs.Num(); ++Index)
					{
						TestEqual(*FString::Printf(TEXT("Output %d type"), Index), Divide->OutputTypeNames[Index], Pins.Outputs[Index].TypeName);
					}
				}

				const FMetaSoundNodeClassInfo* Noise = FindClass(Result, FMetasoundFrontendClassName(TEXT("UE"), TEXT("Noise"), TEXT("Audio")));
				if (TestNotNull(TEXT("UE.Noise.Audio listed"), Noise))
				{
					TestEqual(TEXT("Category"), FString::Join(Noise->Category, TEXT("|")), FString(TEXT("Generators")));
				}
			});
		});

		LatentIt(TEXT("lists scaffolding classes as not addable"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::GetAllNodeClasses(), Done, [this](const UMetaSoundNodeClassListAsyncResult& Result)
			{
				const int32 NumNotAddable = Result.Value.FilterByPredicate([](const FMetaSoundNodeClassInfo& Info) { return !Info.bIsAddable; }).Num();
				TestTrue(TEXT("Some classes are not addable"), NumNotAddable > 0);
				TestTrue(TEXT("Many classes are addable"), Result.Value.Num() - NumNotAddable > 100);
			});
		});

		LatentIt(TEXT("completes on return once the listing is ready"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::GetAllNodeClasses(), Done, [this](const UMetaSoundNodeClassListAsyncResult&)
			{
				const UMetaSoundNodeClassListAsyncResult* Result = UMetaSoundEditorSubsystem::GetAllNodeClasses();
				if (TestTrue(TEXT("Complete on return"), Result->bIsComplete))
				{
					TestFalse(TEXT("Has classes"), Result->Value.IsEmpty());
				}
			});
		});

		It(TEXT("fails in restricted mode"), [this]()
		{
			GetEditorModule().SetRestrictedMode(true);
			const UMetaSoundNodeClassListAsyncResult* Result = UMetaSoundEditorSubsystem::GetAllNodeClasses();
			TestTrue(TEXT("Complete"), Result->bIsComplete);
			TestEqual(TEXT("Error"), Result->Error, FString(TEXT("GetAllNodeClasses: Node classes are unavailable in restricted (preset-only) mode.")));
		});
	});

	Describe(TEXT("FindNodeClasses"), [this]()
	{
		LatentIt(TEXT("ranks the class a query names first"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::FindNodeClasses(TEXT("Wave Player"), {}, {}), Done, [this](const UMetaSoundNodeClassListAsyncResult& Result)
			{
				TestEqual(TEXT("Error"), Result.Error, FString());
				if (TestFalse(TEXT("Has results"), Result.Value.IsEmpty()))
				{
					TestEqual(TEXT("Best match"), Result.Value[0].ClassName.Name, FName(TEXT("Wave Player")));
				}
			});
		});

		LatentIt(TEXT("returns the same order on every call"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::FindNodeClasses(TEXT("mix"), {}, {}), Done, [this](const UMetaSoundNodeClassListAsyncResult& First)
			{
				const UMetaSoundNodeClassListAsyncResult* Second = UMetaSoundEditorSubsystem::FindNodeClasses(TEXT("mix"), {}, {});
				if (!TestTrue(TEXT("Second call complete"), Second->bIsComplete)
					|| !TestEqual(TEXT("Same count"), Second->Value.Num(), First.Value.Num())
					|| !TestTrue(TEXT("Has results"), First.Value.Num() > 1))
				{
					return;
				}
				for (int32 Index = 0; Index < First.Value.Num(); ++Index)
				{
					TestEqual(*FString::Printf(TEXT("Entry %d"), Index), Second->Value[Index].ClassName.ToString(), First.Value[Index].ClassName.ToString());
				}
			});
		});

		LatentIt(TEXT("lists every class GetAllNodeClasses lists when the pattern is empty"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::GetAllNodeClasses(), Done, [this](const UMetaSoundNodeClassListAsyncResult& All)
			{
				const UMetaSoundNodeClassListAsyncResult* Found = UMetaSoundEditorSubsystem::FindNodeClasses(FString(), {}, {}, /*bIncludeNonAddable*/ true);
				if (TestTrue(TEXT("Complete on return"), Found->bIsComplete))
				{
					TestEqual(TEXT("Same count"), Found->Value.Num(), All.Value.Num());
				}
			});
		});

		LatentIt(TEXT("leaves out classes that can't be added unless asked"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::FindNodeClasses(FString(), {}, {}), Done, [this](const UMetaSoundNodeClassListAsyncResult& Addable)
			{
				TestTrue(TEXT("Has results"), Addable.Value.Num() > 0);
				TestTrue(TEXT("Every class is addable"), Addable.Value.FindByPredicate([](const FMetaSoundNodeClassInfo& Info) { return !Info.bIsAddable; }) == nullptr);

				const UMetaSoundNodeClassListAsyncResult* All = UMetaSoundEditorSubsystem::FindNodeClasses(FString(), {}, {}, /*bIncludeNonAddable*/ true);
				TestTrue(TEXT("Asking lists classes that can't be added"), All->Value.FindByPredicate([](const FMetaSoundNodeClassInfo& Info) { return !Info.bIsAddable; }) != nullptr);
			});
		});

		LatentIt(TEXT("keeps classes with every listed pin type"), [this](const FDoneDelegate& Done)
		{
			WhenComplete(UMetaSoundEditorSubsystem::FindNodeClasses(FString(), { TEXT("audio"), TEXT("Float|Int32") }, { TEXT("Audio") }), Done, [this](const UMetaSoundNodeClassListAsyncResult& Result)
			{
				TestEqual(TEXT("Error"), Result.Error, FString());
				TestTrue(TEXT("Has results"), Result.Value.Num() > 0);
				for (const FMetaSoundNodeClassInfo& Info : Result.Value)
				{
					const FString Name = Info.ClassName.ToString();
					TestTrue(*FString::Printf(TEXT("'%s' has an Audio input"), *Name), Info.InputTypeNames.Contains(FName(TEXT("Audio"))));
					TestTrue(*FString::Printf(TEXT("'%s' has a Float or Int32 input"), *Name), Info.InputTypeNames.Contains(FName(TEXT("Float"))) || Info.InputTypeNames.Contains(FName(TEXT("Int32"))));
					TestTrue(*FString::Printf(TEXT("'%s' has an Audio output"), *Name), Info.OutputTypeNames.Contains(FName(TEXT("Audio"))));
				}
			});
		});

		It(TEXT("fails in restricted mode"), [this]()
		{
			GetEditorModule().SetRestrictedMode(true);
			const UMetaSoundNodeClassListAsyncResult* Result = UMetaSoundEditorSubsystem::FindNodeClasses(FString(), {}, {});
			TestTrue(TEXT("Complete"), Result->bIsComplete);
			TestEqual(TEXT("Error"), Result->Error, FString(TEXT("FindNodeClasses: Node classes are unavailable in restricted (preset-only) mode.")));
		});
	});

	Describe(TEXT("DescribeNodeClass"), [this]()
	{
		It(TEXT("returns pins with the descriptions that tell same-typed inputs apart"), [this]()
		{
			FMetaSoundNodeClassPins Pins;
			const FString Raised = CaptureErrors([&Pins]() { Pins = UMetaSoundEditorSubsystem::DescribeNodeClass(FMetasoundFrontendClassName(TEXT("UE"), TEXT("Divide"), TEXT("Float"))); });
			TestEqual(TEXT("Raised"), Raised, FString());
			if (TestTrue(TEXT("At least two inputs"), Pins.Inputs.Num() >= 2))
			{
				for (const FMetaSoundNodeClassPin& Pin : Pins.Inputs)
				{
					TestEqual(*FString::Printf(TEXT("'%s' type"), *Pin.Name.ToString()), Pin.TypeName, FName(TEXT("Float")));
					TestFalse(*FString::Printf(TEXT("'%s' has a description"), *Pin.Name.ToString()), Pin.Description.IsEmpty());
				}
			}
			TestFalse(TEXT("Has outputs"), Pins.Outputs.IsEmpty());
		});

		It(TEXT("lists the data types a variant pin can take"), [this]()
		{
			const FMetasoundFrontendClassName CrossfadeName(TEXT("UE"), TEXT("Crossfade"));
			if (!Subsystem->FindOrRegisterHighestClass(CrossfadeName).IsSet())
			{
				AddInfo(TEXT("Skipped: UE.Crossfade is not registered. Enable the MetasoundExperimental plugin to run this test."));
				return;
			}

			FMetaSoundNodeClassPins Pins;
			Metasound::Editor::NodeClassesTestPrivate::FLogMessageCounter DataTypeErrors(TEXT("Data type is not registered"));
			const FString Raised = CaptureErrors([&Pins, &CrossfadeName]() { Pins = UMetaSoundEditorSubsystem::DescribeNodeClass(CrossfadeName); });
			TestEqual(TEXT("Raised"), Raised, FString());
			TestEqual(TEXT("Data type errors logged"), DataTypeErrors.GetNum(), 0);

			const TArray<FName> FloatAndAudio = { FName(TEXT("Float")), FName(TEXT("Audio")) };
			const FMetaSoundNodeClassPin* In = FindPin(Pins.Inputs, TEXT("In"));
			if (TestNotNull(TEXT("In"), In))
			{
				TestEqual(TEXT("In type"), In->TypeName, FName());
				TestEqual(TEXT("In allowed types"), In->AllowedTypeNames, FloatAndAudio);
				TestEqual(TEXT("In default"), In->Default, FString());
			}
			const FMetaSoundNodeClassPin* Out = FindPin(Pins.Outputs, TEXT("Out"));
			if (TestNotNull(TEXT("Out"), Out))
			{
				TestEqual(TEXT("Out type"), Out->TypeName, FName());
				TestEqual(TEXT("Out allowed types"), Out->AllowedTypeNames, FloatAndAudio);
			}
			const FMetaSoundNodeClassPin* Value = FindPin(Pins.Inputs, TEXT("Crossfade Value"));
			if (TestNotNull(TEXT("Crossfade Value"), Value))
			{
				TestEqual(TEXT("Crossfade Value type"), Value->TypeName, FName(TEXT("Float")));
				TestTrue(TEXT("Crossfade Value allowed types are empty"), Value->AllowedTypeNames.IsEmpty());
			}
		});

		It(TEXT("lists no allowed types for a fixed-type class"), [this]()
		{
			const FMetaSoundNodeClassPins Pins = UMetaSoundEditorSubsystem::DescribeNodeClass(FMetasoundFrontendClassName(TEXT("UE"), TEXT("Sine"), TEXT("Audio")));
			TestFalse(TEXT("Has inputs"), Pins.Inputs.IsEmpty());
			TestFalse(TEXT("Has outputs"), Pins.Outputs.IsEmpty());
			for (const TArray<FMetaSoundNodeClassPin>* PinList : { &Pins.Inputs, &Pins.Outputs })
			{
				for (const FMetaSoundNodeClassPin& Pin : *PinList)
				{
					TestTrue(*FString::Printf(TEXT("'%s' allowed types are empty"), *Pin.Name.ToString()), Pin.AllowedTypeNames.IsEmpty());
					TestFalse(*FString::Printf(TEXT("'%s' has a type"), *Pin.Name.ToString()), Pin.TypeName.IsNone());
				}
			}
		});

		It(TEXT("rejects an unregistered class"), [this]()
		{
			ExpectRaise(TEXT("DescribeNodeClass: No registered MetaSound class 'UE.NoSuchNode.'. FindNodeClasses lists the class names."), []() { UMetaSoundEditorSubsystem::DescribeNodeClass(FMetasoundFrontendClassName(TEXT("UE"), TEXT("NoSuchNode"))); });
		});

		It(TEXT("rejects a suffix group's name"), [this]()
		{
			ExpectRaise(TEXT("DescribeNodeClass: No registered MetaSound class 'AudioMixer.Audio Mixer.'. FindNodeClasses lists the class names."), []() { UMetaSoundEditorSubsystem::DescribeNodeClass(FMetasoundFrontendClassName(TEXT("AudioMixer"), TEXT("Audio Mixer"))); });
		});

		It(TEXT("rejects a call in restricted mode"), [this]()
		{
			GetEditorModule().SetRestrictedMode(true);
			ExpectRaise(TEXT("DescribeNodeClass: Node classes are unavailable in restricted"), []() { UMetaSoundEditorSubsystem::DescribeNodeClass(FMetasoundFrontendClassName(TEXT("UE"), TEXT("Divide"), TEXT("Float"))); });
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
