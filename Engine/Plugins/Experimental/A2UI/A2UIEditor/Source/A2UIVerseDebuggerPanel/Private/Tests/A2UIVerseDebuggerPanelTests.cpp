// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UIDataModel.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "A2UIVerseClassViewExtension.h"
#include "A2UIVerseLayout.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Layout/Children.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "Nodes/VerseCodeModelClass.h"
#include "SA2UISurface.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/SWidget.h"

namespace A2UIVerseDebuggerPanelTestsPrivate
{

/**
 * A class of the quest sample, which the sandbox project compiles and which has a layout file beside its source; invalid
 * in a project without the sample.
 *
 * The editor program declares the sample only until a Verse build is requested in the session, which a Python test of the
 * state machine surface does. The test here is named Editor.A2UIVerseLayout so that a run of every group reaches it first.
 */
static UE::Core::FVersePath FindQuestSampleClass(const FVerseCodeModel& CodeModel, const TCHAR* ClassName)
{
	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModel.Query().GatherAllClassVersePaths(ClassPaths);
	const FString Suffix = FString(TEXT("/quest_sample/")) + ClassName;
	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		if (ClassPath.ToString().EndsWith(Suffix, ESearchCase::CaseSensitive))
		{
			return ClassPath;
		}
	}

	return UE::Core::FVersePath();
}

static const FVerseClassViewExtension* FindLayoutExtension(const TArray<FVerseClassViewExtension>& Extensions)
{
	return Extensions.FindByPredicate(
		[](const FVerseClassViewExtension& Extension)
		{
			return Extension.Name == UE::A2UI::GetVerseLayoutClassViewExtensionName();
		});
}

static bool IsExtensionFound(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	return FindLayoutExtension(IVerseCodeModelDebuggerModule::Get().FindClassViewExtensions(CodeModel, VersePath)) != nullptr;
}

