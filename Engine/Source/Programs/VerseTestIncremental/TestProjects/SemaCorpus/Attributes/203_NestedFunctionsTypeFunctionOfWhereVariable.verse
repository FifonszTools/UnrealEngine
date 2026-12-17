# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A function written in a body with a call of a type function whose body is its own type variable, given a type variable of its own `where` and of the function around it.

ntw_id(u:type) := u

NtwOwnVariable():int =
    G(X:ntw_id(t) where t:type):t = X
    G(1)

NtwVariableAround(X:t where t:type):t =
    G(Y:ntw_id(t)):ntw_id(t) = Y
    G(X)

NtwBoth(X:t where t:type):t =
    G(Y:ntw_id(t), Z:ntw_id(t2) where t2:type):t2 = Z
    G(X, X)
