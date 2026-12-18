// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Framework/Application/SlateApplication.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Internationalization/Text.h"
#include "Layout/Children.h"
#include "Misc/App.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SVerseClassView.h"
#include "SVerseCodePanel.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"

namespace VerseClassViewTestsPrivate
{

static const FName NamedExtensionName("VerseClassViewTests.Named");
static const FName UnnamedExtensionName("VerseClassViewTests.Unnamed");
static const TCHAR* const NamedExtensionLabel = TEXT("Test panel");

static void CollectWidgets(const TSharedRef<SWidget>& Widget, FName TypeName, TArray<TSharedRef<SWidget>>& OutWidgets)
{
	if (Widget->GetType() == TypeName)
	{
		OutWidgets.Add(Widget);
	}
	FChildren* Children = Widget->GetAllChildren();
	for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
	{
		CollectWidgets(Children->GetChildAt(Index), TypeName, OutWidgets);
	}
}

/** The first widget of the type under Root, Root included, parents before children. */
static TSharedPtr<SWidget> FindWidget(const TSharedRef<SWidget>& Root, FName TypeName)
{
	TArray<TSharedRef<SWidget>> Widgets;
	CollectWidgets(Root, TypeName, Widgets);
	return Widgets.IsEmpty() ? TSharedPtr<SWidget>() : TSharedPtr<SWidget>(Widgets[0]);
}

/** A class view's row of toggles and the frames of its panels, both left to right: toggle and frame of one panel share an index. */
struct FClassViewPanels
{
	explicit FClassViewPanels(const TSharedRef<SVerseClassView>& ClassView)
	{
		// Bound attributes are read when a widget is laid out, which no window does for a view made by a test.
		ClassView->MarkPrepassAsDirty();
		ClassView->SlatePrepass(1.0f);

		// The toggle row is the view's first horizontal box; its panels hold others further down.
		if (const TSharedPtr<SWidget> ToggleRow = FindWidget(ClassView, "SHorizontalBox"))
		{
			FChildren* Children = ToggleRow->GetChildren();
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				const TSharedRef<SWidget> Child = Children->GetChildAt(Index);
				if (Child->GetType() == "SCheckBox")
				{
					Toggles.Add(StaticCastSharedRef<SCheckBox>(Child));
					const TSharedPtr<SWidget> Label = FindWidget(Child, "STextBlock");
					Labels.Add(Label.IsValid() ? StaticCastSharedPtr<STextBlock>(Label)->GetText().ToString() : FString());
				}
			}
		}

		if (const TSharedPtr<SWidget> Splitter = FindWidget(ClassView, "SSplitter"))
		{
			FChildren* Children = Splitter->GetChildren();
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				Frames.Add(Children->GetChildAt(Index));
			}
		}
	}

	bool IsShown(const FString& Label) const
	{
		const int32 Index = Labels.IndexOfByKey(Label);
		return Frames.IsValidIndex(Index) && Frames[Index]->GetVisibility() == EVisibility::Visible && Toggles[Index]->IsChecked();
	}

	bool IsHidden(const FString& Label) const
	{
		const int32 Index = Labels.IndexOfByKey(Label);
		return Frames.IsValidIndex(Index) && Frames[Index]->GetVisibility() == EVisibility::Collapsed && !Toggles[Index]->IsChecked();
	}

	void Toggle(const FString& Label) const
	{
		const int32 Index = Labels.IndexOfByKey(Label);
		if (Toggles.IsValidIndex(Index))
		{
			Toggles[Index]->ToggleCheckedState();
		}
	}

	TArray<TSharedRef<SCheckBox>> Toggles;
	TArray<FString> Labels;
	TArray<TSharedRef<SWidget>> Frames;
};

/** An extension whose widget is empty. MakeCount counts the widgets made, and OutNavigate receives what the last one was given to show another class with. */
static FVerseClassViewExtension MakeExtension(FName Name, const FText& DisplayName, const FOnMatchVerseClassView& Matches, const TSharedRef<int32>& MakeCount, const TSharedPtr<FOnNavigateToVerseClass>& OutNavigate = nullptr)
{
	FVerseClassViewExtension Extension;
	Extension.Name = Name;
	Extension.DisplayName = DisplayName;
	Extension.Matches = Matches;
	Extension.MakeWidget = FOnMakeVerseClassViewExtension::CreateLambda(
		[MakeCount, OutNavigate](const FVerseClassViewExtensionArgs& Args) -> TSharedRef<SWidget>
		{
			++*MakeCount;
			if (OutNavigate.IsValid())
			{
				*OutNavigate = Args.OnNavigateToClass;
			}
			return SNullWidget::NullWidget;
		});
	return Extension;
}

