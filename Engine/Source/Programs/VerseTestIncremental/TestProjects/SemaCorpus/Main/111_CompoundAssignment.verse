# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `set X += Value` and the other compound assignments: the call each is, and its type. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# `+=`, `-=` and `*=` of an int: each a call of the operator's functions, chosen by the tuple of both sides
CaInt()<transacts>:int =
    var X:int = 1
    set X += 2
    set X -= 3
    set X *= 4
    X

# Of a float; `/=` means one function, which requires the type of the right side
CaFloat()<transacts>:float =
    var F:float = 1.0
    set F += 2.0
    set F -= 3.0
    set F *= 4.0
    set F /= 5.0
    F

# A compound assignment has the type the function returns
CaResult()<transacts>:int =
    var X:int = 1
    Y := set X += 2
    Y

# Of an array and of a string
CaArray()<transacts>:[]int =
    var A:[]int = array{1}
    set A += array{2}
    A

CaString()<transacts>:string =
    var S:string = "a"
    set S += "b"
    S

# Of a `var` member, in a method and through a value
ca_class := class:
    var Count:int = 0
    Bump(N:int)<transacts>:int =
        set Count += N
        set Count *= 2
        Count

CaMember(C:ca_class)<transacts>:void =
    set C.Count += 1

# Of an element of an array
CaElement()<transacts><decides>:void =
    var A:[]int = array{1, 2}
    set A[0] += 5

# The right side is a compound assignment
CaNested()<transacts>:int =
    var X:int = 1
    var Y:int = 2
    set X += (set Y += 1)
    X
