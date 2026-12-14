# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Who can write a `var` member, and which members of a class, a struct and an interface have a value or a body. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# The write level of a `var` member of a class: none, each level, with and without a level on the definition
dv_class<public> := class:
    var DvDefault:int = 0
    var DvDefaultPublic<public>:int = 0
    var DvDefaultPrivate<private>:int = 0
    var<public> DvPublic:int = 0
    var<public> DvPublicPublic<public>:int = 0
    var<protected> DvProtected<public>:int = 0
    var<protected> DvProtectedNoLevel:int = 0
    var<internal> DvInternal<public>:int = 0
    var<internal> DvInternalNoLevel:int = 0
    var<private> DvPrivate<public>:int = 0
    var<private> DvPrivateNoLevel:int = 0
    var<private> DvBothPrivate<private>:int = 0
    var<private> DvNoValue<public>:int

# A scoped write level: by path, with a path that names nothing, and by name
dv_level := scoped{/incremental.test/SemaCorpus/Main}

dv_scoped<public> := class:
    var<scoped{/incremental.test/SemaCorpus/Main}> DvScoped<public>:int = 0
    var<scoped{/incremental.test/SemaCorpus/Main, /elsewhere.test/NotHere}> DvScopedUnresolved:int = 0
    var<dv_level> DvNamedScoped<public>:int = 0

# A write level wider than the level of the definition, and one with a qualifier
dv_wider<public> := class:
    var<public> DvWider<internal>:int = 0
    var<public> DvWiderPrivate<private>:int = 0
    var<protected> DvWiderProtected<private>:int = 0
    var<(/Verse.org/Verse:)private> DvQualified<public>:int = 0

# In a class that is not public, and in one with a type parameter
dv_internal := class:
    var<private> DvInInternal:int = 0
    var DvInInternalDefault<protected>:int = 0

dv_parametric(t:type) := class:
    var<protected> DvOfParameter<public>:?t = false
    var DvOfParameterDefault:?t = false

# The `var` members of an interface: each level, with and without a value
dv_interface<public> := interface:
    var DvIDefault:int = 0
    var<public> DvIPublic<public>:int = 0
    var<protected> DvIProtected<public>:int = 0
    var<internal> DvIInternal:int = 0
    var<private> DvIPrivate<public>:int = 0
    var DvINoValue<public>:int

# Data members and methods of a class with and without a value or a body
dm_class<public> := class<abstract>:
    DmNoDefault<public>:int
    DmDefault<public>:int = 1
    var DmVarNoDefault<public>:int
    var DmVarDefault:int = 2
    DmAbstract<public>():int
    DmBody<public>():int = 1
    DmParamDefault<public>(X:int, ?Y:int = 2):int = X + Y
    DmEffects()<transacts><decides>:void

dm_sub := class<abstract>(dm_class):
    DmSubData:int = 5
    DmSubMethod():int = 6

# Of an interface
dm_interface<public> := interface:
    DmIData<public>:int
    DmIDataDefault:int = 3
    DmIMethod<public>():void
    DmIMethodBody<public>():void = {}

# Of a struct
dm_struct<public> := struct:
    DmSData:int
    DmSDataDefault:int = 4

# Of a class and an interface with a type parameter
dm_parametric(t:type) := class<abstract>:
    DmPData<public>:t
    DmPOption:?t = false
    DmPMethod(X:t):t
    DmPMethodBody(X:t):t = X

dm_parametric_interface(t:type) := interface:
    DmPIData<public>:t
    DmPIMethod(X:t):t
    DmPIMethodBody(X:t):?t = false
