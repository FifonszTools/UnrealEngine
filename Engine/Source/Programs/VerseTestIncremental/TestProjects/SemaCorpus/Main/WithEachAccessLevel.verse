# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A definition of each kind with each built-in access level that is valid at module scope in this package, and with none.
# Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Functions
AklPublicFunction<public>():int = 1
AklInternalFunction<internal>():int = 1
AklDefaultFunction():int = 1
(X:int).AklPublicExtension<public>():int = X

# Classes, structs and interfaces
akl_public_class<public> := class{}
akl_internal_class<internal> := class{}
akl_default_class := class{}
akl_public_struct<public> := struct{}
akl_internal_struct<internal> := struct{}
akl_default_struct := struct{}
akl_public_interface<public> := interface{}
akl_internal_interface<internal> := interface{}
akl_default_interface := interface{}

# A parametric type is a function
akl_public_parametric<public>(t:type) := class{}
akl_default_parametric(t:type) := class{}

# Enumerations
akl_public_enum<public> := enum{First, Second}
akl_internal_enum<internal> := enum{First, Second}
akl_default_enum := enum{First, Second}

# Type aliases
akl_public_alias<public> := int
akl_internal_alias<internal> := ?int
akl_default_alias := []int

# Module aliases
AklPublicImport<public> := import(/incremental.test/SemaCorpus/Main/Inner)
AklInternalImport<internal> := import(/incremental.test/SemaCorpus/Main/Inner)
AklDefaultImport := import(/incremental.test/SemaCorpus/Main/Inner)

# Modules, and definitions in a module
AklPublicModule<public> := module:
    AklNestedPublicData<public>:int = 1
    AklNestedDefaultFunction():int = 1
    akl_nested_public_class<public> := class{}
    AklNestedDefaultModule := module:
        AklNestedInternalData<internal>:int = 1
AklInternalModule<internal> := module:
    AklNestedInternalFunction<internal>():int = 1
AklDefaultModule := module:
    akl_nested_default_alias := int

# Scoped access levels: their own level, one by name on data, and `scoped{..}` on a function and a class
akl_public_scope<public> := scoped{/incremental.test/SemaCorpus/Main}
akl_internal_scope<internal> := scoped{/incremental.test/SemaCorpus/Main}
akl_default_scope := scoped{Inner}
AklScopedData<akl_default_scope>:int = 1
AklInlineScopedFunction<scoped{/incremental.test/SemaCorpus/Main}>():int = 1
akl_inline_scoped_class<scoped{Inner}> := class{}

# Data
AklPublicData<public>:int = 1
AklInternalData<internal>:int = 1
AklDefaultData:int = 1
