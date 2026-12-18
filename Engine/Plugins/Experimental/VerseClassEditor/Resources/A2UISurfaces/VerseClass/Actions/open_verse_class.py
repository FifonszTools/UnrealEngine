# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {}: a searchable list of every class of the program; picking one shows it in this window.
import json
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import visible_classes

items = []
for path in visible_classes.visible_class_paths():
    module, _, name = path.rpartition("/")
    items.append({"label": name, "detail": module, "value": path})
picked = unreal.A2UIEditorLibrary.pick_from_list("Open Verse Class", json.dumps(items))
if picked:
    unreal.A2UIEditorLibrary.open_surface("verse_class", picked)
