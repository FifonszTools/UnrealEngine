// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

class FAutomatedApplication;


class FAsyncActionSequence;
class IAsyncDriverSequence;
class FAsyncAutomationDriver;
class FAsyncActionSequence;

class FAsyncActionSequenceFactory
{
public:

	static TSharedRef<FAsyncActionSequence> Create(
		const TSharedRef<FAsyncAutomationDriver>& AsyncDriver,
		const TSharedRef<FAutomatedApplication>& Application);
};

class FAsyncDriverSequenceFactory
{
public:

	static TSharedRef<IAsyncDriverSequence> Create(
		const TSharedRef<FAsyncActionSequence>& ActionSequence);
};


class IDriverSequence;
class FAutomationDriver;
class FAsyncAutomationDriver;
class FActionSequence;

class FActionSequenceFactory
{
public:

	static TSharedRef<FActionSequence> Create(
		const TSharedRef<FAutomationDriver>& Driver,
		const TSharedRef<FAsyncAutomationDriver>& AsyncDriver,
		const TSharedRef<FAutomatedApplication>& Application);
};

class FDriverSequenceFactory
{
public:

	static TSharedRef<IDriverSequence> Create(
		const TSharedRef<FActionSequence>& ActionSequence);
};