/** The first two classes of the editor's program: any two will do. */
static bool FindTwoClasses(FAutomationTestBase& Test, UE::Core::FVersePath& OutFirstClass, UE::Core::FVersePath& OutSecondClass)
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (!Test.TestNotNull(TEXT("The editor has a Verse code model"), CodeModelSubsystem))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModelSubsystem->GetCodeModel().Query().GatherAllClassVersePaths(ClassPaths);
	if (!Test.TestTrue(TEXT("The program has two classes to show"), ClassPaths.Num() >= 2))
	{
		return false;
	}

	OutFirstClass = ClassPaths[0];
	OutSecondClass = ClassPaths[1];
	return true;
}

/**
 * The first class of the editor's program whose source is a file to edit, which a view shows through the file's
 * document, or the first whose source is shown without one, as asked. Invalid when the program has none.
 */
static UE::Core::FVersePath FindClassBySource(bool bWithDocument)
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return UE::Core::FVersePath();
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();
	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModel.Query().GatherAllClassVersePaths(ClassPaths);
	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		const bool bIsEditable = CodeModel.Source().IsSourceTextEditable(ClassPath);
		const FString FilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
		const bool bHasFile = bIsEditable && !FilePath.IsEmpty() && FPaths::FileExists(FilePath);
		if (bWithDocument ? bHasFile : (!bIsEditable && !CodeModel.Source().GetSourceText(ClassPath).IsEmpty()))
		{
			return ClassPath;
		}
	}

	return UE::Core::FVersePath();
}

} // namespace VerseClassViewTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The class view's row of toggles: one per panel in the order the panels are laid out, an extension's
// under its display name or else its name, then Code and Details; a toggle hides and shows its panel,
// what is hidden stays hidden in the view made for the next class, and the widget of a hidden extension
// is not made until its panel is shown.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseClassViewPanelTogglesTest, "System.VerseCodeModelDebugger.ClassView.PanelToggles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseClassViewPanelTogglesTest::RunTest(const FString& Parameters)
{
	using namespace VerseClassViewTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the class view is not built."));
		return true;
	}

	UE::Core::FVersePath FirstClass;
	UE::Core::FVersePath SecondClass;
	if (!FindTwoClasses(*this, FirstClass, SecondClass))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetCodeModel();
	IVerseCodeModelDebuggerModule& Debugger = IVerseCodeModelDebuggerModule::Get();
	const int32 FirstClassExtensionNum = Debugger.FindClassViewExtensions(CodeModel, FirstClass).Num();

	// One extension claims both classes and names itself; the other claims the first class only and has a name alone.
	const TSharedRef<int32> NamedMakeCount = MakeShared<int32>(0);
	const TSharedRef<int32> UnnamedMakeCount = MakeShared<int32>(0);
	Debugger.RegisterClassViewExtension(MakeExtension(NamedExtensionName, FText::FromString(NamedExtensionLabel), FOnMatchVerseClassView::CreateLambda(
		[FirstClass, SecondClass](const FVerseCodeModel&, const UE::Core::FVersePath& VersePath)
		{
			return VersePath == FirstClass || VersePath == SecondClass;
		}), NamedMakeCount));
	Debugger.RegisterClassViewExtension(MakeExtension(UnnamedExtensionName, FText::GetEmpty(), FOnMatchVerseClassView::CreateLambda(
		[FirstClass](const FVerseCodeModel&, const UE::Core::FVersePath& VersePath)
		{
			return VersePath == FirstClass;
		}), UnnamedMakeCount));

	const FString NamedLabel = NamedExtensionLabel;
	const FString UnnamedLabel = UnnamedExtensionName.ToString();
	const FString CodeLabel = TEXT("Code");
	const FString DetailsLabel = TEXT("Details");

	const TSharedRef<SVerseClassView> FirstView = SNew(SVerseClassView).VersePath(FirstClass);

	ON_SCOPE_EXIT
	{
		// What a test hides would stay hidden in the debugger for the rest of the session.
		const FClassViewPanels Panels(FirstView);
		for (const FString& Label : { NamedLabel, UnnamedLabel, CodeLabel, DetailsLabel })
		{
			if (Panels.IsHidden(Label))
			{
				Panels.Toggle(Label);
			}
		}
		Debugger.UnregisterClassViewExtension(NamedExtensionName);
		Debugger.UnregisterClassViewExtension(UnnamedExtensionName);
	};

	{
		const FClassViewPanels Panels(FirstView);
		TestEqual(TEXT("The view has one toggle per panel: its extensions, the code and the details"), Panels.Toggles.Num(), FirstClassExtensionNum + 4);
		TestEqual(TEXT("And one frame per toggle"), Panels.Frames.Num(), Panels.Toggles.Num());
		const int32 NamedIndex = Panels.Labels.IndexOfByKey(NamedLabel);
		const int32 UnnamedIndex = Panels.Labels.IndexOfByKey(UnnamedLabel);
		TestTrue(TEXT("An extension's toggle reads its display name"), NamedIndex != INDEX_NONE);
		TestTrue(TEXT("An extension without one has its name on its toggle"), UnnamedIndex != INDEX_NONE);
		TestTrue(TEXT("Extensions are in registration order"), NamedIndex < UnnamedIndex);
		TestTrue(TEXT("The last two toggles are the code's and the details'"), Panels.Labels.Num() >= 2 && Panels.Labels.Last(1) == CodeLabel && Panels.Labels.Last() == DetailsLabel);
		TestTrue(TEXT("Every panel is shown at first"), Panels.IsShown(NamedLabel) && Panels.IsShown(UnnamedLabel) && Panels.IsShown(CodeLabel) && Panels.IsShown(DetailsLabel));
		TestEqual(TEXT("The widget of a shown extension is made with the view"), *NamedMakeCount, 1);

		Panels.Toggle(NamedLabel);
	}

	{
		const FClassViewPanels Panels(FirstView);
		TestTrue(TEXT("A toggle hides its panel"), Panels.IsHidden(NamedLabel));
		TestTrue(TEXT("And leaves the others shown"), Panels.IsShown(UnnamedLabel) && Panels.IsShown(CodeLabel) && Panels.IsShown(DetailsLabel));
	}

	// The debugger makes a new view for each class it shows.
	const TSharedRef<SVerseClassView> SecondView = SNew(SVerseClassView).VersePath(SecondClass);
	{
		const FClassViewPanels Panels(SecondView);
		TestTrue(TEXT("A panel hidden in one view is hidden in the view of the next class"), Panels.IsHidden(NamedLabel));
		TestEqual(TEXT("The widget of a hidden extension is not made"), *NamedMakeCount, 1);
		TestFalse(TEXT("An extension that does not claim the class has no toggle"), Panels.Labels.Contains(UnnamedLabel));
		TestTrue(TEXT("The code and the details are shown there"), Panels.IsShown(CodeLabel) && Panels.IsShown(DetailsLabel));

		Panels.Toggle(CodeLabel);
		Panels.Toggle(NamedLabel);
	}

	{
		const FClassViewPanels Panels(SecondView);
		TestTrue(TEXT("The code panel hides as an extension's does"), Panels.IsHidden(CodeLabel));
		TestTrue(TEXT("A toggle shows a hidden panel again"), Panels.IsShown(NamedLabel));
		TestEqual(TEXT("The extension's widget is made when its panel is shown"), *NamedMakeCount, 2);

		Panels.Toggle(CodeLabel);
	}

	{
		const FClassViewPanels Panels(SecondView);
		TestTrue(TEXT("Every panel is shown again"), Panels.IsShown(NamedLabel) && Panels.IsShown(CodeLabel) && Panels.IsShown(DetailsLabel));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A request to show another class, made from inside the view by a class link or an extension's widget:
// the view passes it on. Unsaved text a document holds does not stop it: the view shown next opens the same
// document. While the text view holds unsaved edits no document holds, the view asks first, since they go
// with it. Unattended the question is answered No, and the view stays.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseClassViewNavigateTest, "System.VerseCodeModelDebugger.ClassView.Navigate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseClassViewNavigateTest::RunTest(const FString& Parameters)
{
	using namespace VerseClassViewTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the class view is not built."));
		return true;
	}

	UE::Core::FVersePath FirstClass;
	UE::Core::FVersePath SecondClass;
	if (!FindTwoClasses(*this, FirstClass, SecondClass))
	{
		return false;
	}

	// Matches every class: Navigate is what the view made last was given.
	IVerseCodeModelDebuggerModule& Debugger = IVerseCodeModelDebuggerModule::Get();
	const TSharedRef<FOnNavigateToVerseClass> Navigate = MakeShared<FOnNavigateToVerseClass>();
	Debugger.RegisterClassViewExtension(MakeExtension(NamedExtensionName, FText::GetEmpty(), FOnMatchVerseClassView::CreateLambda(
		[](const FVerseCodeModel&, const UE::Core::FVersePath& VersePath)
		{
			return true;
		}), MakeShared<int32>(0), Navigate));
	ON_SCOPE_EXIT
	{
		Debugger.UnregisterClassViewExtension(NamedExtensionName);
	};

	/**
	 * Makes a view of the class, types into its text field when asked, and has it asked to show SecondClass: the
	 * number of requests the view passed on, or unset when the view could not be driven. The text is put back.
	 */
	const auto NavigateFrom = [this, &Navigate, &SecondClass](const UE::Core::FVersePath& ClassPath, bool bTypeFirst, bool bExpectOutsideDocument) -> TOptional<int32>
	{
		const TSharedRef<int32> NavigatedNum = MakeShared<int32>(0);
		Navigate->Unbind();
		const TSharedRef<SVerseClassView> View = SNew(SVerseClassView)
			.VersePath(ClassPath)
			.OnNavigateToClass(FOnNavigateToVerseClass::CreateLambda(
				[NavigatedNum, &SecondClass, this](const UE::Core::FVersePath& VersePath)
				{
					++*NavigatedNum;
					TestTrue(TEXT("The request passed on is for the class asked for"), VersePath == SecondClass);
				}));

		const TSharedPtr<SWidget> CodePanelWidget = FindWidget(View, "SVerseCodePanel");
		const TSharedPtr<SWidget> TextWidget = FindWidget(View, "SMultiLineEditableText");
		if (!TestTrue(TEXT("The extension's widget was given the way to show another class"), Navigate->IsBound())
			|| !TestNotNull(TEXT("The view has its code panel"), CodePanelWidget.Get())
			|| !TestNotNull(TEXT("The code panel has its text field"), TextWidget.Get()))
		{
			return TOptional<int32>();
		}

		const TSharedRef<SVerseCodePanel> CodePanel = StaticCastSharedRef<SVerseCodePanel>(CodePanelWidget.ToSharedRef());
		const TSharedRef<SMultiLineEditableText> Text = StaticCastSharedRef<SMultiLineEditableText>(TextWidget.ToSharedRef());
		TestFalse(TEXT("The text view holds no unsaved edits at first"), CodePanel->HasUnsavedTextEdits());

		const FText TextAtFirst = Text->GetText();
		if (bTypeFirst)
		{
			Text->SetText(FText::FromString(TEXT("typed by a test, never saved")));
			TestTrue(TEXT("Typing leaves the text view with unsaved edits"), CodePanel->HasUnsavedTextEdits());
			TestEqual(TEXT("Which a document holds, or none does"), CodePanel->HasUnsavedTextEditsOutsideDocument(), bExpectOutsideDocument);
		}

		Navigate->Execute(SecondClass);

		// A document keeps what was typed after the view is gone: left there, it would be compiled for the rest of the session.
		if (bTypeFirst)
		{
			Text->SetText(TextAtFirst);
			TestFalse(TEXT("The text is put back as it was"), CodePanel->HasUnsavedTextEdits());
		}

		return *NavigatedNum;
	};

	const TOptional<int32> Passed = NavigateFrom(FirstClass, /*bTypeFirst*/ false, /*bExpectOutsideDocument*/ false);
	TestTrue(TEXT("A request to show another class is passed on"), Passed.IsSet() && Passed.GetValue() == 1);

	const UE::Core::FVersePath DocumentClass = FindClassBySource(/*bWithDocument*/ true);
	if (DocumentClass.IsValid())
	{
		const TOptional<int32> PassedOverDocument = NavigateFrom(DocumentClass, /*bTypeFirst*/ true, /*bExpectOutsideDocument*/ false);
		TestTrue(TEXT("Unsaved text a document holds does not stop the request, and nothing is asked"), PassedOverDocument.IsSet() && PassedOverDocument.GetValue() == 1);
	}
	else
	{
		AddInfo(TEXT("The program has no class in a file to edit; unsaved text held by a document is not checked."));
	}

	const UE::Core::FVersePath ShownOnlyClass = FindClassBySource(/*bWithDocument*/ false);
	if (!FApp::IsUnattended())
	{
		AddInfo(TEXT("The run is attended, where unsaved edits no document holds open a question to answer; that part is not checked."));
	}
	else if (ShownOnlyClass.IsValid())
	{
		const TOptional<int32> PassedOutsideDocument = NavigateFrom(ShownOnlyClass, /*bTypeFirst*/ true, /*bExpectOutsideDocument*/ true);
		TestTrue(TEXT("With unsaved edits no document holds and No for an answer, the view stays"), PassedOutsideDocument.IsSet() && PassedOutsideDocument.GetValue() == 0);
	}
	else
	{
		AddInfo(TEXT("The program has no class whose source is shown without a document; that part is not checked."));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
