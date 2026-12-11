// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DialogService.h"
#include "View/Widgets/ConfirmDialogWidget.h"
#include "Widgets/SWindow.h"
#include "Framework/Application/SlateApplication.h"
#include "Logging/SubmitToolLog.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonSerializer.h"

EDialogFactoryResult FDialogService::ShowDialog(
	const FText& Title,
	const FText& Message,
	const TArray<FString>& Buttons,
	const TSharedPtr<SWidget> AdditionalContent,
	TFunction<bool(size_t)> InIsBtnEnabled)
{
	TSharedPtr<SWindow> Window = SNew(SWindow)
		.Title(Title)
		.SizingRule(ESizingRule::Autosized)
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		.MinWidth(400)
		.MinHeight(1);

	EDialogFactoryResult ButtonClicked = EDialogFactoryResult::ClosedWithX;
	const FOnResult ResultsCallback = FOnResult::CreateLambda([&Window, &ButtonClicked](size_t InResult)
	{
		ButtonClicked = static_cast<EDialogFactoryResult>(InResult);
		Window->RequestDestroyWindow();
	});

	const TSharedPtr<SConfirmDialogWidget> ConfirmWidget = SNew(SConfirmDialogWidget)
		.DescriptionText(Message)
		.Buttons(Buttons)
		.ResultCallback(ResultsCallback)
		.AdditionalContent(AdditionalContent)
		.IsBtnEnabled(InIsBtnEnabled);

	Window->SetContent(ConfirmWidget.ToSharedRef());

	FSlateApplication::Get().AddModalWindow(Window.ToSharedRef(), nullptr);

	return ButtonClicked;
}

FName FDialogService::GetAsyncDialogTag()
{
	static const FName Tag(TEXT("SubmitTool.AsyncDialog"));
	return Tag;
}

TSharedPtr<SWindow> FDialogService::ShowDialogAsync(
	const FText& Title,
	const FText& Message,
	const TArray<FString>& Buttons,
	TFunction<void(EDialogFactoryResult)> InOnResult)
{
	TSharedRef<SWindow> Window = SNew(SWindow)
		.Tag(GetAsyncDialogTag())
		.Title(Title)
		.SizingRule(ESizingRule::Autosized)
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		.MinWidth(400)
		.MinHeight(1);

	// Shared by the buttons and the close handler; moving the callback out makes whichever fires first the only one reported.
	TSharedRef<TFunction<void(EDialogFactoryResult)>> OnResult = MakeShared<TFunction<void(EDialogFactoryResult)>>(MoveTemp(InOnResult));
	// Not OnWindowClosed: that also fires when the parent is destroyed, which would report a close the user never made.
	// Destroys once: a callback closing the window is followed by the button handler's own close.
	TSharedRef<bool> bDestroyRequested = MakeShared<bool>(false);
	Window->SetRequestDestroyWindowOverride(FRequestDestroyWindowOverride::CreateLambda([OnResult, bDestroyRequested](const TSharedRef<SWindow>& InWindow)
	{
		if (*bDestroyRequested)
		{
			return;
		}
		*bDestroyRequested = true;
		if (TFunction<void(EDialogFactoryResult)> Callback = MoveTemp(*OnResult))
		{
			Callback(EDialogFactoryResult::ClosedWithX);
		}
		FSlateApplication::Get().RequestDestroyWindow(InWindow);
	}));

	const FOnResult ResultsCallback = FOnResult::CreateLambda([OnResult, WeakWindow = TWeakPtr<SWindow>(Window)](size_t InResult)
	{
		if (TFunction<void(EDialogFactoryResult)> Callback = MoveTemp(*OnResult))
		{
			Callback(static_cast<EDialogFactoryResult>(InResult));
		}
		if (TSharedPtr<SWindow> PinnedWindow = WeakWindow.Pin())
		{
			PinnedWindow->RequestDestroyWindow();
		}
	});

	Window->SetContent(SNew(SConfirmDialogWidget)
		.DescriptionText(Message)
		.Buttons(Buttons)
		.ResultCallback(ResultsCallback));

	// Main window, not the active one: children die with their parent, and an unparented window outlives main.
	const TArray<TSharedRef<SWindow>> TopLevelWindows = FSlateApplication::Get().GetTopLevelWindows();
	const TSharedRef<SWindow>* MainWindow = TopLevelWindows.FindByPredicate([](const TSharedRef<SWindow>& InWindow) { return InWindow->IsRegularWindow(); });
	if (MainWindow != nullptr)
	{
		FSlateApplication::Get().AddWindowAsNativeChild(Window, *MainWindow);
	}
	else
	{
		FSlateApplication::Get().AddWindow(Window);
	}

	return Window;
}

