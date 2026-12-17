// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

class IElementLocator;


class FAsyncAutomationDriver;
class IAsyncDriverElementCollection;
class IAsyncDriverElement;

class FAsyncDriverElementCollectionFactory
{
public:

	static TSharedRef<IAsyncDriverElementCollection> Create(
		const TSharedRef<FAsyncAutomationDriver>& AsyncDriver,
		const TSharedRef<IElementLocator>& ElementLocator);
};

class FAsyncDriverElementFactory
{
public:

	static TSharedRef<IAsyncDriverElement> Create(
		const TSharedRef<FAsyncAutomationDriver>& AsyncDriver,
		const TSharedRef<IElementLocator>& ElementLocator);
};



class FAutomationDriver;
class IDriverElementCollection;
class IDriverElement;

class FDriverElementCollectionFactory
{
public:

	static TSharedRef<IDriverElementCollection> Create(
		const TSharedRef<FAutomationDriver>& Driver,
		const TSharedRef<IElementLocator>& ElementLocator);
};

class FDriverElementFactory
{
public:

	static TSharedRef<IDriverElement> Create(
		const TSharedRef<FAutomationDriver>& Driver,
		const TSharedRef<IElementLocator>& ElementLocator);
};