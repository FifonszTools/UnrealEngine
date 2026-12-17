# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attributes a definition has not: the legacy compiler keeps no node of a specifier on a `module{..}` definition after the first explicit one of its module. `semacompare Attributes` lists each of them `unresolved`, and every fact it lists of this file is expected to be `same`.

da_parts<public> := module:
    da_first<public>:int = 1

da_parts<public> := module:
    da_second<public>:int = 2

da_inner<internal> := module:
    da_third<public>:int = 3

da_inner<internal> := module:
    da_fourth<public>:int = 4
