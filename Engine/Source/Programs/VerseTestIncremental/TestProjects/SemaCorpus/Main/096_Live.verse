# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `live`: a `live` and a `var live` local and the read of one, `set live X = Value`, and the scope and the effects of a live value. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A `live` local, whose value reads a `var`: the read of the local
LvLocal()<transacts>:int =
    var X:int = 0
    live Y:int = X + 1
    Y

# With the effects a live local needs and no more
LvLocalEffects()<allocates><reads>:int =
    live X:int = 0
    X

# `var live`, which is written as any `var`
LvVarLocal()<transacts>:int =
    var X:int = 0
    var live Y:int = X + 1
    set Y = 3
    Y

# `set live`, as a statement and as the result
LvSet()<transacts>:void =
    var X:int = 0
    var Y:int = 1
    set live X = Y + 1

LvSetResult()<transacts>:int =
    var X:int = 0
    var Y:int = 1
    set live X = Y

# In a `loop`, which the `break` leaves
LvInLoop()<transacts>:int =
    var Z:int = 0
    loop:
        var Y:int = 10
        var live X:int = Y
        set Y = 5
        set Z = X
        break
    Z

# A value that is an `if`, of a `live` and of `set live`
LvIf()<transacts>:int =
    var X:int = 2
    live Y:int = if (X < 0) then 0 else X - 1
    set live X = if (Y < 0) then 0 else Y - 1
    X

# A local in the value of a `live`, and a `loop` with its `break` in the value of a `set live`
LvLocalInValue()<transacts>:int =
    var X:int = 2
    live Y:int =
        Z:int = X
        Z + 1
    set live X =
        loop:
            break
        Y
    Y

# A live value of a function, a float and a string
LvKinds()<transacts>:float =
    var F:float = 1.0
    live G:float = F * 2.0
    var S:string = "a"
    live T:string = S
    G

# `set live` of a `var` member, in a method
lv_class := class:
    var Total:int = 0
    Track(Source:int)<transacts>:int =
        var Local:int = Source
        set live Total = Local + 1
        Total
