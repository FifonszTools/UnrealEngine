# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
using { /Verse.org/Native }

@cpp_name("verse::VerseNative_Verse_org_Persona_module_impl")
Persona<epic_internal> := module:
    @doc("From a type produce a JSON schema.")
    ToJson<native><epic_internal>(:type)<converges><reads><decides>:string

    @doc("From an array of types produce a JSON schema corresponding to an object {
         }with optional fields of name 0, 1, etc., i.e. a sparse array.")
    ToJson<native><epic_internal>(:[]type)<converges><reads><decides>:string

    @doc("From a JSON string conforming to the schema for a type, produce a value {
         }of that type.")
    FromJson<native><epic_internal>(:string, t:type)<converges><reads><decides>:t

    @doc("From a JSON string representing a sparse array where each element, if it {
         }exists, conforms to the corresponding type element, produce array of {
         }optional values.")
    FromJson<native><epic_internal>(:string, :[]subtype(t) where t:type)<converges><reads><decides>:[]?t

    Cast<native><epic_internal>(:any, t:type)<converges><decides>:t
