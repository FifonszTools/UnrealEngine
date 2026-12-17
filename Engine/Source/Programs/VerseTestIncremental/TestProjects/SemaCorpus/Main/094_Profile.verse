# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `profile`: of a body alone and with a tag that is a string; its value is the value of its body, whose locals are in a scope of the `profile`; a body that fails, a `return` and a `break` in the body; then in other control flow, nested, and in a method. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

ProfTag:string = "Tag"

ProfDecides(X:int)<transacts><decides>:int =
    X > 0
    X

# `profile` of a body alone: its value is the value of the body
ProfPlain():int =
    profile{1}

ProfColon():int =
    profile:
        X := 1
        X + 1

# With a tag: a string literal, and a definition that is a string
ProfTagged():int =
    profile("Tagged"){2}

ProfTaggedColon():int =
    profile("Tagged"):
        2

ProfTagDefinition():int =
    profile(ProfTag){3}

ProfTagParameter(Tag:string):float =
    profile(Tag){1.5}

# Locals of the body are in a scope of the `profile`
ProfLocals():int =
    X := profile("A"){Y := 2; Y + 1}
    Z := profile("B"){X + 1}
    X + Z

ProfVoid():void =
    profile{X := 1; X}

# The body may fail where the `profile` may
ProfFails()<transacts><decides>:int =
    profile{ProfDecides[1]}

ProfInCondition(X:int):int =
    if (profile{X} = 1):
        1
    else:
        0

ProfCompare(X:int):logic =
    logic{profile{X} = 1}

# `return` and `break` out of the body
ProfReturn(X:int):int =
    profile{return X}

ProfBreak():void =
    loop{profile{break}}

# In other control flow, and nested
ProfInFor(Xs:[]int):[]int =
    for (X:Xs){profile{X + 1}}

ProfNested():int =
    profile("Outer"){profile("Inner"){1}}

ProfSet():int =
    var X:int = 0
    set X = profile{X + 1}
    X

ProfStatements():void =
    profile{1; 2}
    profile{1, 2}

ProfDefer():void =
    profile{defer{ProfVoid()}; ProfVoid()}

prof_c := class:
    Field:int = 0

    Method():int =
        profile("Method"){Field + 1}
