// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Templates/SharedPointerFwd.h"

class IAutomationDriver;
class IDriverElement;
class IDriverElementCollection;
class IDriverSequence;
class IElementLocator;

typedef TSharedPtr<IAutomationDriver> FAutomationDriverPtr;
typedef TSharedRef<IAutomationDriver> FAutomationDriverRef;
typedef TSharedPtr<IDriverElement> FDriverElementPtr;
typedef TSharedRef<IDriverElement> FDriverElementRef;
typedef TSharedPtr<IDriverElementCollection> FDriverElementCollectionPtr;
typedef TSharedRef<IDriverElementCollection> FDriverElementCollectionRef;
typedef TSharedPtr<IDriverSequence> FDriverSequencePtr;
typedef TSharedRef<IDriverSequence> FDriverSequenceRef;
typedef TSharedPtr<IElementLocator> FElementLocatorPtr;
typedef TSharedRef<IElementLocator> FElementLocatorRef;

