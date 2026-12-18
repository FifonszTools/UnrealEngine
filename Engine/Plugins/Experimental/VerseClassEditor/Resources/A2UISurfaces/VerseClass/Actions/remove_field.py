# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name}: a member the class declares itself; an override is dropped by toggle_override.py.
import unreal

unreal.VerseCodeModelTools.remove_field(context["classPath"], context["name"])
