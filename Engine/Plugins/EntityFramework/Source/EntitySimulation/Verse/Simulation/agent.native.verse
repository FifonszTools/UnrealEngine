# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Native }
using { /Verse.org/SceneGraph }
using { /Verse.org/Temporary/EpicGamesRestricted/Network }

# Metaverse identifier for a player, bot, etc.
# Note: cannot be used in Persistent Weak Maps yet
user<epic_internal><native> := class<epic_internal>(){}

@replicatable
@import_as("/Script/Engine.FUniqueNetIdRepl")
unique_net_id_internal<native> := struct<concrete>{}

@hide_in_editor
agent<native><public> := class<unique>(@available{MinUploadedAtFNVersion := 3800} entity):

    User<native><epic_internal>:?user = false

    @replicated("RepNotify")
    ReplicatedUniqueNetId<native><private>:unique_net_id_internal = unique_net_id_internal{}
    OnRep_ReplicatedUniqueNetId<private><native>():void


localizable_agent<native><epic_internal> := class(localizable_value):
    Value<native><epic_internal> : agent
MakeLocalizableValue<epic_internal>(Agent:agent):localizable_agent = localizable_agent{Value:=Agent}

