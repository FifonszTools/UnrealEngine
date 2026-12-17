# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Assets }
using { /Verse.org/Native }
using { /Verse.org/Simulation }
using { /Verse.org/SpatialMath }
using { /Verse.org/Temporary/EpicGamesRestricted/Network }

CollidableMeshToolTip<localizes>:message = "Enable/disable collision on this mesh. If enabled, meshes may collide in the physics simulation."
QueryableMeshToolTip<localizes>:message = "Enable/disable spatial queries against this mesh. Disabling this field will also disable EntityEnteredEvent/EntityExitedEvent."
VisibleMeshToolTip<localizes>:message = "Enable/disable visibility of this mesh."
CanAffectNavigationToolTip<localizes>:message = "When enabled, this mesh's collision can contribute to AI navigation. Still requires collision that blocks pawns. Use with care: NPCs will not route around meshes that do not affect navigation."

@doc("Detail level tier required for a `mesh_component` to be rendered. Mirrors UE's `EDetailMode` so the ordinals line up with the `r.DetailMode` scalability CVar (Low=0, Medium=1, High=2, Epic=3).")
detail_mode<epic_internal><native> := enum:
    @doc("Always rendered. Equivalent to UE's `DM_Low`.")
    Low
    @doc("Rendered when `r.DetailMode` is at least 1. Equivalent to UE's `DM_Medium`.")
    Medium
    @doc("Rendered when `r.DetailMode` is at least 2. Equivalent to UE's `DM_High`.")
    High
    @doc("Rendered only when `r.DetailMode` is 3. Equivalent to UE's `DM_Epic`.")
    Epic

@doc("Used to render a `mesh` at the location of this entity. A mesh is a set of polygons that can be used to represent shapes {
     }in the world such as:\n{
     }  * foliage and terrain decorations\n{
     }  * movers (for example, doors and lifts)\n{
     }  * procedurally created buildings\n{
     }\n{
     }Dependencies:\n{
     }  * `transform_component` on the entity positions the mesh.")

