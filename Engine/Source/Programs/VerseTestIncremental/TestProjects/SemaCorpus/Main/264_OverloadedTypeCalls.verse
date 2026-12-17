# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A call where a type is written whose name means several functions: the one whose parameters the arguments match.

ov_box<public>(t:type) := class:
    Value<public>:t

ov_box<public>(t:type, u:type) := class:
    First<public>:t
    Second<public>:u

ov_face<public>(t:type) := interface:
    Get<public>():t

# A function of no parameter beside it
ov_face<public>():int = 0

# In the type of data
OvOne<public>:?ov_box(int) = false
OvTwo<public>:?ov_box(int, float) = false
OvNested<public>:?ov_box(ov_box(int), ov_box(int, []int)) = false

# In a signature, with a type variable of a `where` as the argument
OvTake<public>(X:ov_box(int), Y:ov_box(int, []int)):?ov_box(float) = false
OvValue<public>(X:ov_box(t) where t:type):t = X.Value
OvSecond<public>(X:ov_box(t, u) where t:type, u:type):u = X.Second

# As a super type, and in the class of a parametric type
ov_impl<public> := class(ov_face(int)):
    Get<override>():int = 1

ov_child<public>(t:type) := class(ov_box(t, int)):
    More<public>:?ov_box(t) = false
    Faces<public>:[]ov_face(t) = array{}

# What a type alias names
ov_alias<public> := ov_box(int, int)
OvAliased<public>:?ov_alias = false

# The function of two parameters written first
ov_rev<public>(t:type, u:type) := class:
    A<public>:t
    B<public>:u

ov_rev<public>(t:type) := class:
    A<public>:t

OvRevOne<public>:?ov_rev(int) = false
OvRevTwo<public>:?ov_rev(int, int) = false

# The other function of the name is in another snippet
OvSplitOne<public>:?ov_split(int) = false
OvSplitTwo<public>:?ov_split(int, int) = false

ov_split<public>(t:type) := class:
    Value<public>:t
