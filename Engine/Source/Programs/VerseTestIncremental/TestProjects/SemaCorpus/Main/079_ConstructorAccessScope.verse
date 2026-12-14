# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The accessibility scope of a constructor: a data member with no value in a class whose constructor is not public, where every place that can use the constructor can access the member. The constructor's level constrains first, in the scope the class is written in, then the levels of the class and of what it is in. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# An internal constructor: a member that is internal by default and as written, public, and scoped to the module
cas_internal<public> := class<internal>{CasA:int, CasB<internal>:int, CasC<public>:int, CasD<scoped{/incremental.test/SemaCorpus/Main}>:int}

# A member with a value is not checked
cas_value<public> := class<internal>{CasA<private>:int = 0, CasB<protected>:int = 0}

# A protected constructor of a class in a snippet: a public member, and a member of a class that is internal itself
cas_protected<public> := class<protected>{CasA<public>:int}
cas_protected_internal := class<protected>{CasA:int, CasB<internal>:int}

# A scoped constructor: the module of the class and the modules it names
cas_scope := module{}
cas_scoped<public> := class<scoped{cas_scope}>{CasA:int, CasB<public>:int}

# In a module: an internal and a scoped constructor, and a protected one, which a protected member is as accessible as
cas_module<public> := module:
    cas_in_internal<public> := class<internal>{CasA:int, CasB<public>:int}
    cas_in_scoped<public> := class<scoped{cas_scope}>{CasA<scoped{cas_scope}>:int}
    cas_in_protected<public> := class<protected>{CasA<protected>:int, CasB<public>:int}

# The class of a parametric type, which is in its function
cas_param<public>(t:type) := class<internal>{CasA:t, CasB<public>:t}
cas_param_protected(t:type) := class<protected>{CasA:t}

# An interface and a struct
cas_face<public> := interface<internal>{CasA:int}
cas_struct<public> := struct<internal>{CasA<public>:int}

# A class below one with an internal constructor, and an abstract class
cas_base<public> := class<internal>{CasA<public>:int}
cas_derived<public> := class<internal>(cas_base){CasB:int}
cas_abstract<public> := class<internal><abstract>{CasA:int}
