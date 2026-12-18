# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, typeVersePath}: logic, int, float, rational, string, char, char32 or a class Verse path, [] in front for an array, ? in front for an option.
import importlib
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import function_text
importlib.reload(function_text)

unreal.VerseCodeModelTools.change_field_type(context["classPath"], context["name"].split(".")[0], function_text.text(context["typeVersePath"]))
