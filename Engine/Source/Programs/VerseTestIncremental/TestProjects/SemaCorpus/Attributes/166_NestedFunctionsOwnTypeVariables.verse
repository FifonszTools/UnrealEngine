# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions written in a body whose parameters name the function's own type variables: in the bound of another type variable, written before or after it, and in a parameter that is a function, with and without a name on its parameter, of a type variable of a `where`, of an explicit type parameter and of the function around.

OtBoundNamesVariableBefore(X:int):int =
    G(Y:t, Z:u where t:type, u:subtype(t)):u = Z
    G(X, X)

OtBoundNamesVariableAfter():int =
    G(X:u where u:subtype(t), t:type):u = X
    G(1)

OtBoundArrayOfVariable():void =
    G(X:t, Y:u where t:type, u:subtype([]t)):void = {}
    G(1, array{1})

OtFunctionParameter(X:int):int =
    G(H(:t):t where t:type):int = 0
    K(Z:int):int = Z + 1
    G(K)

OtFunctionParameterTwoVariables(X:int):int =
    G(Y:t, H(:t):u where t:type, u:type):u = H(Y)
    K(Z:int):int = Z + 1
    G(X, K)

OtFunctionParameterNamed(X:int):int =
    G(Y:t, H(A:t):u where t:type, u:type):u = H(Y)
    K(Z:int):int = Z + 1
    G(X, K)

OtFunctionParameterTwoParameters(X:int):int =
    G(Y:t, H(:t, :t):t where t:type):t = H(Y, Y)
    K(A:int, B:int):int = A + B
    G(X, K)

OtFunctionParameterExplicit(X:int):int =
    G(t:type, Y:t, H(:t):t):t = H(Y)
    K(Z:int):int = Z + 1
    G(int, X, K)

OtFunctionParameterEffects(X:int)<transacts>:int =
    G(Y:t, H(:t)<transacts>:t where t:type)<transacts>:t = H(Y)
    K(Z:int)<transacts>:int = Z
    G(X, K)

OtFunctionParameterArray(X:int):int =
    G(Y:t, H(:[]t):int where t:type):int = H(array{Y})
    K(Z:[]int):int = Z.Length
    G(X, K)

OtFunctionParameterOfFunction(X:int):int =
    G(Y:t, H(:type{_(:t):t}):t where t:type):t = Y
    X

OtFunctionParameterOuterVariable(Z:t where t:type):void =
    G(H(:t):t):void = {}
