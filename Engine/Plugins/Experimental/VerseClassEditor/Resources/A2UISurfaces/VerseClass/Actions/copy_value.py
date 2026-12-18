# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (a dotted value path)}: puts the value on the clipboard as Verse source. Give it no description.
import unreal

result = {"clipboard": unreal.VerseCodeModelTools.get_value_text(context["classPath"], context["name"])}
