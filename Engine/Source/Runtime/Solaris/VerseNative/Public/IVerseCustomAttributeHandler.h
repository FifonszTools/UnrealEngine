// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "VerseVM/VVMCustomAttributeHandler.h"

using EAttributeValueType = Verse::EAttributeValueType;
using CAttributeValue = Verse::CAttributeValue;
using CAttributeLogicValue = Verse::CAttributeLogicValue;
using CAttributeIntValue = Verse::CAttributeIntValue;
using CAttributeFloatValue = Verse::CAttributeFloatValue;
using CAttributeTypeValue = Verse::CAttributeTypeValue;
using CAttributeValueMap = TMap<FName, TSharedPtr<CAttributeValue>>;
using CAttributeClassValue = Verse::CAttributeClassValue;
using CAttributeArrayValue = Verse::CAttributeArrayValue;
using CAttributeStringValue = Verse::CAttributeStringValue;
using IVerseCustomAttributeHandler = Verse::ICustomAttributeHandler;
