# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attribute expressions, the declarations side: the forms the checks of a definition's attributes read where they report nothing.

using{/UnrealEngine.com/SemaCorpusAttributes}

# An enumeration with `open` or `closed` once, and with neither
ae_open := enum<open>{AeOpenFirst, AeOpenSecond}
ae_closed := enum<closed>{AeClosedFirst}
ae_neither := enum{AeNeitherFirst}
ae_open_public<public> := enum<open>:
    AeOpenPublicFirst
@ac_enum
ae_open_attributed := enum<open>{AeOpenAttributedFirst}

# The macro of a type or a module definition: attributes on the name of `class`, `struct`, `interface` and `enum`, and none on the macro itself
ae_class := class<final><concrete>{}
ae_struct := struct<computes>{}
ae_interface := interface{}
ae_unique := class<unique>{}
ae_module := module{}
ae_module_public<public> := module:
    AeModuleData<public>:int = 0
ae_function_type := type{_():void}
ae_level := scoped{ae_module}

# A `using` with no attribute, of a module and of a path
using{ae_module_public}
using{/Verse.org/Random}
AeUsesUsing:int = AeModuleData

# Attributes of each kind on one definition: `@..` before it, on its name, on the macro's name and as an effect
@ac_class
ae_all<ac_name><public> := class<ac_class_macro><abstract>{}
@ac_data
AeData<public>:int = 0
@ac_function
AeFunction<public>()<computes>:int = 0
ae_members := class:
    @ac_data
    AeMember<public>:int = 0
    AeFinal<final><public>:int = 0
    @ac_function
    AeMethod<public>()<computes>:int = AeMember
    AeFinalMethod<final>():void = {}
    var AeVar<private>:int = 0
ae_struct_members := struct:
    @ac_data
    AeStructMember<public>:int = 0
