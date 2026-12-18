# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, signature, parametersText, typeVersePath}: typeVersePath is void, logic, int, float, string
# or a type's Verse path, with [] in front for an array; a path is written qualified, (/Module:)name. The body is kept,
# so it may no longer compile until it is edited.
import importlib
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import function_text
importlib.reload(function_text)

unreal.VerseCodeModelTools.set_function_return_type(context["classPath"], context["name"], function_text.spell(function_text.text(context["typeVersePath"])), function_text.signature_of(context))
