# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# python function, context {}: result["value"] = [{name, versePath, module}] for every class of the program, sorted by
# Verse path, for the header's class picker.
import os
import sys

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import visible_classes

entries = []
for path in visible_classes.visible_class_paths():
    module, _, name = path.rpartition("/")
    entries.append({"name": name, "versePath": path, "module": module})
result = {"value": entries}
