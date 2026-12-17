# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The published definitions the checks of a pair past its type compare with those of package Main: each change Main makes is a compatible one.

# A definition may become more accessible, and a protected member public
CqWidened<internal>():void = {}
cq_access<public> := class:
    Hidden<private>:int = 0
    Guarded<protected>:int = 0
    Kept<private>:int = 0

# A persistable class with a private member, and an internal one, with the scopes they had
cq_saved<public> := class<final><persistable>:
    Count<private>:int = 0
cq_saved_internal<internal> := class<final><persistable>:
    Count:int = 0
cq_module<public> := module:
    cq_saved_inside<internal> := class<final><persistable>:
        Count:int = 0

# A constructor may become more accessible
cq_made<public> := class<internal>{}
cq_contract<public> := interface<internal>{}

# A final instance member may lose `final`
cq_final<public> := class:
    Field<public><final>:int = 0
    Method<public><final>():void = {}

# A class and an interface may gain a field with a default value and a method with an implementation
cq_gains<public> := class<abstract>{}
cq_gains_contract<public> := interface{}
cq_gains_parametric<public>(t:type) := class{}

# A final class with no super type may become a struct, and a struct keeps its fields
cq_struct<public> := class<final>{}
cq_fields<public> := struct:
    X<public>:int = 0

# A class may lose `final` and `abstract`, and gain `unique` and `final_super`
cq_was_final<public> := class<final>{}
cq_was_abstract<public> := class<abstract>{}
cq_unique<public> := class{}
cq_base<public> := class{}
cq_gains_final_super<public> := class(cq_base){}

# A `final_super` class keeps its super types, and may gain a super interface
cq_first<public> := interface{}
cq_second<public> := interface{}
cq_final_super<public> := class<final_super>(cq_base, cq_first){}

# An instance member may gain a default value
cq_default<public> := class:
    X<public>:int

# An open enumeration and an open union may be reordered, closed ones stay
cq_open<public> := enum<open>{One, Two}
cq_closed<public> := enum{One, Two}
cq_open_union<public> := union<open>{Number:int, Text:string}
cq_closed_union<public> := union{Number:int, Text:string}

# An alias keeps its value: a type, a class of the package, and a module of the package
cq_array<public> := []int
cq_alias<public> := cq_base
cq_target<public> := module{}
cq_import<public> := import(/incremental.test/SemaCorpus/Main/cq_target)

# An override the class no longer has constrains the member the class inherits
cq_over_base<public> := class:
    Method<public>():cq_over_base = Self
cq_over<public> := class(cq_over_base):
    Method<override>():cq_over_base = Self
