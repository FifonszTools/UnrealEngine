# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (the map's dotted value path)}: appends an entry, its key and its value at their types' defaults.
import unreal

unreal.VerseCodeModelTools.add_map_entry(context["classPath"], context["name"])
