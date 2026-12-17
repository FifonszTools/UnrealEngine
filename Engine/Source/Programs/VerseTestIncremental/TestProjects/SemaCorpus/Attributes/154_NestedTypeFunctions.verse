# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions written in a body with no return type whose body is a type expression, and uses of them; and the type variable of the function around used as a value by a function written in it; and closed functions written in a body.

TfUnused():void =
    d(u:type) := u

TfArray():void =
    d(u:type) := []u
    Y:d(int) = array{1}

TfResult():type =
    d(u:type) := u
    d(int)

TfOuterVariable(X:t where t:type):void =
    d(u:type) := tuple(t, u)
    Y:d(int) = (X, 1)

TfVariableAsResult(X:t where t:type):type =
    G():type = t
    G()

TfExplicitAsResult(t:type, X:t):type =
    G():type = t
    G()

TfVariableOfLocal(X:t where t:type):void =
    G():void =
        Z:t = X
    G()

TfVariableAsValue(X:t where t:type):void =
    G():void =
        T := t
    G()

TfTwoLevels(X:t where t:type):type =
    G():type =
        H():type = t
        H()
    G()

TfClosed(X:int):int =
    G(Y:int)<closed>:int = Y
    G(X)

TfClosedReadsParameter(X:int):int =
    G(Y:int)<closed>:int = X + Y
    G(1)

TfClosedReadsVar()<transacts>:void =
    var X:int = 1
    G(Y:int)<closed><reads>:int = X + Y
    Z:int = G(2)

TfClosedCalls(X:int):int =
    H(Y:int):int = Y
    G(Y:int)<closed>:int = H(Y)
    G(X)

TfDataRead():void =
    d(u:type) := u
    Y:d(int) = 1
    Z:int = Y

TfDataAsOperand():int =
    d(u:type) := u
    Y:d(int) = 1
    Y + 1

TfDataVar()<transacts>:void =
    d(u:type) := u
    var Y:d(int) = 1
    set Y = 2

TfDataOfOuterVariable(X:t where t:type):t =
    d(u:type) := u
    Y:d(t) = X
    Y

TfDataTwoVariables():void =
    d(u:type, v:type) := tuple(u, v)
    Y:d(int, float) = (1, 2.0)
    Z:float = Y(1)

TfDataAsArgument():int =
    H(X:int):int = X
    d(u:type) := u
    Y:d(int) = 1
    H(Y)

tf_base := class {}
tf_derived := class(tf_base) {}
tf_castable := class<castable> {}

TfBound():void =
    d(u:subtype(comparable)) := u
    Y:d(int) = 1

TfExplicitBound():int =
    G(u:subtype(comparable), X:u):u = X
    G(int, 1)

TfExplicitClassBound():void =
    G(u:subtype(tf_base), X:u):u = X
    G(tf_derived, tf_derived{})

TfExplicitCastable():void =
    G(u:castable_subtype(tf_castable)):void = {}
    G(tf_castable)

TfExplicitBoundInBody():void =
    G(u:subtype(comparable), X:u, Y:u)<decides>:u =
        X = Y
        X

tf_comparable := comparable

TfExplicitBoundNamesParameter():void =
    G(t:type, u:subtype(t), X:u):u = X
    G(comparable, int, 1)

TfExplicitBoundAlias():int =
    G(u:subtype(tf_comparable), X:u):u = X
    G(int, 1)

TfExplicitBoundArray():[]int =
    G(u:subtype([]int), X:u):u = X
    G([]int, array{1})

TfExplicitBoundOuterVariable(Y:t where t:type):void =
    G(u:subtype(t), X:u):u = X
    G(t, Y)

TfExplicitBoundWhereVariable():void =
    G(u:subtype(t), X:u, Y:t where t:type):u = X
    G(int, 1, 2)
