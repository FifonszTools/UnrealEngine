// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Logic/Services/Interfaces/IDialogService.h"

class FDialogService : public IDialogService
{
public:
	/** Tag of the windows ShowDialogAsync opens, so code that reports what waits on the user finds them. */
	static FName GetAsyncDialogTag();

	virtual EDialogFactoryResult ShowDialog(
		const FText& Title,
		const FText& Message,
		const TArray<FString>& Buttons,
		const TSharedPtr<SWidget> AdditionalContent = nullptr,
		TFunction<bool(size_t)> InIsBtnEnabled = nullptr) override;

	virtual TSharedPtr<SWindow> ShowDialogAsync(
		const FText& Title,
		const FText& Message,
		const TArray<FString>& Buttons,
		TFunction<void(EDialogFactoryResult)> InOnResult) override;
};

/// Dialog service with no UI. Answers a question from InAnswers (dialog title -> option) when one names an option of it;
/// otherwise accepts every dialog, or with bInRequestInput closes every question unanswered and reports it.
class FNullDialogService : public IDialogService
{
public:
	explicit FNullDialogService(bool bInRequestInput = false, TMap<FString, FString> InAnswers = {})
		: bRequestInput(bInRequestInput), Answers(MoveTemp(InAnswers)) {}

	/// Reads an -answers-file: a JSON object of strings. False with OutError when it cannot be read or has another shape.
	static bool LoadAnswers(const FString& InPath, TMap<FString, FString>& OutAnswers, FString& OutError);

	virtual EDialogFactoryResult ShowDialog(
		const FText& Title,
		const FText& Message,
		const TArray<FString>& Buttons,
		const TSharedPtr<SWidget> AdditionalContent = nullptr,
		TFunction<bool(size_t)> InIsBtnEnabled = nullptr) override;

	virtual TSharedPtr<SWindow> ShowDialogAsync(
		const FText& Title,
		const FText& Message,
		const TArray<FString>& Buttons,
		TFunction<void(EDialogFactoryResult)> InOnResult) override;

	virtual void RequestOperatorAction(const FName& InTaskId, const FString& InPrompt, const FString& InUrl) override;

private:
	const bool bRequestInput;
	const TMap<FString, FString> Answers;
};
