# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions written in a body with type variables, of a `where` and of an explicit type parameter, and with parameters that are `?Name`, have a default, are in a tuple or are a function whose parameter has a name.

TvWhere(X:int):int =
    G(Y:t where t:type):t = Y
    G(X)

TvTwo(X:int):int =
    G(Y:t, Z:u where t:type, u:type):t = Y
    G(X, 1.0)

TvArray(X:int):int =
    G(Y:[]t where t:type):int = Y.Length
    G(array{X})

TvBound(X:int):logic =
    G(Y:t, Z:t where t:subtype(comparable)):logic = logic{Y = Z}
    G(X, 1)

TvExplicit(X:int):int =
    G(t:type, Y:t):t = Y
    G(int, X)

TvLocal(X:int):int =
    G(Y:t where t:type):t =
        Z:t = Y
        Z
    G(X)

TvOuter(X:t where t:type):t =
    G(Y:t):t = Y
    G(X)

TvTwice(X:int):float =
    G(Y:t where t:type):t = Y
    G(X)
    G(1.0)

TvNamed(X:int):int =
    G(Y:int, ?Z:int):int = Y + Z
    G(X, ?Z := 2)

TvDefault(X:int):int =
    G(Y:int, ?Z:int = 1):int = Y + Z
    G(X) + G(X, ?Z := 2)

TvDefaults(X:int):int =
    G(?A:int = 1, ?B:int = 2):int = A + B
    G(?B := X)

TvDefaultReadsOuter(X:int):int =
    G(?Z:int = X):int = Z
    G()

TvDefaultReadsLocal(X:int):int =
    L:int = X
    G(?Z:int = L):int = Z
    G()

TvDefaultReadsParameter(X:int):int =
    G(A:int, ?Z:int = A):int = Z
    G(X)

TvTuple(X:int):int =
    G(Y:int, (A:int, B:int)):int = Y + A + B
    G(X, (2, 3))

TvFunctionParameter(X:int):int =
    G(H(A:int):int):int = H(1)
    K(Z:int):int = Z
    G(K)

TvFunctionParameterNamed(X:int):int =
    G(H(?A:int):int):int = H(?A := 1)
    K(?A:int):int = A
    G(K)

tv_bound := subtype(comparable)
tv_type := type

TvExplicitDefault():int =
    G(t:type, X:t, ?Y:int = 1):int = Y
    G(int, 2)

TvExplicitDefaultGiven():int =
    G(t:type, X:t, ?Y:int = 1):int = Y
    G(int, 2, ?Y := 3)

TvExplicitDefaultReadsParameter():void =
    G(t:type, X:t, ?Y:t = X):t = Y
    G(int, 1)

TvExplicitDefaultArray():void =
    G(t:type, X:t, ?Y:[]t = array{}):[]t = Y
    G(int, 1)

TvExplicitDefaultReadsLocal():int =
    Z:int = 1
    G(t:type, X:t, ?Y:int = Z):int = Y
    G(int, 2)

TvExplicitBoundIsAlias():int =
    G(u:tv_bound, X:u):u = X
    G(int, 1)

TvExplicitBoundIsTypeAlias():int =
    G(u:tv_type, X:u):u = X
    G(int, 1)
