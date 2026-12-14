# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The digest of package Digest, which is compiled from it. Its members are members of the module around Main's root module, and Main/003_DigestMembers.verse names them.
digest_class<public> := class<public>:
    Field<public>:int = external {}
digest_struct<public> := struct<public>:
    X<public>:int = external {}
digest_interface<public> := interface<public>:
    Method<public>():void
digest_enum<public> := enum<public>:
    A
    B
digest_fn<public> := type{_(:int):int}
digest_alias<public> := int
DigestData<public>:int = external {}
DigestFunc<public>(X:int):int = external {}
DigestModule<public> := module:
    digest_inner_class<public> := class<public>:
    DigestInnerData<public>:?digest_class = external {}
    DigestDeep<public> := module:
        digest_deep_class<public> := class<public>:
DigestUsing<public> := module:
    digest_using_class<public> := class<public>:
    DigestUsingDeep<public> := module:
        digest_using_deep_class<public> := class<public>:
digest_var_class<public> := class<abstract><public>:
    var DigestVar<public>:int = external {}
    var<private> DigestVarPrivate<public>:int = external {}
    var<protected> DigestVarProtected<public>:int = external {}
    var<internal> DigestVarInternal<public>:int = external {}
    DigestNoDefault<public>:int
    DigestMethod<public>():int = external {}
    DigestAbstract<public>():int
digest_var_interface<public> := interface<public>:
    var<protected> DigestIVar<public>:int = external {}
    DigestIMethod<public>():void
    DigestIMethodBody<public>():void = external {}
# Data and data members whose type is a class, a struct or an interface
DigestClassData<public>:digest_class = external {}
digest_holder<public> := class<public>:
    HeldClass<public>:digest_class = external {}
    HeldStruct<public>:digest_struct = external {}
    HeldInterface<public>:digest_interface = external {}
    var HeldVar<public>:digest_class = external {}
