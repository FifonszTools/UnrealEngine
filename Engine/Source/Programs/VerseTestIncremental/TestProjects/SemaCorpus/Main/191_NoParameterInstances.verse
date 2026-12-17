# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions with no return type and no parameter whose body is a call of a parametric class or interface.

npi_face(t:type) := interface:
    Get():t
npi_face() := npi_face(int)
npi_impl := class(npi_face()):
    Get<override>():int = 1
NpiData:?npi_face() = false
NpiTake(X:npi_face()):int = X.Get()
NpiGive(X:npi_impl):npi_face() = X
NpiBoth(X:npi_face()):npi_face(int) = X
NpiBack(X:npi_face(int)):npi_face() = X

# A class, and a function of another name
npi_box(t:type) := class:
    Value:t
npi_box() := npi_box(int)
npi_ints() := npi_box(int)
NpiC(X:npi_box()):npi_ints() = X
NpiD(X:npi_ints()):int = X.Value
npi_sub := class(npi_box()):
    Other:int = 0

# The function with no parameter first, two parameters, formers as arguments
npi_pair() := npi_pair([]int, tuple())
npi_pair(t:type, u:type) := class:
    First:t
    Second:u
NpiP(X:npi_pair()):[]int = X.First
NpiQ(X:npi_pair([]int, tuple())):npi_pair() = X

# In a module body
NpiMod := module:
    npi_in<public>(t:type) := class:
        Value<public>:t
    npi_in<public>() := npi_in(int)
    NpiR(X:npi_in()):int = X.Value
    NpiS(X:npi_in()):npi_in(int) = X

# Used in a body
NpiU(Y:npi_box(int)):int =
    X:npi_box() = Y
    X.Value

# Three functions of the name
npi_three(t:type) := class:
    Value:t
npi_three(t:type, u:type) := class:
    Value:t
    Other:u
npi_three() := npi_three(int, float)
NpiV(X:npi_three()):float = X.Other

# A parameter in a contravariant place, and one in both
npi_sink(t:type) := interface:
    Put(X:t):void
npi_sink() := npi_sink(int)
NpiSink(X:npi_sink(), Y:int):void = X.Put(Y)
npi_both(t:type) := interface(npi_face(t), npi_sink(t)) {}
npi_both() := npi_both(int)
NpiBothWays(X:npi_both()):int =
    X.Put(X.Get())
    X.Get()
