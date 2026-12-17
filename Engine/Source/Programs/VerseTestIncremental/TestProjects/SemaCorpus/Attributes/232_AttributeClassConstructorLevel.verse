# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# An attribute class whose constructor has a scoped access level, used as an attribute in the module the level names; the level is written first

# attribute class constructor level, as written
acl1a_m6s := scoped{Acl1aM6M}

@attribscope_data
acl1a_m6a := class<acl1a_m6s><computes>(attribute){}

Acl1aM6M := module:
    @acl1a_m6a
    Acl1aM6X:int = 0
