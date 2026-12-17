# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Keys of map types that are made of a type variable of the signature they are written in: the key is comparable by the
# bound of the variable, which is known once the signature is analyzed.

mkt_c(u:type) := class<unique>{A : u}

MktOption(Y:[?t]int where t:subtype(comparable)):int = Y.Length
MktPlain(Y:[t]int where t:subtype(comparable)):int = Y.Length
MktClass(Y:[mkt_c(t)]int where t:type):int = Y.Length
MktExplicit(t:subtype(comparable), Y:[?t]int):int = Y.Length
MktTwo(Y:[?t]u, Z:[u]t where t:subtype(comparable), u:subtype(comparable)):int = Y.Length
MktValue(Y:[int]?t where t:type):int = Y.Length
MktReturn(Y:t, Z:[?t]int where t:subtype(comparable)):[?t]int = Z
MktFirst(Y:[?t]int, Z:t where t:subtype(comparable)):int = Y.Length
mkt_d := class:
    Count(Y:[?t]int where t:subtype(comparable)):int = Y.Length
MktCall(X:int):int = MktOption(map{option{X} => 1})
