# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `final_super`: a class marked with it that has a super type, a class, an interface or both, with `final` beside it, and a class below one. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

fs_base := class{}
fs_interface := interface{}
fs_class := class<final_super>(fs_base){}
fs_of_interface := class<final_super>(fs_interface){}
fs_of_both := class<final_super>(fs_base, fs_interface){}
fs_below := class(fs_class){}
fs_final := class<final><final_super>(fs_base){}
