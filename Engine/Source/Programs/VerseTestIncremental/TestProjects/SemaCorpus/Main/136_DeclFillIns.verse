# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Type aliases whose value names a type that is defined separately, and data members that override where no value domain is a function: of a class, of an interface the class itself brings in, and of an interface beside a super class that does not have it.

dfi_struct := struct{X:int = 1}
dfi_struct_alias := dfi_struct
dfi_alias_of_alias := dfi_struct_alias
dfi_module := module{dfi_inner<public> := class{}; dfi_inner_alias<public> := dfi_inner}

DfiSum():int = dfi_struct{}.X + dfi_struct_alias{}.X + dfi_alias_of_alias{}.X

dfi_interface := interface:
    var Value:int
    Name:int

dfi_base := class:
    Count:int = 1
    Next:?dfi_base = false

dfi_derived := class(dfi_base):
    Count<override>:int = 2
    Next<override>:?dfi_derived = false

dfi_first := class(dfi_interface):
    var Value<override>:int = 0
    Name<override>:int = 1

dfi_second := class(dfi_first):
    var Value<override>:int = 3
    Name<override>:int = 4

dfi_beside := class(dfi_base, dfi_interface):
    var Value<override>:int = 5
    Name<override>:int = 6
    Count<override>:int = 7
