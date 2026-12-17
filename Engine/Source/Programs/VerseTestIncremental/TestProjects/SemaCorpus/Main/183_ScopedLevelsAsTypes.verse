# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The definition of a scoped access level as a type: of a parameter, and the return type of a function of a module

SctInner<public> := module:
    SctInnerValue<public>:int = 1

SctOther<public> := module:
    SctOtherValue<public>:int = 2

sct_level<public> := scoped{SctInner}

sct_both<public> := scoped{SctInner, SctOther}

SctTakesLevel(Level:sct_level):int = 1

SctPassesLevel(Level:sct_level):sct_level = Level

SctTakesBoth(Level:sct_level, Both:sct_both):sct_both = Both

SctCallsThrough(Level:sct_level):int = SctTakesLevel(Level)

sct_holder<public> := class:
    SctData<sct_level>:int = 0

    SctKeep<sct_both>(Level:sct_level):int = SctTakesLevel(Level) + SctData

SctHidden<sct_both>(Both:sct_both):void = {}
