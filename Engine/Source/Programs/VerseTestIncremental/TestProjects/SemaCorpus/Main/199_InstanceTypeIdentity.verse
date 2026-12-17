# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Data with one instance of a parametric type in their types.

iti_empty(t:type) := class{}
iti_box(t:type) := class{ItiV:?t = false}
iti_key := class{}

ItiA:?iti_empty(int) = false
ItiB:?iti_empty(int) = false
ItiC:?iti_empty(iti_key) = false
ItiD:?iti_empty(iti_key) = false
iti_member := class{ItiE:?iti_empty(iti_key) = false}
ItiF:?iti_box(int) = false
ItiG:?iti_box(int) = false
ItiH:[]iti_box(int) = array{}
ItiI:[]iti_box(int) = array{}