/** The first widget of the type under Root, Root included, parents before children. */
static TSharedPtr<SWidget> FindWidget(const TSharedRef<SWidget>& Root, FName TypeName)
{
	if (Root->GetType() == TypeName)
	{
		return Root;
	}
	FChildren* Children = Root->GetAllChildren();
	for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
	{
		if (const TSharedPtr<SWidget> Found = FindWidget(Children->GetChildAt(Index), TypeName))
		{
			return Found;
		}
	}
	return nullptr;
}

} // namespace A2UIVerseDebuggerPanelTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The class view extension the module registers at startup: it claims a class with a layout file and a
// subclass that takes its supertype's, a file that does not read included, and no class without one;
// the widget it makes draws the class's layout over the class's data; and a show action of the layout
// asks the class view to show the class it picks.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIVerseDebuggerPanelExtensionTest, "Editor.A2UIVerseLayout.DebuggerPanel.ClassViewExtension", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIVerseDebuggerPanelExtensionTest::RunTest(const FString& Parameters)
{
	using namespace A2UIVerseDebuggerPanelTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the widget is not built."));
		return true;
	}

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (!TestNotNull(TEXT("The editor has a Verse code model"), CodeModelSubsystem))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();
	const UE::Core::FVersePath QuestPath = FindQuestSampleClass(CodeModel, TEXT("quest"));
	const UE::Core::FVersePath DragonQuestPath = FindQuestSampleClass(CodeModel, TEXT("dragon_quest"));
	const UE::Core::FVersePath GuildPath = FindQuestSampleClass(CodeModel, TEXT("guild"));
	if (!QuestPath.IsValid() || !DragonQuestPath.IsValid() || !GuildPath.IsValid())
	{
		AddInfo(TEXT("The project's program has no quest sample, the fixture with a layout file; nothing is checked."));
		return true;
	}

	TestTrue(TEXT("The extension claims a class with a layout file"), IsExtensionFound(CodeModel, QuestPath));
	TestTrue(TEXT("The extension claims a subclass, which takes its supertype's layout"), IsExtensionFound(CodeModel, DragonQuestPath));
	TestFalse(TEXT("The extension leaves a class with no layout file"), IsExtensionFound(CodeModel, GuildPath));

	const TArray<FVerseClassViewExtension> Extensions = IVerseCodeModelDebuggerModule::Get().FindClassViewExtensions(CodeModel, QuestPath);
	const FVerseClassViewExtension* Extension = FindLayoutExtension(Extensions);
	if (!TestNotNull(TEXT("The extension is registered"), Extension))
	{
		return false;
	}
	TestFalse(TEXT("The extension names itself for the class view's toggle"), Extension->DisplayName.IsEmpty());

	TArray<UE::Core::FVersePath> NavigatedPaths;
	FVerseClassViewExtensionArgs Args;
	Args.VersePath = QuestPath;
	Args.OnNavigateToClass = FOnNavigateToVerseClass::CreateLambda(
		[&NavigatedPaths](const UE::Core::FVersePath& VersePath)
		{
			NavigatedPaths.Add(VersePath);
		});
	const TSharedRef<SWidget> Widget = Extension->MakeWidget.Execute(Args);

	const TSharedPtr<SWidget> SurfaceWidget = FindWidget(Widget, "SA2UISurface");
	if (!TestNotNull(TEXT("The widget holds the drawn surface"), SurfaceWidget.Get()))
	{
		return false;
	}
	const TSharedRef<UE::A2UI::SA2UISurface> DrawnSurface = StaticCastSharedRef<UE::A2UI::SA2UISurface>(SurfaceWidget.ToSharedRef());
	TestTrue(TEXT("The surface drew the layout's root"), DrawnSurface->FindBuiltWidget(TEXT("root"), FString()).IsValid());

	const TSharedPtr<FJsonValue> ClassPathValue = DrawnSurface->GetModel()->Resolve(TEXT("/classPath"));
	FString ClassPath;
	TestTrue(TEXT("Its data model is the class's"), ClassPathValue.IsValid() && ClassPathValue->TryGetString(ClassPath) && MakeVersePath(ClassPath) == QuestPath);

	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(UE::A2UI::GetVerseLayoutSurfaceId());
	if (!TestNotNull(TEXT("The Verse layout surface has its provider"), Provider.Get()))
	{
		return false;
	}

	// A show action, which a layout may give a link to another class.
	const auto Show = [&DrawnSurface, &Provider](const UE::Core::FVersePath& VersePath)
	{
		const TSharedRef<FJsonObject> Context = MakeShared<FJsonObject>();
		Context->SetStringField(Provider->GetKeyField(), VersePath.ToString());
		const TSharedRef<FJsonObject> Event = MakeShared<FJsonObject>();
		Event->SetStringField(TEXT("name"), UE::A2UI::ShowActionName);
		Event->SetObjectField(TEXT("context"), Context);
		const TSharedRef<FJsonObject> Action = MakeShared<FJsonObject>();
		Action->SetObjectField(TEXT("event"), Event);
		DrawnSurface->DispatchAction(MakeShared<FJsonValueObject>(Action), FString());
	};

	Show(GuildPath);
	if (TestEqual(TEXT("A show action asks the class view to navigate once"), NavigatedPaths.Num(), 1))
	{
		TestTrue(TEXT("To the picked class"), NavigatedPaths[0] == GuildPath);
	}
	const TSharedPtr<FJsonValue> ShownClassPathValue = DrawnSurface->GetModel()->Resolve(TEXT("/classPath"));
	TestTrue(TEXT("The surface stays on its class: the class view decides what is shown"), ShownClassPathValue.IsValid() && ShownClassPathValue->TryGetString(ClassPath) && MakeVersePath(ClassPath) == QuestPath);

	Show(QuestPath);
	TestEqual(TEXT("A show action for the class already shown asks for nothing"), NavigatedPaths.Num(), 1);

	// A layout file that does not read, written beside the source of a class that has none and removed again: the
	// surface is where its author sees what is wrong with it.
	const TSharedPtr<FVerseCodeModelClass> GuildClass = CodeModel.FindClass(GuildPath).Pin();
	if (TestNotNull(TEXT("The class without a layout file is held by the code model"), GuildClass.Get()))
	{
		const FString BrokenFilename = UE::A2UI::FVerseLayoutStore::GetLayoutFilename(*GuildClass);
		if (TestFalse(TEXT("It has no layout file on disk"), IFileManager::Get().FileExists(*BrokenFilename)))
		{
			ON_SCOPE_EXIT
			{
				IFileManager::Get().Delete(*BrokenFilename);
			};
			TestTrue(TEXT("A file that is no layout is written for it"), FFileHelper::SaveStringToFile(FString(TEXT("not a layout")), *BrokenFilename));
			TestTrue(TEXT("The extension claims a class whose layout file does not read"), IsExtensionFound(CodeModel, GuildPath));
		}
		TestFalse(TEXT("And leaves it once the file is gone"), IsExtensionFound(CodeModel, GuildPath));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