mesh_component<native><public> := class<epic_internal><final_super>(component, enableable, bounded, property_changed_interface):

    # component interface
    OnInitializedInternal<native><override>():void
    OnUninitializingInternal<native><override>():void
    OnAddedToSceneInternal<native><override>():void
    OnRemovingFromSceneInternal<native><override>():void
    OnBeginSimulationInternal<native><override>():void
    OnEndSimulationInternal<native><override>():void

    @doc("The `mesh` to be rendered by this `mesh_component`.")
    @validator_ignore_access_specifiers
    Mesh<epic_internal><native>:mesh = mesh{}

    @doc("Get an array of the materials assigned to this mesh's slots.")
    GetMaterials<native><epic_internal>()<transacts>:generator(material)

    @doc("Enables rendering of this mesh.")
    Enable<native><override>():void

    @doc("Disables rendering of this mesh.")
    Disable<native><override>():void

    @doc("Succeeds if the component is enabled, fails if it's disabled.")
    IsEnabled<native><override>()<decides><transacts>:void

    @doc("`IsEnabled` for predicted code. On a client it returns the last value replicated from the server.")
    IsEnabledPredicts<native><epic_internal>()<predicts><decides><transacts>:void
    
    # Need a replicated property to indicate to the client whether this is a standalone component or wrapping actor based functionality
    @replicated("")
    @transient
    var bWantsImplementation<private><native>:logic=true

    @doc("If the mesh should be rendered.")
    @editable{EditorIgnoreAccessSpecifiers := true}
    # Need a replicated property to indicate to the client whether this is enabled
    @replicated("RepNotify")
    var Enabled<private><native>:logic=true

    @doc("Enable/disable collision on this mesh. If enabled, meshes may collide in the physics simulation.")
    var Collidable<public><getter(GetCollidable)><setter(SetCollidable)>:logic = external{}

    @doc("Enable/disable spatial queries against this mesh. Disabling this field will also disable EntityEnteredEvent/EntityExitedEvent.")
    var Queryable<public><getter(GetQueryable)><setter(SetQueryable)>:logic = external{}

    @doc("Enable/disable visibility of this mesh.")
    var Visible<public><getter(GetVisible)><setter(SetVisible)>:logic = external{}

    @doc("When enabled, this mesh's collision can contribute to AI navigation. Still requires collision that blocks pawns. Use with care: NPCs will not route around meshes that do not affect navigation. Server-authoritative: this value is not replicated.")
    var CanAffectNavigation<public><getter(GetCanAffectNavigation)><setter(SetCanAffectNavigation)>:logic = external{}

    @doc("Triggered at the beginning of each tick when another entity first overlaps this entity.")
    @transient
    EntityEnteredEvent<public><native><predicts>:listenable(entity) = subscribable_event_intrnl(entity){}

    @doc("Triggered at the beginning of each tick when another entity is no longer overlapping this entity")
    @transient
    EntityExitedEvent<public><native><predicts>:listenable(entity) = subscribable_event_intrnl(entity){}

    @experimental
    @transient
    @available{MinUploadedAtFNVersion := 4300} # generator version dependency
    CollisionEnteredEvent<epic_internal><native>:listenable(generator(collision_hit)) = subscribable_event_intrnl(generator(collision_hit)){}

    @experimental
    @transient
    @available{MinUploadedAtFNVersion := 4300} # generator version dependency
    CollisionEvent<epic_internal><native>:listenable(generator(collision_hit)) = subscribable_event_intrnl(generator(collision_hit)){}

    @experimental
    @transient
    @available{MinUploadedAtFNVersion := 4300} # generator version dependency
    CollisionExitedEvent<epic_internal><native>:listenable(generator(collision_hit)) = subscribable_event_intrnl(generator(collision_hit)){}

    @experimental
    GetRigidBody<epic_internal><native>()<transacts>:rigid_body

    # TODO: When Verse Accessibility is completed (i.e.: Verse determines if the current scope would be allowed to see a reference to a field and disallows it), this should not
    # return inaccessible mesh_part fields. 
    # e.g.: 
    # - Verse Class Editor user defines a <private> mesh_part field. 
    # - Outer scope does GetMeshParts(): The returned array will not contain that mesh_part. 
    # - The mesh_component itself does GetMeshParts(): The returned array will contain that mesh_part, as the scope can see the field. 
    # TODO: Once Verse field reflection is completed (i.e.: MyPart<mesh_part_field>:mesh_part), remove <native> implementation and just have this use Verse field reflection. 
    @doc("Get mesh_part's on this mesh_component.")
    @experimental
    @available{MinUploadedAtFNVersion := 4110}
    GetMeshParts<native><epic_internal>()<transacts>:[]mesh_part

    @experimental
    @available{MinUploadedAtFNVersion := 4110}
    GetMeshPartsPredicts<native><epic_internal>()<predicts><transacts>:[]mesh_part

    # Begin Collidable implementation
    @editable:
        EditorIgnoreAccessSpecifiers := true
        ToolTip := CollidableMeshToolTip
    @display_name("Collidable")
    @replicated("RepNotify")
    var CollidableInternal<private><native>:logic = true
    GetCollidable<private>(:accessor)<transacts>:logic = CollidableInternal
    SetCollidable<private><native>(:accessor, NewCollidable:logic)<transacts>:void
    OnRep_CollidableInternal<private><native>()<transacts>:void
    # End Collidable implementation

    # Begin Queryable implementation
    @editable:
        EditorIgnoreAccessSpecifiers := true
        ToolTip := QueryableMeshToolTip
    @display_name("Queryable")
    @replicated("RepNotify")
    var<private> QueryableInternal<private><native>:logic = true
    GetQueryable<private>(:accessor)<transacts>:logic = QueryableInternal
    SetQueryable<private><native>(:accessor, NewQueryable:logic)<transacts>:void
    OnRep_QueryableInternal<private><native>()<transacts>:void
    # End Queryable implementation

    # Begin Visible implementation
    @editable:
        EditorIgnoreAccessSpecifiers := true
        ToolTip := VisibleMeshToolTip
    @display_name("Visible")
    @replicated("RepNotify")
    var<private> VisibleInternal<private><native>:logic = true

    GetVisible<private>(:accessor)<transacts>:logic =
        VisibleInternal

    SetVisible<private><native>(:accessor, NewVisible:logic)<transacts>:void

    OnRep_VisibleInternal<private><native>()<transacts>:void

    @doc("Sets `Visible` from predicted code: a client shows the change at once and reverts it if the server does not make it. Use either this or `set Visible` on a mesh, not both: a rollback restores the last value set through this function.")
    SetVisiblePredicts<native><epic_internal>(NewVisible:logic)<predicts><transacts>:void

    # Version of the predicted visibility (FPredictedBool epoch): its sign is the value, its size the version.
    @replicated("RepNotify")
    @transient
    var VisibleCounterInternal<private><native>:int = -1

    OnRep_VisibleCounterInternal<private><native>()<transacts>:void
    # End Visible implementation

    # Begin CanAffectNavigation implementation
    @editable:
        EditorIgnoreAccessSpecifiers := true
        ToolTip := CanAffectNavigationToolTip
    @display_name("CanAffectNavigation")
    var CanAffectNavigationInternal<private><native>:logic = true
    GetCanAffectNavigation<private>(:accessor)<transacts>:logic = CanAffectNavigationInternal
    SetCanAffectNavigation<private><native>(:accessor, NewCanAffectNavigation:logic)<transacts>:void
    # End CanAffectNavigation implementation

    OnRep_Enabled<private><native>():void
    OnPropertyChangedFromVerse<native><override>(PropertyName:string)<transacts>:void

    ###########################################################################
    # FN1 Internal Extensions BEGIN

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether to hide this mesh in game, if the mesh is Visible.")
    @category("Epic Internal")
    @experimental
    var HiddenInGame<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Controls whether this mesh should cast a shadow or not.")
    @category("Epic Internal")
    var CastShadow<native><epic_internal>:logic = true

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether this mesh should cast dynamic shadows as if it were a two sided material.")
    @category("Epic Internal")
    var CastShadowAsTwoSided<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("If true, the mesh will cast shadows even if HiddenInGame is true.")
    @category("Epic Internal")
    var CastHiddenShadow<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Controls whether the mesh should influence indirect lighting.")
    @category("Epic Internal")
    var AffectDynamicIndirectLighting<native><epic_internal>:logic = true

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Controls whether the mesh should affect indirect lighting when hidden.")
    @category("Epic Internal")
    var AffectIndirectLightingWhileHidden<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether this mesh should allow decals.")
    @category("Epic Internal")
    @experimental
    var ReceivesDecals<native><epic_internal>:logic = true

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("If true, this mesh is rendered into the CustomDepth pass (used for outlines and other stencil-based effects).")
    @category("Epic Internal")
    var RenderCustomDepth<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Value (0-255) written to the stencil buffer in the CustomDepth pass when RenderCustomDepth is enabled (requires project setting or r.CustomDepth == 3).")
    @category("Epic Internal")
    var CustomDepthStencilValue<native><epic_internal>:int = 0

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Controls the sort priority of this mesh if it is translucent.")
    @category("Epic Internal")
    var TranslucencySortPriority<native><epic_internal>:int = 0

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("When enabled this mesh will never be culled by distance.")
    @category("Epic Internal")
    @experimental
    var NeverDistanceCull<native><epic_internal>:logic = false

    @editable_number(float):
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
        MinValue := option{0.0}
    @doc("Distance in centimeters beyond which this mesh is culled. 0 sets no limit. NeverDistanceCull overrides this value. `r.ViewDistanceScale` scales the distance.")
    @category("Epic Internal")
    @experimental
    var MaxDrawDistance<native><epic_internal>:float = 0.0

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("When enabled, the component will be rendering into the far shadow cascades (only for directional lights).")
    @category("Epic Internal")
    var CastFarShadow<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether this component should create a per-object shadow that gives higher effective shadow resolution.")
    @category("Epic Internal")
    var CastInsetShadow<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether this component should cast contact shadows.")
    @category("Epic Internal")
    var CastContactShadow<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether this component should be affected by lighting in channel 0.")
    @category("Epic Internal")
    var AffectedByLightingChannel0<native><epic_internal>:logic = true

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether this component should be affected by lighting in channel 1.")
    @category("Epic Internal")
    var AffectedByLightingChannel1<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether this component should be affected by lighting in channel 2.")
    @category("Epic Internal")
    var AffectedByLightingChannel2<native><epic_internal>:logic = false

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("If true, this component will be visible in ray traced reflections. Screen space traces will ignore this flag, as they directly sample SceneColor")
    @category("Epic Internal")
    var VisibleInReflections<native><epic_internal>:logic = true

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("If true, this component will be visible in hardware ray tracing effects (ray traced reflections, shadows, hardware Lumen and the path tracer). Software Lumen and screen space effects ignore this flag")
    @category("Epic Internal")
    var VisibleInRayTracing<native><epic_internal>:logic = true

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Whether to evaluate World Position Offset for this mesh.")
    @category("Epic Internal")
    var EvaluateWorldPositionOffset<native><epic_internal>:logic = true

    @doc("Distance in centimeters beyond which World Position Offset is no longer evaluated for this mesh. 0 sets no limit.")
    var WorldPositionOffsetDisableDistance<epic_internal><getter(GetWorldPositionOffsetDisableDistanceInternal)><setter(SetWorldPositionOffsetDisableDistanceInternal)>:int = external{}

    @editable_number(int):
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
        MinValue := option{0}
    @display_name("WorldPositionOffsetDisableDistance")
    @doc("Distance in centimeters beyond which World Position Offset is no longer evaluated for this mesh. 0 sets no limit.")
    @category("Epic Internal")
    var WorldPositionOffsetDisableDistanceInternal<private><native>:int = 0
    GetWorldPositionOffsetDisableDistanceInternal<private><native>(:accessor)<transacts>:int
    SetWorldPositionOffsetDisableDistanceInternal<private><native>(:accessor, NewWorldPositionOffsetDisableDistance:int)<transacts>:void

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @doc("Minimum scalability `r.DetailMode` tier required to render this mesh. If the current scalability tier is lower than this value, no render scene proxy is created. Re-evaluated automatically when the player's quality settings change.")
    @category("Epic Internal")
    @experimental
    var DetailMode<native><epic_internal>:detail_mode = detail_mode.Low

    # Begin custom primitive data
    # Materials read custom primitive data through parameters bound to a primitive data index. There are two stores, as on UE primitives:
    #   * the defaults, saved with the mesh and editable.
    #   * the runtime data the mesh renders, never saved.  It starts as a copy of the defaults, and any change to the defaults resets it to them.
    # Both hold at most 36 values (UE's `FCustomPrimitiveData::NumCustomPrimitiveDataFloats`), and values are rendered at float precision.
    # Both replicate: clients receive the defaults and what this API wrote to the runtime data (CustomPrimitiveDataInternal).

    @doc("Saved custom primitive data defaults. Holds at most 36 values; setting more keeps the first 36. {
         }`set CustomPrimitiveDataDefaults[Index] = Value` zero fills up to Index, and fails for an Index outside 0..35. {
         }Changing any default resets all runtime custom primitive data to them.")
    var CustomPrimitiveDataDefaults<epic_internal><getter(GetCustomPrimitiveDataDefaultsInternal)><setter(SetCustomPrimitiveDataDefaultsInternal)>:[]float = external{}

    @editable:
        EpicOnly := true
        EditorIgnoreAccessSpecifiers := true
    @display_name("CustomPrimitiveDataDefaults")
    @doc("Custom primitive data defaults. At most 36 values are used.")
    @category("Epic Internal")
    @replicated("")
    var CustomPrimitiveDataDefaultsInternal<private><native>:[]float = array{}
    GetCustomPrimitiveDataDefaultsInternal<private>(:accessor)<transacts>:[]float = CustomPrimitiveDataDefaultsInternal
    SetCustomPrimitiveDataDefaultsInternal<private><native>(:accessor, NewCustomPrimitiveDataDefaults:[]float)<transacts>:void
    GetCustomPrimitiveDataDefaultsInternal<private>(:accessor, Index:int)<transacts><decides>:float = CustomPrimitiveDataDefaultsInternal[Index]
    SetCustomPrimitiveDataDefaultsInternal<private>(:accessor, Index:int, Value:float)<transacts><decides>:void =
        Index >= 0
        Index < 36
        SetDefaultCustomPrimitiveData(Index, array{Value})

    # The runtime custom primitive data written through this API (the defaults it was reset to, then SetCustomPrimitiveData writes),
    # replicated so clients render what the server wrote. Never saved. Clients write it over the start of their runtime data and keep the
    # rest, so data sibling components write directly (such as per-player data) is neither replicated nor cleared by it.
    @replicated("RepNotify")
    @transient
    var CustomPrimitiveDataInternal<private><native>:[]float = array{}
    OnRep_CustomPrimitiveDataInternal<private><native>()<transacts>:void

    @doc("Writes Values into the custom primitive data defaults, starting at DataIndex. Zeros fill any gap before DataIndex, values past index 35 are dropped, {
         }and a DataIndex outside 0..35 or an empty Values writes nothing. If any default changed, all runtime custom primitive data is reset to the defaults.")
    SetDefaultCustomPrimitiveData<native><epic_internal>(DataIndex:int, Values:[]float)<transacts>:void

    @doc("Writes Values into the runtime custom primitive data, starting at DataIndex. The runtime data is never saved, and is reset by any change to the defaults. {
         }Zeros fill any gap before DataIndex, values past index 35 are dropped, and a DataIndex outside 0..35 or an empty Values writes nothing.")
    SetCustomPrimitiveData<native><epic_internal>(DataIndex:int, Values:[]float)<transacts>:void

    @doc("Returns the primitive data index of the scalar material parameter named ParameterName, from the first of this mesh's materials that has it. {
         }Fails if no material has the parameter, or if it is not bound to custom primitive data.")
    GetCustomPrimitiveDataIndexForScalarParameter<native><epic_internal>(ParameterName:string)<transacts><decides>:int

    @doc("Returns the first primitive data index of the vector material parameter named ParameterName, from the first of this mesh's materials that has it. {
         }Fails if no material has the parameter, or if it is not bound to custom primitive data.")
    GetCustomPrimitiveDataIndexForVectorParameter<native><epic_internal>(ParameterName:string)<transacts><decides>:int

    @doc("Writes the runtime custom primitive data of the scalar material parameter named ParameterName. Does nothing if `GetCustomPrimitiveDataIndexForScalarParameter` fails.")
    SetScalarParameterForCustomPrimitiveData<native><epic_internal>(ParameterName:string, Value:float)<transacts>:void

    @doc("Writes the runtime custom primitive data of the vector material parameter named ParameterName from the first 4 entries of Values (fewer writes fewer components). {
         }Does nothing if `GetCustomPrimitiveDataIndexForVectorParameter` fails.")
    SetVectorParameterForCustomPrimitiveData<native><epic_internal>(ParameterName:string, Values:[]float)<transacts>:void

    @doc("Writes the custom primitive data default of the scalar material parameter named ParameterName, as `SetDefaultCustomPrimitiveData` does. {
         }Does nothing if `GetCustomPrimitiveDataIndexForScalarParameter` fails.")
    SetScalarParameterForDefaultCustomPrimitiveData<epic_internal>(ParameterName:string, Value:float)<transacts>:void =
        if (DataIndex := GetCustomPrimitiveDataIndexForScalarParameter[ParameterName]):
            SetDefaultCustomPrimitiveData(DataIndex, array{Value})

    @doc("Writes the custom primitive data defaults of the vector material parameter named ParameterName from the first 4 entries of Values, as `SetDefaultCustomPrimitiveData` does. {
         }Does nothing if `GetCustomPrimitiveDataIndexForVectorParameter` fails.")
    SetVectorParameterForDefaultCustomPrimitiveData<epic_internal>(ParameterName:string, Values:[]float)<transacts>:void =
        if:
            DataIndex := GetCustomPrimitiveDataIndexForVectorParameter[ParameterName]
            Components := Values.Slice[0, Min(Values.Length, 4)]
        then:
            SetDefaultCustomPrimitiveData(DataIndex, Components)
    # End custom primitive data

    # FN1 Internal Extensions END
    ###########################################################################

    ############################
    # bounded implementation
    ############################
    @doc("Returns the bounded box of this component, in world space.")
    GetBoundedGlobalBox<override><native>()<reads>:bounded_box

    GetBoundedGlobalBoxPredicts<native><epic_internal>()<predicts><reads>:bounded_box

    @doc("Returns the bounded box of this component, in local space.")
    GetBoundedLocalBox<override><native>()<reads>:bounded_box

    GetBoundedLocalBoxPredicts<native><epic_internal>()<predicts><reads>:bounded_box

    @doc("Cached bounds used when the owning entity is not initialized.")
    @experimental
    @experimental_always_overridden
    CachedLocalBounds<native><epic_internal>:bounded_box = bounded_box{}
