# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Members of package Digest, which is compiled from its digest (Digest/Digest.digest.verse) and is at the module around Main's root module. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# A class, a struct, an interface, an enum, a function type and a type alias of the digest, by plain name
DigestUseClass:?digest_class = false
DigestUseStruct:?digest_struct = false
DigestUseInterface:?digest_interface = false
DigestUseEnum:?digest_enum = false
DigestUseFn:?digest_fn = false
DigestUseAlias<public>:digest_alias = 1
digest_use_alias := digest_class
DigestUseSignature(C:digest_class, F:digest_fn):digest_alias = 1

# A `module` definition of the digest, by name
DigestUseModule<scoped{DigestModule}>:int = 1

# Data and a function of the digest, named in a body: no query analyzes it, and Legacy accepts it
DigestUseData():int = DigestFunc(DigestData)
