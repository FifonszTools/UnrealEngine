# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What the definitions of package Constraint constrain, each with a change the checks of a pair past its type accept.

# A definition may become more accessible, and a protected member public
CqWidened<public>():void = {}
cq_access<public> := class:
    Hidden<public>:int = 0
    Guarded<public>:int = 0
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
cq_made<public> := class{}
cq_contract<public> := interface{}

# A final instance member may lose `final`
cq_final<public> := class:
    Field<public>:int = 0
    Method<public>():void = {}

# A class and an interface may gain a field with a default value and a method with an implementation
cq_gains<public> := class<abstract>:
    Field<public>:int = 0
    Method<public>():void = {}
    Hidden<private>:int = 0
cq_gains_contract<public> := interface:
    Method<public>():void = {}
cq_gains_parametric<public>(t:type) := class:
    Field<public>:int = 0

# A final class with no super type may become a struct, and a struct keeps its fields
cq_struct<public> := struct{}
cq_fields<public> := struct:
    X<public>:int = 0

# A class may lose `final` and `abstract`, and gain `unique` and `final_super`
cq_was_final<public> := class{}
cq_was_abstract<public> := class{}
cq_unique<public> := class<unique>{}
cq_base<public> := class{}
cq_gains_final_super<public> := class<final_super>(cq_base){}

# A `final_super` class keeps its super types, and may gain a super interface
cq_first<public> := interface{}
cq_second<public> := interface{}
cq_final_super<public> := class<final_super>(cq_base, cq_first, cq_second){}

# An instance member may gain a default value
cq_default<public> := class:
    X<public>:int = 0

# An open enumeration and an open union may be reordered, closed ones stay
cq_open<public> := enum<open>{Two, One}
cq_closed<public> := enum{One, Two}
cq_open_union<public> := union<open>{Text:string, Number:int}
cq_closed_union<public> := union{Number:int, Text:string}

# An alias keeps its value: a type, a class of the package, and a module of the package
cq_array<public> := []int
cq_alias<public> := cq_base
cq_target<public> := module{}
cq_import<public> := import(/incremental.test/SemaCorpus/Main/cq_target)

# An override the class no longer has constrains the member the class inherits
cq_over_base<public> := class:
    Method<public>():cq_over_base = Self
cq_over<public> := class(cq_over_base){}
