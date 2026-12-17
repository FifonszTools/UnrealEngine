# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Type functions with `void` in the body: the result has `true` in its place where a type is applied to it. Uses that are valid either way.

tfvoid_same(u:type) := u
tfvoid_array(u:type) := []u
tfvoid_to_void(u:type) := type{_(:u):void}
tfvoid_nothing_to_void(u:type) := type{_():void}
tfvoid_void(u:type) := void
tfvoid_option(u:type) := ?void
tfvoid_from_void(u:type) := type{_(:void):u}

TfVoidSame():void =
    Y:tfvoid_same(int) = 1

TfVoidArray():void =
    Y:tfvoid_array(int) = array{1}

TfVoidToVoidParam(:tfvoid_to_void(int)):void = {}

TfVoidNothingToVoidParam(:tfvoid_nothing_to_void(int)):void = {}

TfVoidReturnsVoid():void = {}

TfVoidNothingToVoid():void =
    Y:tfvoid_nothing_to_void(int) = TfVoidReturnsVoid

TfVoidIntToVoid(X:int):void = {}

TfVoidToVoid():void =
    Y:tfvoid_to_void(int) = TfVoidIntToVoid

TfVoidVoidParam(X:tfvoid_void(int)):void = {}

TfVoidVoidFalse():void =
    Y:tfvoid_void(int) = false

TfVoidOption():void =
    Y:tfvoid_option(int) = false

TfVoidAnyToInt(X:any):int = 1

TfVoidFromVoid():void =
    Y:tfvoid_from_void(int) = TfVoidAnyToInt

TfVoidVoidValue():void =
    T := tfvoid_void(int)
