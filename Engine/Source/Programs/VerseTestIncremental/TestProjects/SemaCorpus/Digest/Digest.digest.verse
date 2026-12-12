# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The digest of package Digest, which is compiled from it. Its members are members of the module around Main's root module, and Main/DigestMembers.verse names them.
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
