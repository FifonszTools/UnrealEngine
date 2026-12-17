# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A function in type position on a `var` member whose name or class has specifiers.

fvs_f(X:int)<closed><computes>:int = X + 1
fvs_named := class:
    var FvsX<internal>:fvs_f
fvs_class<internal> := class<abstract>:
    var FvsY<internal>:fvs_f
fvs_var := class:
    var<private> FvsW<internal>:fvs_f
FvsRead(C:fvs_named)<transacts>:int = C.FvsX
FvsMake():fvs_named = fvs_named{FvsX := 1}
