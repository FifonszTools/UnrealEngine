# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# python function, context {classPath, include: classes | interfaces | all (classes by default), literals: [names]
# (logic, int, float, rational, string, char, char32 by default; [] for none)}: result["value"] = [{name, versePath, module, kind}], the literal
# types first (module "", kind Logic Int Float Rational String Char Char32 Void), then every class, struct or interface of the program but the
# class itself, sorted by name; kind is Class Struct Interface. Cached per program class list.
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import a2ui_cache
import visible_classes

tools = unreal.VerseCodeModelTools
class_path = context.get("classPath") or ""
include = context.get("include") or "classes"
literals = context["literals"] if "literals" in context else ["logic", "int", "float", "rational", "string", "char", "char32"]

class_paths = visible_classes.visible_class_paths()
if a2ui_cache.entries.get("type_catalog_classes") != class_paths:
    a2ui_cache.entries["type_catalog_classes"] = class_paths
    a2ui_cache.entries["type_catalog_kinds"] = {path: tools.get_verse_path_kind(path).name.capitalize() for path in class_paths}
kinds = a2ui_cache.entries["type_catalog_kinds"]

entries = []
if include != "interfaces":
    for literal in literals:
        entries.append({"name": literal, "versePath": literal, "module": "", "kind": literal.capitalize()})
classes = []
for path in class_paths:
    if not path or path.lower() == class_path.lower():
        continue
    kind = kinds.get(path, "")
    if include == "interfaces" and kind != "Interface":
        continue
    if include == "classes" and kind == "Interface":
        continue
    module, _, name = path.rpartition("/")
    classes.append({"name": name, "versePath": path, "module": module, "kind": kind})
classes.sort(key=lambda entry: entry["name"])
result = {"value": entries + classes}
