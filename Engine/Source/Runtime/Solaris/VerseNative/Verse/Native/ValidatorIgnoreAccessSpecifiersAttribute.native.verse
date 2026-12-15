# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Marks a native field without `@editable` that generated code, a Verse setter or an editor tool overrides on the author's behalf,
# so an override recorded on it is not an access violation. Only valid on epic_internal or private fields. The Verse path injector
# records it as a flag on the field's registry path that only the Verse property validator reads; the editor does not read it. The
# attribute handler also records it as property metadata, which is what covers an `<override>` field since overrides have no
# registry path of their own. A field with `@editable` opts out of access validation with
# `@editable{EditorIgnoreAccessSpecifiers := true}` instead.
@attribscope_data @customattribhandler
validator_ignore_access_specifiers<epic_internal> := class<computes>(attribute) {}
