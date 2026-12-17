# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A class written in the value domain of data of a module, with methods: a body with no call, a body that names a parameter, and a method that names another member. And calls where a type is written that are types: an instance of a parametric type as the type of data, under a type former and as a super type. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

CdtMethod:?(cdt_with_method := class{G():int = 1}) = false
CdtParameter:?(cdt_with_parameter := class{H(A:int):int = A + 1}) = false
CdtMember:?(cdt_with_member := class{B:int = 2, K():int = B}) = false
cdt_parametric(t:type) := class<computes>{A:?t = false}
cdt_sub := class<computes>(cdt_parametric(int)){}
CdtInstance:cdt_parametric(int) = cdt_parametric(int){}
CdtOptionInstance:?cdt_parametric(float) = false
