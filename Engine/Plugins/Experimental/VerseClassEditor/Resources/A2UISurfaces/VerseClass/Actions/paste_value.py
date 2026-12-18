# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (a dotted value path), clipboard}: replaces the value with the Verse source on the clipboard.
import unreal

unreal.VerseCodeModelTools.set_value(context["classPath"], context["name"], context.get("clipboard") or "")
