# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# An attribute on a super type: the digest writes it on each super type the expression gives.

using { /Verse.org/Native }

sa_base<public> := class<abstract>:
    Base<public>:int = 0

sa_face<public> := interface:
    Get<public>():int

sa_pface<public>(t:type) := interface:
    Take<public>(X:t):void

sa_child<public> := class(@available{MinUploadedAtFNVersion := 1000} sa_base, @available{MinUploadedAtFNVersion := 1000} sa_face):
    Get<override>():int = 0

sa_face_child<public> := interface(@available{MinUploadedAtFNVersion := 1000} sa_face):
    More<public>():int

# The class of a parametric type, and a super type that is a call
sa_pchild<public>(t:type) := class(sa_base, @available{MinUploadedAtFNVersion := 1000} sa_pface(t)):
    Take<override>(X:t):void = {}

sa_pface_child<public>(t:type) := interface(@available{MinUploadedAtFNVersion := 1000} sa_pface(t)):
    Other<public>():t
