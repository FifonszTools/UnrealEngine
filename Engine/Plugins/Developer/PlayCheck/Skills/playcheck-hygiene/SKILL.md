---
name: playcheck-hygiene
description: "Before you report a change as verified, fixed or working, and when planning any check of gameplay, UI, effects, multiplayer or assets: ten named rules that keep a check from passing for the wrong reason (a control that must fail, the live effect, every client, fresh evidence) and a PASS / FAIL / INVALID helper."
---

# Gameplay check hygiene

A check is evidence only once you have seen it fail where it should; one that could not have failed is INVALID,
and its result means nothing. Quote a rule's name when you report a check that breaks it or a gap it leaves.

1. **Negative control.** Name the input that must fail the check and run that too: the state before the action,
   the wrong class or target, a case the change must not affect. For a count or an existence check it is usually
   the same read before the action. If that control passes as well, the result is INVALID, not PASS. Never loosen
   a failing check without saying so.
2. **Real effect.** Check the effect in the running game. None of these show behaviour: a clean compile, a saved
   asset, a value read back, a tool returning true or success, a capture that wrote its files. A sheet tile shows
   that something happened; what it looks like, text, timers, contact and exact colour need a full frame, at the
   target aspect and from more than one angle. ExtractStills gives any frame of a finished mp4 at full size
   (lossy, never for exact colour), Screenshot a player's exact frame while the game runs. Read the logs too: a
   capture's log counts stop when filming ends, and a scene recording stopped before play ends misses what is
   logged as play shuts down. Engine.LogSubsystem GetLogEntries reads the whole session's log: filter it by
   category or pattern; maxEntries 0 means unlimited, so use it only with a narrow filter, and entries are cut at
   2000 characters unless maxCharsPerEntry is 0.
3. **Coverage.** Check every player, mode, variant, state and screen size your change touches (in multiplayer,
   every client, not just the host; boundary values and the screen edge), not just the case you built it on, and
   list any you skipped. A layout checked in one mode can miss what another mode adds to it, and a prompt that
   fits a 960-pixel frame can wrap in the real window.
4. **Non-empty sample.** Count the samples before any all, any or average: no actors, no frames, or a property
   listed in PropertiesNotFound makes the check INVALID.
5. **Settled state.** Poll the state where it lives (in multiplayer, replicated state on every client that should
   see it) within a frame budget, with PlayCheckToolset.PlayCheckDriveToolset WaitFrames between reads; a budget
   that runs out is a FAIL, reported with the frames waited. Never sleep on the wall clock.
6. **Stated gaps.** Say what you did not check: clients, states, variants, resolutions, angles, and what you only
   inferred.
7. **Fresh evidence.** Cite only results produced after your last edit, in the editor running now. For effects,
   materials, sounds and widget defaults, an up-to-date compile is not the running value: read the live
   attributes or pixels in a play session started after the change, after an editor restart when the change is
   compiled code (never restart an editor you did not launch; ask), against a control with a known different
   value.
8. **Owning machine.** Name the world and the pawn, which changes on a respawn, and in multiplayer the machine
   (server, owning client, other clients). PlayCheckSceneToolset.SceneQueryToolset CompareWorlds reads the server
   and every client in one frame and matches actors by network id, or by level path when placed, because names
   differ per machine.
9. **Real flow.** Reach the state the way a player does, through the menus, loading, level start or travel your
   change touches (a lobby and match start, in a match-based game), with the player's own input. Setting state
   directly, calling a handler yourself, a console cheat, a replacement game mode or a reduced-scale preview
   proves the shortcut, not the feature, and a clean test map proves a mechanic but not the real level's layout,
   lighting or flow; if you use one, say so. A drive whose result has playerBlockedFrames above 0 sent input on
   frames where the player's input mode or game viewport kept a real player's out: whatever the game did with it,
   a player could not have done it that way.
10. **Fixture.** Before the event, check its preconditions (alive, in reach, a clear path or line of sight,
    holding what the action needs, in the right game phase, grounded); after a pawn swap or respawn, find the pawn
    again; a placement must keep collision and be made where the position is owned (BugItGo turns collision off,
    and a move of only a client's copy is undone by its server): PlayCheckToolset.PlayCheckDriveToolset
    PlacePlayer does both, and its result says where the pawn landed on the server and on its client.

A helper for one execute_python script (get_symbol lists each tool's fields). Pass samples as the count or the
list you counted, control as what the run that must fail was and control_passed as how it came out, and where as
the machine, world and frame you read. A check that failed is FAIL whatever its control did; a pass counts only
beside a control that failed. verdict suits any check; worlds_agree and wait_for_agreement compare the worlds of
a multiplayer session. A single world, a property no actor has or a truncated comparison settles nothing, so it
gives INVALID. Worlds agreeing does not make the value right: match only actors every world holds (a pattern that
catches a server-only or local-only actor never agrees), and check the agreed value too:

    SCENE = "PlayCheckSceneToolset.SceneQueryToolset."
    DRIVE = "PlayCheckToolset.PlayCheckDriveToolset."

    def verdict(check, passed, evidence, samples=None, min_samples=1, control=None, control_passed=None, where=None):
        def result(value, why=None):
            line = {"check": check, "result": value, "where": where, "control": control, "evidence": evidence}
            if why:
                line["why"] = why
            return line
        min_samples = max(min_samples, 1)
        if samples is None:
            return result("INVALID", "no samples were counted")
        count = samples if isinstance(samples, int) else len(samples)
        if count < min_samples:
            return result("INVALID", f"{count} samples, need {min_samples}")
        if passed is None:
            return result("INVALID", "inconclusive: one world, a property no actor has, or a truncated comparison")
        if not passed:
            return result("FAIL")
        if control_passed is None:
            return result("INVALID", "no control was run")
        if control_passed:
            return result("INVALID", "the control passed too, so this check cannot fail")
        return result("PASS")

    async def worlds_agree(properties, name_pattern):
        properties = [name for name in properties if name.strip()]
        if not properties:
            return None, []
        comparison = await call_tool(SCENE + "CompareWorlds", properties=properties, namePattern=name_pattern)
        actors, stats = comparison["actors"], comparison["stats"]
        if len(comparison["worlds"]) < 2 or stats.get("propertiesNotFound") or stats["bTruncated"]:
            return None, actors
        return bool(actors) and not any(actor["bDiffers"] for actor in actors), actors

    async def wait_for_agreement(properties, name_pattern, max_frames=600, step=10):
        step = max(step, 1)
        waited = 0
        while True:
            agreed, actors = await worlds_agree(properties, name_pattern)
            if agreed is not False or waited >= max_frames:
                return agreed, actors, waited
            frames = min(step, max_frames - waited)
            await call_tool(DRIVE + "WaitFrames", frames=frames)
            waited += frames

A capture that wrote its files has not yet shown the event. A failed run is INVALID for the check, not FAIL:
call_tool raises for it, and the error ends with "; cause: ..." when a player filmed nothing or lost its Realtime
mp4 (failureCause in the result and each manifest; failureReason is only the code). A logErrorCount above 0 is a
FAIL until the errors are shown not to be the change's: logTopMessages lists only the most frequent, so read the
log for the rest. The PlayCheck skill's Judge it section lists what else to check in a capture.
