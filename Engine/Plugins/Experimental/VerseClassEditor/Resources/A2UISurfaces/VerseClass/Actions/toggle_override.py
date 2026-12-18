# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, origin, declarationRemoved} or {classPath, name, isOverride}: drops a live override,
# restoring the supertype's value; otherwise makes the class override the member, re-declaring one whose removal is pending.
import unreal

tools = unreal.VerseCodeModelTools
is_override = bool(context.get("isOverride"))
if "origin" in context:
    is_override = context["origin"] == "Override" and not context.get("declarationRemoved")
field = context["name"].split(".")[0]
if is_override:
    tools.clear_field_override(context["classPath"], field)
else:
    tools.override_field(context["classPath"], field)
