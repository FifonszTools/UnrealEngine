# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using{ /Verse.org/Native }

@cpp_name("verse::property_changed_interface")
property_changed_interface<native><epic_internal> := interface:

    OnPropertyChangedFromVerse<epic_internal>(PropertyName:string)<transacts>:void