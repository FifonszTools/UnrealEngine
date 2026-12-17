# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Two classes that are the bodies of functions, one the base of the other and holding it, in the orders the legacy compiler
# accepts: the derived class written first, or named by a type.

sro_leaf() := class(sro_node()){SroLeafX:int = 0}
sro_node() := class{SroNext:?sro_leaf() = false}
SroRead(X:sro_leaf()):?sro_leaf() = X.SroNext
SroLeafRead(X:sro_leaf()):int = X.SroLeafX

sro_impl() := class(sro_face()){SroMake<override>():?sro_impl() = false}
sro_face() := interface{SroMake():?sro_impl()}

SroUsed:?sro_used_leaf() = false
sro_used_node() := class{SroUsedNext:?sro_used_leaf() = false}
sro_used_leaf() := class(sro_used_node()){}

sro_sig_node() := class{SroSigNext:?sro_sig_leaf() = false}
sro_sig_leaf() := class(sro_sig_node()){}
SroSig(X:sro_sig_leaf()):void = {}

sro_member_node() := class{SroMemberNext:?sro_member_leaf() = false}
sro_member_leaf() := class(sro_member_node()){}
sro_member_user := class{SroMemberX:?sro_member_leaf() = false}
