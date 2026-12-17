# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Parameters whose name has a qualifier: a class, an interface and a subclass that have the name, an enumeration, the module, `local`.

pq_class := class:
    PqX:int = 0
pq_interface := interface:
    PqY:int
pq_sub := class(pq_class){}
pq_enum := enum{PqA, PqB}
PqMod := module:
    PqInModule((PqMod:)PqX:int):int = 1
PqOfClass((pq_class:)PqX:int):int = 1
PqOfInterface((pq_interface:)PqY:int):int = 1
PqInherited((pq_sub:)PqX:int):int = 1
PqOfEnum((pq_enum:)PqX:int):int = 1
PqLocal((local:)PqZ:int):int = PqZ
PqTwo((pq_class:)PqX:int, (pq_interface:)PqY:int, PqZ:int):int = PqZ
PqOfFunction(PqG((pq_enum:)PqX:int):int):int = PqG(1)
PqCall():int = PqOfClass(1) + PqOfInterface(2) + PqInherited(3) + PqOfEnum(4) + PqLocal(5) + PqTwo(6, 7, 8)
