// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "IAutomationDriver.h"
#include "WaitUntil.h"
#include "Misc/Timespan.h"
#include "InputCoreTypes.h"

class FAutomatedApplication;
class IElementLocator;
class IAsyncDriverSequence;
class IAsyncActionSequence;
class IAsyncDriverElement;
class IAsyncDriverElementCollection;
class FDriverConfiguration;
class FModifierKeysState;

class FAsyncAutomationDriverFactory;

class FAsyncAutomationDriver
	: public IAsyncAutomationDriver
	, public TSharedFromThis<FAsyncAutomationDriver>
{
public:

	virtual ~FAsyncAutomationDriver();

	virtual TAsyncResult<bool> Wait(FTimespan Timespan) override;
	virtual TAsyncResult<bool> Wait(const FDriverWaitDelegate& Delegate) override;

	virtual TSharedRef<IAsyncDriverSequence> CreateSequence() override;

	virtual TAsyncResult<FVector2D> GetCursorPosition() const override;

	virtual TAsyncResult<FModifierKeysState> GetModifierKeys() const override;

	virtual TSharedRef<IAsyncDriverElement> FindElement(const TSharedRef<IElementLocator>& ElementLocator) override;

	virtual TSharedRef<IAsyncDriverElementCollection> FindElements(const TSharedRef<IElementLocator>& ElementLocator) override;

	virtual TSharedRef<FDriverConfiguration> GetConfiguration() const override;

	/**
	 * Saves a shared pointer to the action sequence object to ensure it remains in memory until execution is complete.
	 * @param Sequence shared pointer to the action sequence.
	 * @return true if the pointer has been saved successfully; false if another pinned sequence is currently being executed.
	 */
	bool PinActionSequence(const TSharedPtr<IAsyncActionSequence>& Sequence);
	
	/**
	 * Resets an internally stored shared pointer to the previously pinned action sequence object so that it can be deleted.
	 * @param Sequence shared pointer to the action sequence.
	 * @return true if the pointer has been reset successfully; false if the provided sequence hasn't been pinned previously or if it is still executing
	 */
	bool UnpinActionSequence(const TSharedPtr<IAsyncActionSequence>& Sequence);

public:

	void TrackPress(int32 KeyCode, int32 CharCode);
	void TrackPress(EMouseButtons::Type Button);

	void TrackRelease(int32 KeyCode, int32 CharCode);
	void TrackRelease(EMouseButtons::Type Button);

	bool IsPressed(int32 KeyCode, int32 CharCode) const;
	bool IsPressed(EMouseButtons::Type Button) const;

	int32 ProcessCharacterForControlCodes(int32 CharCode) const;

private:

	FAsyncAutomationDriver(
		const TSharedRef<FAutomatedApplication>& InApplication,
		const TSharedRef<FDriverConfiguration>& InConfiguration)
		: Application(InApplication)
		, Configuration(InConfiguration)
	{ }

	void Initialize();

private:

	const TSharedRef<FAutomatedApplication> Application;
	const TSharedRef<FDriverConfiguration> Configuration;
	TSharedPtr<IAsyncActionSequence> PinnedSequence;

	TSet<FKey> PressedModifiers;
	TSet<int32> PressedKeys;
	TSet<int32> PressedChars;
	TSet<EMouseButtons::Type> PressedButtons;
	TMap<int32, int32> CharactersToControlCodes;

	friend FAsyncAutomationDriverFactory;
};

class FAsyncAutomationDriverFactory
{
public:

	static TSharedRef<FAsyncAutomationDriver> Create(
		const TSharedRef<FAutomatedApplication>& AutomatedApplication);

	static TSharedRef<FAsyncAutomationDriver> Create(
		const TSharedRef<FAutomatedApplication>& AutomatedApplication,
		const TSharedRef<FDriverConfiguration>& Configuration);
};


class FAutomationDriverFactory;

class FAutomationDriver
	: public IAutomationDriver
	, public TSharedFromThis<FAutomationDriver>
{
public:

	virtual ~FAutomationDriver();

	virtual bool Wait(FTimespan Timespan) override;
	virtual bool Wait(const FDriverWaitDelegate& Delegate) override;

	virtual TSharedRef<IDriverSequence> CreateSequence() override;

	virtual FVector2D GetCursorPosition() const override;

	virtual FModifierKeysState GetModifierKeys() const override;

	virtual TSharedRef<IDriverElement> FindElement(const TSharedRef<IElementLocator>& ElementLocator) override;

	virtual TSharedRef<IDriverElementCollection> FindElements(const TSharedRef<IElementLocator>& ElementLocator) override;

	virtual TSharedRef<FDriverConfiguration> GetConfiguration() const override;

public:

	void TrackPress(int32 KeyCode, int32 CharCode);
	void TrackPress(EMouseButtons::Type Button);

	void TrackRelease(int32 KeyCode, int32 CharCode);
	void TrackRelease(EMouseButtons::Type Button);

	bool IsPressed(int32 KeyCode, int32 CharCode) const;
	bool IsPressed(EMouseButtons::Type Button) const;

private:

	FAutomationDriver(
		const TSharedRef<FAutomatedApplication>& InApplication,
		const TSharedRef<FAsyncAutomationDriver>& InAsyncDriver)
		: Application(InApplication)
		, AsyncDriver(InAsyncDriver)
	{ }

private:

	const TSharedRef<FAutomatedApplication> Application;
	const TSharedRef<FAsyncAutomationDriver> AsyncDriver;

	friend FAutomationDriverFactory;
};

class FAutomationDriverFactory
{
public:

	static TSharedRef<FAutomationDriver> Create(
		const TSharedRef<FAutomatedApplication>& AutomatedApplication);

	static TSharedRef<FAutomationDriver> Create(
		const TSharedRef<FAutomatedApplication>& AutomatedApplication,
		const TSharedRef<FDriverConfiguration>& Configuration);
};
