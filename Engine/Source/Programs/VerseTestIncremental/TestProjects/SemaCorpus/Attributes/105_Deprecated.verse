# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Deprecated definitions, in a package whose Verse path is one of Epic's, where `deprecated` may be named: each kind of definition with `@deprecated` and with a message, members of a deprecated module, deprecated members of a class, a deprecated definition used by a deprecated one, an override of a deprecated method, and a `using` whose `@deprecated` acknowledges a deprecated module. `107_DeprecatedUses.verse` uses them. Every definition here is valid: `semacompare Attributes` lists no glitch of this file, and every fact it lists of it is expected to be `same` but the digest lines of a definition whose `@deprecated{..}` has arguments, which are not handled.

@deprecated
dpr_class<public> := class{}
@deprecated{Message := "Use dpr_live_class."}
dpr_class_message<public> := class{}
@deprecated
dpr_struct<public> := struct{DprField<public>:int = 0}
@deprecated
dpr_interface<public> := interface{}
@deprecated
dpr_enum<public> := enum{DprFirst, DprSecond}
@deprecated
DprData<public>:int = 0
@deprecated{Message := "Use DprLiveFunction."}
DprFunction<public>():int = 1
@deprecated
dpr_alias<public> := int

# What is in a deprecated module is deprecated
@deprecated{Message := "Use dpr_live_module."}
dpr_module<public> := module:
    DprInModule<public>:int = 2
    dpr_in_module_class<public> := class{}
    dpr_inner<public> := module:
        DprInInner<public>():int = 3
dpr_live_module<public> := module:
    DprInLive<public>:int = 4

# Deprecated members of a class that is not
dpr_live_class<public> := class:
    @deprecated
    DprMember<public>:int = 0
    @deprecated
    DprMethod<public>():int = 5
    DprLiveMethod<public>():int = 6

# A deprecated definition uses a deprecated one
@deprecated
DprUser<public>():int = DprFunction() + DprData
@deprecated
dpr_user_class<public> := class(dpr_class){DprUserField<public>:dpr_struct = dpr_struct{}}

# An override of a deprecated method has no marker
dpr_base<public> := class:
    @deprecated
    DprOverridden<public>():int = 7
dpr_derived<public> := class(dpr_base):
    DprOverridden<override>():int = 8

# A `using` whose `@deprecated` acknowledges the deprecated module it names
@deprecated
using{dpr_module}
@deprecated
using{/UnrealEngine.com/SemaCorpusAttributes/dpr_module/dpr_inner}
using{dpr_live_module}
DprLiveUser<public>():int = DprInLive

# A module with a deprecated member whose type is of a deprecated module: the digest writes the `using` of that module with `@deprecated`
dpr_digest_user<public> := module:
    @deprecated
    using{/UnrealEngine.com/SemaCorpusAttributes/dpr_module}
    @deprecated
    DprDigestField<public>:?dpr_in_module_class = false
