# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Native }

# A native class whose C++ base keeps partial memory in front of the object (UCLASS(Partial) with a UPARTIAL struct).
@import_as("/Script/EntityTestSuite.UTestVniPartialBase")
test_vni_partial_base<native> := class<computes><epic_internal>{}

test_vni_partial_derived<native><epic_internal> := class(test_vni_partial_base):

    var<public> DerivedInt<native>:int = 0