EDialogFactoryResult FNullDialogService::ShowDialog(
	const FText& Title,
	const FText& Message,
	const TArray<FString>& Buttons,
	const TSharedPtr<SWidget> AdditionalContent,
	TFunction<bool(size_t)> InIsBtnEnabled)
{
	// A single button only acknowledges a message, so there is nothing to ask.
	if (Buttons.Num() > 1)
	{
		if (const FString* Chosen = Answers.Find(Title.ToString()))
		{
			const int32 Index = Buttons.IndexOfByPredicate([Chosen](const FString& InButton) { return InButton.Equals(*Chosen, ESearchCase::IgnoreCase); });
			if (Index != INDEX_NONE)
			{
				UE_LOGF(LogSubmitTool, Display, "[NullDialog] Answering dialog [%ls] with '%ls'", *Title.ToString(), *Buttons[Index]);
				return static_cast<EDialogFactoryResult>(Index);
			}
			UE_LOGF(LogSubmitTool, Warning, "[NullDialog] The answer '%ls' for dialog [%ls] names none of its options", **Chosen, *Title.ToString());
		}

		if (bRequestInput)
		{
			UE_LOGF(LogSubmitTool, Display, "[NullDialog] Closing dialog unanswered: [%ls] %ls | options: %ls", *Title.ToString(), *Message.ToString(), *FString::Join(Buttons, TEXT(" / ")));
			OnInputRequested.Broadcast(FInputRequest{ Title.ToString(), Buttons.Num() == 2 ? EInputRequestKind::Confirm : EInputRequestKind::Choice, Message.ToString(), Buttons });
			return EDialogFactoryResult::ClosedWithX;
		}
	}

	UE_LOGF(LogSubmitTool, Display, "[NullDialog] Auto-accepting dialog: [%ls]", *Title.ToString());
	return EDialogFactoryResult::FirstButton;
}

TSharedPtr<SWindow> FNullDialogService::ShowDialogAsync(
	const FText& Title,
	const FText& Message,
	const TArray<FString>& Buttons,
	TFunction<void(EDialogFactoryResult)> InOnResult)
{
	const EDialogFactoryResult Result = ShowDialog(Title, Message, Buttons);
	if (InOnResult)
	{
		InOnResult(Result);
	}
	return nullptr;
}

void FNullDialogService::RequestOperatorAction(const FName& InTaskId, const FString& InPrompt, const FString& InUrl)
{
	if (!bRequestInput)
	{
		return;
	}

	UE_LOGF(LogSubmitTool, Display, "[NullDialog] Requesting operator action for [%ls]: %ls %ls", *InTaskId.ToString(), *InPrompt, *InUrl);
	OnInputRequested.Broadcast(FInputRequest{ InTaskId.ToString(), EInputRequestKind::Action, InPrompt, {}, InUrl });
}

bool FNullDialogService::LoadAnswers(const FString& InPath, TMap<FString, FString>& OutAnswers, FString& OutError)
{
	FString Content;
	if (!FFileHelper::LoadFileToString(Content, *InPath))
	{
		OutError = FString::Printf(TEXT("cannot read '%s'"), *InPath);
		return false;
	}

	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Content), Root))
	{
		OutError = FString::Printf(TEXT("'%s' is not a JSON object"), *InPath);
		return false;
	}

	OutAnswers.Reset();
	for (const auto& Entry : Root->Values)
	{
		const FString Key(*Entry.Key);
		if (Entry.Value->Type != EJson::String)
		{
			OutError = FString::Printf(TEXT("the answer for '%s' in '%s' is not a string"), *Key, *InPath);
			return false;
		}
		OutAnswers.Add(Key, Entry.Value->AsString());
	}
	return true;
}
