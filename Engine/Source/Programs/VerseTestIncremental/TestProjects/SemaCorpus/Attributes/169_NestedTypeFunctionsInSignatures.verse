# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions written in a body whose signature, or whose body with no return type, calls a type function of the body written before it: as the type of a parameter and of the result, under type formers, in a tuple, in the bound of a type variable, given a type variable, in a function of the body, in a block, in a `for` and in a method.

NsParam():int =
    d(u:type) := u
    G(X:d(int)):int = X
    G(1)

NsParamAndResult():int =
    d(u:type) := u
    G(X:d(int)):d(int) = X
    G(1)

NsTypeFunctionArray():void =
    d(u:type) := u
    e(v:type) := []d(v)
    Y:e(int) = array{1}

NsTypeFunctionCall():void =
    d(u:type) := u
    e(v:type) := d(v)
    Y:e(int) = 1

NsNoParameter():int =
    d() := int
    G(X:d()):d() = X
    G(1)

NsInFunctionOfBody():int =
    d(u:type) := u
    H():int =
        G(X:d(int)):int = X
        G(1)
    H()

NsInBlock():int =
    d(u:type) := u
    block:
        G(X:d(int)):int = X
        G(1)

NsOptionResult():?int =
    d(u:type) := u
    G(X:int):?d(int) = option{X}
    G(1)

NsGivenTypeVariable():int =
    d(u:type) := u
    G(X:d(t) where t:type):t = X
    G(1)

NsThird():void =
    d(u:type) := u
    e(u:type) := []u
    g(u:type) := e(d(u))
    Y:g(int) = array{1}

NsEnclosingTypeVariable(X:t where t:type):t =
    d(u:type) := u
    G(Y:d(t)):d(t) = Y
    G(X)

ns_class := class:
    M():int =
        d(u:type) := u
        G(X:d(int)):int = X
        G(1)

NsRecursive():int =
    d(u:type) := u
    G(X:d(int)):int = if (X > 0) then G(X - 1) else 0
    G(1)

NsFunctionAsArgument():int =
    d(u:type) := u
    G(X:d(int)):d(int) = X
    H(K(:int):int):int = K(1)
    H(G)

NsDefault():int =
    d(u:type) := u
    G(?X:d(int) = 1):int = X
    G()

NsTuple():int =
    d(u:type) := u
    G(X:tuple(d(int), d(float))):int = X(0)
    G((1, 1.0))

NsEffects()<decides><transacts>:int =
    d(u:type) := u
    G(X:d(int))<decides><transacts>:d(int) = X > 0
    G[1]

NsNoParameterInTypeFunction():void =
    d() := int
    e(u:type) := tuple(u, d())
    Y:e(float) = (1.0, 1)

NsFunctionType():void =
    d(u:type) := u
    e(u:type) := type{_(:d(u)):d(u)}
    G(X:int):int = X
    Y:e(int) = G

NsThreeDeep():int =
    d(u:type) := u
    H():int =
        e(u:type) := []u
        K():int =
            G(X:d(int), Y:e(int)):int = X + Y.Length
            G(1, array{1})
        K()
    H()

NsInFor():void =
    for (I := 0..1):
        d(u:type) := u
        G(X:d(int)):int = X
        G(I)

NsBlockInFunctionOfBody():int =
    d(u:type) := u
    H():int =
        block:
            G(X:d(int)):int = X
            G(1)
    H()

NsTwoBlocks():void =
    block:
        d(u:type) := u
        G(X:d(int)):int = X
        G(1)
    block:
        d(u:type) := []u
        G(X:d(int)):[]int = X
        G(array{1})

NsUnderFormers():void =
    d(u:type) := u
    G(X:[]d(int), Y:?d(float), Z:[int]d(string)):void = {}
    G(array{1}, option{1.0}, map{1 => "a"})

NsFunctionParameter():int =
    d(u:type) := u
    K(X:int):int = X
    G(H(:d(int)):d(int)):int = H(1)
    G(K)

NsCallGivenItself():int =
    d(u:type) := u
    G(X:d(d(int))):int = X
    G(1)

NsBound():int =
    d(u:subtype(comparable)) := u
    G(X:d(int)):int = X
    G(1)

NsInBoundOfTypeVariable():int =
    d(u:type) := u
    G(X:t where t:subtype(d(int))):t = X
    G(1)

NsCallOfCall():void =
    d(u:type) := []u
    e(v:type) := d(d(v))
    Y:e(int) = array{array{1}}

NsFunctionGivenToAnother():int =
    d(u:type) := u
    G1(X:d(int)):d(int) = X
    G2(H(:d(int)):d(int)):int = H(1)
    G2(G1)

NsTypeVariableTwice():int =
    d(u:type) := u
    G(X:d(t), Y:t where t:type):t = X
    G(1, 2)

NsDefaultData():int =
    d(u:type) := u
    G(?X:int = block{Y:d(int) = 1; Y}):int = X
    G()

NsTupleOfCalls():void =
    d(u:type) := ?u
    e(v:type, w:type) := tuple(d(v), d(w))
    Y:e(int, float) = (option{1}, option{1.0})
