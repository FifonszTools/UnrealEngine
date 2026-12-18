# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# python function check, context {classPath, name, clipboard}: whether paste_value.py would take the clipboard.
import unreal

result = {"value": unreal.VerseCodeModelTools.can_import_value_text(context["classPath"], context["name"], context.get("clipboard") or "")}
