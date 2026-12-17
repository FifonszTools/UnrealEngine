# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions written in a body with no return type and no parameter, whose body is a type: called as the type of a local, as a value and as a statement, the function as a value, under type formers, and called as a type beside uses of the function as a value.

NpTypeOfLocal():void =
    d() := int
    Y:d() = 1

NpUnused():void =
    d() := int

NpArray():void =
    d() := []int
    Y:d() = array{1}

NpCalledAsValue():void =
    d() := int
    T := d()

NpFunctionAsValue():void =
    d() := int
    Z := d

NpDataRead():int =
    d() := int
    Y:d() = 1
    Y + 1

NpCalledAsStatement():void =
    d() := int
    d()

NpTwoLocals():void =
    d() := int
    Y:d() = 1
    W:d() = 2

NpResult():type =
    d() := int
    d()

NpFunctionWhereTypeFunctionExpected():void =
    d() := int
    Z:type{_():type} = d

NpFunctionAsArgument():void =
    d() := int
    G(H:type{_():type}):void = {}
    G(d)

NpOption():void =
    d() := int
    Z:?d() = false

NpArrayOf():void =
    d() := int
    Z:[]d() = array{}

NpInBlock():void =
    block:
        d() := int
        Y:d() = 1

NpTwoCalls():void =
    d() := int
    Z := array{d(), d()}

NpOuterVariable(X:t where t:type):t =
    d() := t
    Y:d() = X
    Y

NpFunctionWhereSubtypeExpected():void =
    d() := int
    G(H:type{_():subtype(comparable)}):void = {}
    G(d)

NpValueThenType():void =
    d() := int
    Z:type{_():type} = d
    Y:d() = 1
    W:int = Y

NpArgumentThenType():void =
    d() := int
    G(H:type{_():subtype(comparable)}):void = {}
    G(d)
    Y:d() = 1
    W:int = Y

NpValueWhereAnyExpected():void =
    d() := int
    Z:type{_():any} = d
    Y:d() = 1
    W:int = Y

NpArrayWhereSubtypeExpected():void =
    d() := []int
    Z:type{_():subtype([]comparable)} = d
    Y:d() = array{1}
    W:[]int = Y

NpDataCalled():void =
    d() := int
    Z := d
    T := Z()

NpTwiceInArray():void =
    d() := int
    A := array{d, d}
    Y:d() = 1
    W:int = Y

NpTypeBeforeAndAfterValue():void =
    d() := int
    Y:d() = 1
    Z:type{_():subtype(comparable)} = d
    W:d() = 2
    V:int = Y + W

NpArgumentOfTypeVariable():void =
    d() := int
    G(H:type{_():t} where t:type):t = H()
    T := G(d)
    Y:d() = 1
