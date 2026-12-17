# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Calls of extension methods: declared `(X:t).F(..)` and called `V.F(..)`, where the value before the dot goes before the arguments; of an integer, a tuple, an array, an option, a class, a subclass, an interface, a struct and an enumeration; in a class through `Self` and with no context, where `Self` is the value; overloaded by the type of the value, with a member of the same name and with a function of the module; from a module that is used, from a class's own scope and from an enclosing module; failable, parametric, with a named argument and with one tuple for the arguments; and the built-in ones. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

ext_base := class:
    X:int = 0
    ExtGet(I:int):int = I
    ExtMemberTwice():int = X.ExtTwice()

ext_derived := class(ext_base):
    ExtThroughSelf():int = Self.ExtGetX()
    ExtNoContext():int = ExtGetX()
    ExtNoContextArgument():int = ExtAddX(1)
    ExtPickBoth():int = ExtPick(1) + ExtPick(1.0)
    ExtInBlock():int =
        if (X > 0):
            Self.ExtGetX() + ExtGetX()
        else:
            0

ext_interface := interface:
    ExtValue():int
    ExtInterfaceNoContext():int = ExtValueTwice()

ext_implementation := class(ext_interface):
    ExtValue<override>():int = 1

ext_struct := struct:
    X:int = 0

ext_enum := enum{A, B}

ext_owner := class:
    (I:int).ExtOwned()<computes>:int = 2 * I
    ExtCallOwned():int = 1.ExtOwned()

ext_parametric(t:type) := class:
    X:int = 0
    ExtParametricMember():int = X.ExtTwice()

(I:int).ExtTwice()<computes>:int = 2 * I
(I:int).ExtPlus(J:int)<computes>:int = I + J
(I:int).ExtPlus2(J:int, K:int)<computes>:int = I + J + K
(I:int).ExtOpt(J:int, ?K:int = 0)<computes>:int = I + J + K
(I:int).ExtPositive()<computes><decides>:int = I > 0
(I:int).ExtShow()<computes>:int = I
(F:float).ExtShow()<computes>:int = 0
(AB:tuple(int, int)).ExtSum()<computes>:int = AB(0) + AB(1)
(A:[]int).ExtFirst()<computes><decides>:int = A[0]
(O:?int).ExtOr(I:int)<computes>:int = O? or I
(X:t where t:type).ExtSame()<computes>:t = X
(C:ext_base).ExtGetX():int = C.X
(C:ext_base).ExtAddX(I:int):int = C.X + I
(C:ext_base).ExtGet(F:float):int = 0
(C:ext_base).ExtPick(I:int):int = C.X + I
ExtPick(F:float):int = 0
(I:ext_interface).ExtValueTwice():int = 2 * I.ExtValue()
(S:ext_struct).ExtStructX()<computes>:int = S.X
(E:ext_enum).ExtIsA()<computes><decides>:void = E = ext_enum.A

ExtProvider<public> := module:
    (I:int).ExtProvided<public>()<computes>:int = 3 * I

ExtUser := module:
    using{ExtProvider}
    ExtUseProvided(I:int):int = I.ExtProvided()
    ExtUseOuter(I:int):int = I.ExtTwice()

ExtOfParameter(I:int):int = I.ExtTwice()
ExtOfLiteral():int = 3.ExtTwice()
ExtOfLocal():int =
    X := 3
    X.ExtTwice()
ExtOfVar()<transacts>:int =
    var X:int = 3
    set X = X.ExtTwice()
    X.ExtTwice()
ExtArgument(I:int):int = I.ExtPlus(2)
ExtTwoArguments(I:int):int = I.ExtPlus2(2, 3)
ExtTupleForArguments(I:int):int =
    Y := (2, 3)
    I.ExtPlus2(Y)
ExtNamedArgument(I:int):int = I.ExtOpt(1) + I.ExtOpt(1, ?K := 2)
ExtFailable(I:int)<decides>:int = I.ExtPositive[]
ExtOfFailable(A:[]int)<decides>:int = A[0].ExtTwice()
ExtChained(I:int):int = I.ExtTwice().ExtTwice()
ExtByType():int = 1.ExtShow() + (1.0).ExtShow()
ExtOfTuple():int = (10, 2).ExtSum()
ExtOfArray(A:[]int)<decides>:int = A.ExtFirst[]
ExtOfOption(O:?int):int = O.ExtOr(1)
ExtParametric(I:int):int = I.ExtSame()
ExtOfClass(C:ext_base):int = C.ExtGetX()
ExtOfSubclass(D:ext_derived):int = D.ExtGetX()
ExtMemberChosen(C:ext_base):int = C.ExtGet(1)
ExtMethodChosen(C:ext_base):int = C.ExtGet(1.0)
ExtOfInterface(C:ext_implementation):int = C.ExtValueTwice()
ExtOfStruct(S:ext_struct):int = S.ExtStructX()
ExtOfEnum()<decides>:void = ext_enum.A.ExtIsA[]
ExtBuiltInToBits(X:float):int = X.ToBits()
ExtBuiltInToFloat(I:int)<decides>:float = I.BitsToFloat[]
