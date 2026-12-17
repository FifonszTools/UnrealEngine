# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Members a class has through a super type that is an instance of a parametric class, named with no context: the member is the instance's.

imc_inherited := module:
    imc_base(t:type) := class:
        Held:t
        var Tally:int = 0
        Read():t = Held
        Pick(X:u, Y:t where u:type):u = X
    imc_mid(t:type) := class(imc_base([]t)):
        Field():[]t = Held
        Call():[]t = Read()
        Own():int = Pick(1, Held)
        Count()<transacts>:int =
            set Tally += 1
            Tally
    imc_leaf := class(imc_mid(int)):
        Field2():[]int = Held
        Call2():[]int = Read()
    imc_plain := class(imc_base(float)):
        Field3():float = Held
        Call3():float = Read()
    imc_face(t:type) := interface:
        Fetch():t
    imc_impl := class(imc_face(int)):
        Fetch<override>():int = 1
        Twice():int = Fetch() + Fetch()
