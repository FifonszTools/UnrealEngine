# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The second function of a name whose first is in another snippet, and calls of the two from here.

ov_split<public>(t:type, u:type) := class:
    First<public>:t
    Second<public>:u

OvSplitThree<public>:?ov_split(float) = false
OvSplitFour<public>:?ov_split(float, ov_box(int)) = false
