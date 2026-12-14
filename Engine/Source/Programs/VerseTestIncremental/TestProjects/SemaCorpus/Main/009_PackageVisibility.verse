# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names that have two definitions, one of them in package Unseen (Unseen/Unseen.verse), which Main does not depend on and is at the module around Main's root module: each means the definition Main sees. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Main's own class and alias, where Unseen has a class and an alias of the names
visibility_class := class{}
visibility_alias := int
VisibilityOwnClass:?visibility_class = false
VisibilityOwnAlias:visibility_alias = 1
VisibilityOwnSignature(C:visibility_class, A:[]visibility_alias):?visibility_class = false

# Main's own class, where Unseen has a module of the name
VisibilityModule := class{}
VisibilityOwnClassNotModule:?VisibilityModule = false

# A class and an alias of package Digest, which Main depends on, where Unseen has a class and an alias of the names in the same module
VisibilityDigestClass:?digest_class = false
VisibilityDigestAlias:digest_alias = 1
VisibilityDigestSignature(C:digest_class):digest_alias = 1

# A `module` definition of package Digest by name, where Unseen has a class of the name
VisibilityDigestModule<scoped{DigestModule}>:int = 1
