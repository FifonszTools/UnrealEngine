# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Type functions with `void` in the body, of the module and written in a body: the result has `true` in its place.

nv_same(u:type) := u
nv_array(u:type) := []u
nv_to_void(u:type) := type{_(:u):void}
nv_nothing_to_void(u:type) := type{_():void}
nv_void(u:type) := void
nv_option(u:type) := ?void
nv_from_void(u:type) := type{_(:void):u}

NvSame():void =
    Y:nv_same(int) = 1

NvArray():void =
    Y:nv_array(int) = array{1}

NvToVoidParam(:nv_to_void(int)):void = {}

NvNothingToVoidParam(:nv_nothing_to_void(int)):void = {}

NvReturnsVoid():void = {}

NvNothingToVoid():void =
    Y:nv_nothing_to_void(int) = NvReturnsVoid

NvIntToVoid(X:int):void = {}

NvToVoid():void =
    Y:nv_to_void(int) = NvIntToVoid

NvVoidParam(X:nv_void(int)):void = {}

NvVoidFalse():void =
    Y:nv_void(int) = false

NvOption():void =
    Y:nv_option(int) = false

NvAnyToInt(X:any):int = 1

NvFromVoid():void =
    Y:nv_from_void(int) = NvAnyToInt

NvVoidValue():void =
    T := nv_void(int)

NvBodyUnused():void =
    d(u:type) := void

NvBodyNoParameterValue():void =
    d() := void
    T := d()

NvBodyOption():void =
    d(u:type) := ?void
    Y:d(int) = false

NvBodyFunctionToVoid():void =
    d(u:type) := type{_():void}
    G():void = {}
    Y:d(int) = G

NvBodyFalse():void =
    d(u:type) := void
    Y:d(int) = false

NvBodyNoParameterFalse():void =
    d() := void
    Y:d() = false

NvBodySame():void =
    d(u:type) := u
    Y:d(int) = 1

NvBodyArray():void =
    d(u:type) := []u
    Y:d(int) = array{1}
