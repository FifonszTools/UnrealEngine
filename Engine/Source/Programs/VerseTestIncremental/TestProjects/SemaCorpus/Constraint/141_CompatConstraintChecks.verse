# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The published definitions the checks of a pair compare with those of package Main: each change Main makes is a compatible one.

# Data of a module may narrow, an instance member stays
CkData<public>:comparable = 1
ck_holder<public> := class:
    Held<public>:comparable = 1
    Next<public>:?ck_holder = false

# Two classes that name each other
ck_left<public> := class:
    Right<public>:?ck_right = false
ck_right<public> := class:
    Left<public>:?ck_left = false

# A function may narrow its result, widen its parameter and lose an effect
CkResult<public>():comparable = 1
CkParameter<public>(X:int):void = {}
CkEffect<public>()<transacts>:int = 1
CkOverPackage<public>(X:ck_left):ck_holder = ck_holder{}

# A final instance function may narrow its result, any other stays
ck_methods<public> := class:
    Narrowed<public><final>():comparable = 1
    Kept<public>(X:ck_methods):ck_methods = X

# Type variables: the same, renamed, and a bound widened
CkVariable<public>(X:t where t:type):t = X
CkRenamed<public>(X:t where t:type):t = X
CkWidened<public>(X:t where t:subtype(comparable)):t = X
CkBoundByClass<public>(X:t where t:subtype(ck_holder)):t = X

# A constructor stays one
CkMake<public><constructor>() := ck_holder{}

# A super class may be added and put between, a super interface added
ck_root<public> := class{}
ck_added<public> := class{}
ck_between<public> := class(ck_root){}
ck_contract<public> := interface{}
ck_implements<public> := class{}
ck_through<public> := class(ck_contract){}

# An open enumeration may be closed and may gain an enumerator
ck_closed<public> := enum<open>{One, Two}
ck_gains<public> := enum<open>{One, Two}

# A union with the payloads it had, one a class of the package
ck_union<public> := union{Holder:ck_holder, Number:int}

# Classes of parametric types that do not change
ck_parametric<public>(t:type) := class:
    Count<public>:int = 0
    Twice<public>(X:int):int = X
ck_parametric_interface<public>(t:type) := interface{}
CkInstance<public>():?ck_parametric(int) = false

# What is not visible may change its kind and its type
ck_hidden := class{}
CkHidden:int = 0
ck_hidden_module := module:
    CkInHidden<public>:int = 0
ck_members<public> := class:
    Private<private>:int = 0
    Internal<internal>:int = 0
